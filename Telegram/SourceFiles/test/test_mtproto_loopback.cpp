/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "test/test_agent.h"
#include "test/test_mtproto_loopback.h"
#include "test/test_log.h"
#include "test/test_runner.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "mtproto/mtproto_auth_key.h"
#include "mtproto/mtproto_config.h"
#include "mtproto/mtproto_dc_options.h"
#include "mtproto/details/mtproto_rsa_public_key.h"
#include "mtproto/mtp_instance.h"
#include "settings.h"

#include <QtCore/QRegularExpression>

#include <cstddef>

namespace Test {
namespace {

constexpr auto kDcId = 2;

struct LoopbackState {
	std::unique_ptr<MTP::Instance> mtp;
	QString setupError;
	QString requestError;
	QString country;
	int thisDc = 0;
	int nearestDc = 0;
	int responseCount = 0;
	bool requestDone = false;
	bool setupOk = false;
	bool firstRequestOk = false;
	bool cancelOk = false;
	int cancelCallbacks = 0;
	mtpRequestId canceledRequest = 0;
	crl::time cancelStarted = 0;
};

struct DcOptionsPublicKeysTag {
	using type = base::flat_map<
		uint64,
		MTP::details::RSAPublicKey> MTP::DcOptions::*;
	friend type Get(DcOptionsPublicKeysTag);
};

template <typename Tag, typename Tag::type Member>
struct PrivateMember {
	friend typename Tag::type Get(Tag) {
		return Member;
	}
};

template struct PrivateMember<
	DcOptionsPublicKeysTag,
	&MTP::DcOptions::_publicKeys>;

void RecordNearestResponse(
		const std::shared_ptr<LoopbackState> &state,
		const MTP::Response &response) {
	++state->responseCount;
	if (response.reply.isEmpty()) {
		state->requestError = u"help.getNearestDc returned an empty TL reply"_q;
		state->requestDone = true;
		return;
	}
	auto from = response.reply.constData();
	auto nearest = MTPNearestDc();
	if (!nearest.read(from, from + response.reply.size())) {
		state->requestError = u"help.getNearestDc returned malformed TL data"_q;
		state->requestDone = true;
		return;
	}
	const auto &data = nearest.c_nearestDc();
	state->country = data.vcountry().v;
	state->thisDc = data.vthis_dc().v;
	state->nearestDc = data.vnearest_dc().v;
	state->requestDone = true;
}

void SendNearestRequest(const std::shared_ptr<LoopbackState> &state) {
	state->requestDone = false;
	state->requestError.clear();
	state->country.clear();
	state->thisDc = 0;
	state->nearestDc = 0;
	state->responseCount = 0;
	state->mtp->send(
		MTPhelp_GetNearestDc(),
		[state](const MTP::Response &response) {
			RecordNearestResponse(state, response);
			return true;
		},
		[state](const MTP::Error &error, const MTP::Response &) {
			state->requestError = u"help.getNearestDc failed (%1): %2"_q.arg(
				error.code()).arg(error.type());
			state->requestDone = true;
			return true;
		});
}

[[nodiscard]] bool PrepareSyntheticClient(LoopbackState &state) {
	const auto endpoint = qEnvironmentVariable(
		"TDESKTOP_TEST_MTP_ENDPOINT");
	const auto endpointParts = endpoint.split(':');
	if (endpointParts.size() != 2
		|| endpointParts[0] != u"127.0.0.1"_q) {
		state.setupError =
			u"endpoint must be the numeric loopback address 127.0.0.1:port"_q;
		return false;
	}
	auto portOk = false;
	const auto port = endpointParts[1].toInt(&portOk);
	if (!portOk || port <= 0 || port > 65535) {
		state.setupError = u"loopback endpoint port is invalid"_q;
		return false;
	}

	const auto keyHex = qEnvironmentVariable(
		"TDESKTOP_TEST_MTP_KEY_HEX");
	if (!QRegularExpression(u"^[0-9A-Fa-f]{512}$"_q)
			.match(keyHex).hasMatch()) {
		state.setupError =
			u"synthetic auth key must contain exactly 256 hex bytes"_q;
		return false;
	}
	const auto keyBytes = QByteArray::fromHex(keyHex.toLatin1());
	auto keyData = MTP::AuthKey::Data();
	for (auto i = 0; i != keyData.size(); ++i) {
		const auto expected = static_cast<unsigned char>(
			(i * 73 + 19) & 0xFF);
		keyData[i] = static_cast<std::byte>(
			static_cast<unsigned char>(keyBytes[i]));
		if (static_cast<unsigned char>(keyBytes[i]) != expected) {
			state.setupError =
				u"only the fixed deterministic synthetic auth key is accepted"_q;
			return false;
		}
	}

	auto &proxy = Core::App().settings().proxy();
	if (proxy.isEnabled()) {
		state.setupError =
			u"loopback smoke refuses enabled proxy settings"_q;
		return false;
	}
	if (proxy.isSystem()) {
		proxy.setSettings(MTP::ProxyData::Settings::Disabled);
		proxy.connectionTypeChangesNotify();
	}
	if (!proxy.isDisabled()) {
		state.setupError = u"loopback smoke could not disable proxy routing"_q;
		return false;
	}

	auto options = QVector<MTPDcOption>();
	const auto flags = MTP::DcOptions::Flag::f_static | 0;
	options.push_back(MTP_dcOption(
		MTP_flags(flags),
		MTP_int(kDcId),
		MTP_string(u"127.0.0.1"_q),
		MTP_int(port),
		MTPbytes()));

	auto mtpFields = MTP::Instance::Fields();
	mtpFields.config = std::make_unique<MTP::Config>(
		MTP::Environment::Test);
	mtpFields.config->dcOptions().setFromList(
		MTP_vector<MTPDcOption>(options));
	if (!InstallLoopbackServerRsaKey(
			mtpFields.config->dcOptions(),
			qEnvironmentVariable("TDESKTOP_TEST_MTP_RSA_KEY_PEM"),
			state.setupError)) {
		return false;
	}
	const auto dcIds = mtpFields.config->dcOptions().configEnumDcIds();
	if (dcIds.size() != 1 || dcIds.front() != kDcId) {
		state.setupError =
			u"loopback configuration retained an unexpected datacenter"_q;
		return false;
	}
	mtpFields.mainDcId = kDcId;
	mtpFields.keys.push_back(std::make_shared<MTP::AuthKey>(
		MTP::AuthKey::Type::ReadFromFile,
		kDcId,
		keyData));
	mtpFields.deviceModel = u"FreshGram synthetic MTProto loopback test"_q;
	mtpFields.systemVersion = u"test-only"_q;
	state.mtp = std::make_unique<MTP::Instance>(
		MTP::Instance::Mode::Normal,
		std::move(mtpFields));
	return true;
}

[[nodiscard]] bool RegisterLoopbackSmoke(not_null<Runner*> runner) {
	if (qEnvironmentVariableIsEmpty(
			"TDESKTOP_TEST_MTP_LOOPBACK_SMOKE")) {
		return false;
	}
	const auto state = std::make_shared<LoopbackState>();
	runner->onFinish([state] {
		state->mtp.reset();
	});

	runner->add({
		.name = u"MTProto loopback: synthetic client setup"_q,
		.run = [state] {
			state->setupOk = PrepareSyntheticClient(*state);
		},
		.then = [state] {
			Check(
				state->setupOk,
				u"MTProto smoke accepts only an explicit loopback endpoint and synthetic key"_q,
				state->setupError);
		},
	});
	const auto setupRefusal = [state] {
		return state->setupOk
			? QString()
			: u"synthetic client setup did not pass"_q;
	};

	runner->add({
		.name = u"MTProto loopback: encrypted help.getNearestDc response"_q,
		.skipReason = setupRefusal,
		.run = [state] {
			SendNearestRequest(state);
		},
		.until = [state] {
			return state->requestDone;
		},
		.then = [state] {
			state->firstRequestOk = state->requestError.isEmpty()
				&& state->responseCount == 1
				&& state->country == u"NL"_q
				&& state->thisDc == kDcId
				&& state->nearestDc == kDcId;
			Check(
				state->firstRequestOk,
				u"synthetic MTProto RPC returned the server's nearest-DC result"_q,
				state->requestError.isEmpty()
					? u"country=%1 thisDc=%2 nearestDc=%3 callbacks=%4"_q.arg(
						state->country)
						.arg(state->thisDc)
						.arg(state->nearestDc)
						.arg(state->responseCount)
					: state->requestError);
		},
		.timeout = crl::time(30000),
	});

	runner->add({
		.name = u"MTProto loopback: canceled callback stays suppressed"_q,
		.skipReason = [state, setupRefusal] {
			return !state->firstRequestOk
				? u"initial RPC did not pass"_q
				: setupRefusal();
		},
		.run = [state] {
			state->cancelCallbacks = 0;
			state->canceledRequest = state->mtp->send(
				MTPhelp_GetNearestDc(),
				[state](const MTP::Response &) {
					++state->cancelCallbacks;
					return true;
				},
				[state](const MTP::Error &, const MTP::Response &) {
					++state->cancelCallbacks;
					return true;
				});
			state->mtp->cancel(state->canceledRequest);
			state->cancelStarted = crl::now();
		},
		.until = [state] {
			return crl::now() - state->cancelStarted >= crl::time(750);
		},
		.then = [state] {
			state->cancelOk = !state->mtp->hasCallback(
				state->canceledRequest)
				&& state->cancelCallbacks == 0;
			Check(
				state->cancelOk,
				u"cancel removes the request callback before a loopback reply can call it"_q,
				u"callbackCount=%1 stillRegistered=%2"_q.arg(
					state->cancelCallbacks)
					.arg(state->mtp->hasCallback(
						state->canceledRequest) ? 1 : 0));
		},
		.timeout = crl::time(3000),
	});

	runner->add({
		.name = u"MTProto loopback: reconnect and second encrypted RPC"_q,
		.skipReason = [state, setupRefusal] {
			return !state->cancelOk
				? u"cancellation assertion did not pass"_q
				: setupRefusal();
		},
		.run = [state] {
			state->mtp->restart(kDcId);
			SendNearestRequest(state);
		},
		.until = [state] {
			return state->requestDone;
		},
		.then = [state] {
			const auto ok = state->requestError.isEmpty()
				&& state->responseCount == 1
				&& state->country == u"NL"_q
				&& state->thisDc == kDcId
				&& state->nearestDc == kDcId;
			Check(
				ok,
				u"restarted Desktop MTProto session reconnects and completes the RPC once"_q,
				state->requestError.isEmpty()
					? u"country=%1 thisDc=%2 nearestDc=%3 callbacks=%4"_q.arg(
						state->country)
						.arg(state->thisDc)
						.arg(state->nearestDc)
						.arg(state->responseCount)
					: state->requestError);
		},
		.timeout = crl::time(30000),
	});
	return true;
}

[[maybe_unused]] const auto RegisteredLoopbackSmoke = [] {
	RegisterScenarioProvider(&RegisterLoopbackSmoke);
	return true;
}();

} // namespace

bool InstallLoopbackServerRsaKey(
		MTP::DcOptions &options,
		const QString &pem,
		QString &error) {
	if (!pem.startsWith(u"-----BEGIN RSA PUBLIC KEY-----"_q)
		|| !pem.endsWith(u"-----END RSA PUBLIC KEY-----"_q)) {
		error = u"the pinned loopback server did not provide a PEM RSA key"_q;
		return false;
	}
	const auto latin1 = pem.toLatin1();
	auto key = MTP::details::RSAPublicKey(bytes::make_span(
		latin1.constData(),
		size_t(latin1.size())));
	if (!key.valid() || key.getN().size() != 256) {
		error = u"the pinned loopback server RSA key is invalid"_q;
		return false;
	}
	auto &keys = options.*Get(DcOptionsPublicKeysTag());
	const auto fingerprint = key.fingerprint();
	if (!keys.emplace(fingerprint, std::move(key)).second) {
		error = u"the pinned loopback RSA fingerprint already exists"_q;
		return false;
	}
	return true;
}

} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
