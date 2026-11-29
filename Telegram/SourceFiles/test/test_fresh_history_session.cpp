/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "test/test_agent.h"
#include "test/test_chat_menu.h"
#include "test/test_mtproto_loopback.h"
#include "test/test_log.h"
#include "test/test_runner.h"

#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_folder.h"
#include "data/data_session.h"
#include "history/history.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mtproto/mtproto_config.h"
#include "mtproto/mtproto_dc_options.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QRegularExpression>

namespace Test {
namespace {

constexpr auto kEndpointEnvironment = "TDESKTOP_TEST_FRESH_HISTORY_ENDPOINT";
constexpr auto kScenarioEnvironment = "TDESKTOP_TEST_FRESH_HISTORY_MENU";
constexpr auto kScenarioToken = "loopback-synthetic";
constexpr auto kDatacenterId = 2;
constexpr auto kSyntheticUserId = uint64(74700011);

struct State {
	Main::Account *account = nullptr;
	Main::Session *session = nullptr;
	History *history = nullptr;
	QString gate;
	QString setupError;
	QString endpoint;
	int port = 0;
	bool prepared = false;
};

bool ParseLoopbackEndpoint(State &state) {
	state.endpoint = qEnvironmentVariable(kEndpointEnvironment);
	const auto match = QRegularExpression(
		u"^127\\.0\\.0\\.1:([0-9]{1,5})$"_q).match(state.endpoint);
	if (!match.hasMatch()) {
		state.setupError = u"endpoint must be explicitly set to "
			u"127.0.0.1:port"_q;
		return false;
	}
	auto ok = false;
	state.port = match.captured(1).toInt(&ok);
	if (!ok || state.port <= 0 || state.port > 65535) {
		state.setupError = u"loopback endpoint port is invalid"_q;
		return false;
	}
	return true;
}

bool InstallLoopbackDcOptions(State &state, Main::Account &account) {
	auto &proxy = Core::App().settings().proxy();
	if (proxy.isEnabled()) {
		state.setupError = u"an enabled or system proxy prevents a "
			u"loopback-only History fixture"_q;
		return false;
	}
	if (proxy.isSystem()) {
		proxy.setSettings(MTP::ProxyData::Settings::Disabled);
		proxy.connectionTypeChangesNotify();
	}
	if (!proxy.isDisabled()) {
		state.setupError = u"the History fixture could not disable proxy routing"_q;
		return false;
	}
	auto options = QVector<MTPDcOption>();
	const auto flags = MTP::DcOptions::Flag::f_static | 0;
	options.push_back(MTP_dcOption(
		MTP_flags(flags),
		MTP_int(kDatacenterId),
		MTP_string(u"127.0.0.1"_q),
		MTP_int(state.port),
		MTPbytes()));
	account.mtp().config().dcOptions().setFromList(
		MTP_vector<MTPDcOption>(options));
	if (!InstallLoopbackServerRsaKey(
			account.mtp().config().dcOptions(),
			qEnvironmentVariable("TDESKTOP_TEST_MTP_RSA_KEY_PEM"),
			state.setupError)) {
		return false;
	}
	const auto ids = account.mtp().config().dcOptions().configEnumDcIds();
	if (account.mtp().environment() != MTP::Environment::Test
		|| ids.size() != 1
		|| ids.front() != kDatacenterId) {
		state.setupError = u"the synthetic account did not retain exactly "
			u"one Test datacenter"_q;
		return false;
	}
	const auto variants = account.mtp().dcOptions().lookup(
		kDatacenterId,
		MTP::DcType::Regular,
		false);
	const auto &ipv4 = variants.data[MTP::DcOptions::Variants::IPv4]
		[MTP::DcOptions::Variants::Tcp];
	if (ipv4.size() != 1
		|| ipv4.front().ip != "127.0.0.1"
		|| ipv4.front().port != state.port) {
		state.setupError = u"the Test datacenter is not pinned to the "
			u"explicit loopback endpoint"_q;
		return false;
	}
	return true;
}

MTPUser SyntheticSelf() {
	using Flag = MTPDuser::Flag;
	return MTP_user(
		MTP_flags(Flag::f_self),
		MTP_long(kSyntheticUserId),
		MTPlong(), // access_hash
		MTP_string(u"FreshGram synthetic history"_q), // first_name
		MTPstring(), // last_name
		MTPstring(), // username
		MTPstring(), // phone
		MTPUserProfilePhoto(),
		MTPUserStatus(),
		MTPint(), // bot_info_version
		MTPVector<MTPRestrictionReason>(),
		MTPstring(), // bot_inline_placeholder
		MTPstring(), // lang_code
		MTPEmojiStatus(),
		MTPVector<MTPUsername>(),
		MTPRecentStory(),
		MTPPeerColor(), // color
		MTPPeerColor(), // profile_color
		MTPint(), // bot_active_users
		MTPlong(), // bot_verification_icon
		MTPlong(), // send_paid_messages_stars
		MTPlong()); // linked_community_id
}

void Prepare(State &state) {
	if (!ParseLoopbackEndpoint(state)) {
		return;
	}
	auto &domain = Core::App().domain();
	if (!domain.started()) {
		state.setupError = u"the main domain is not started"_q;
		return;
	}
	if (ranges::any_of(domain.accounts(), [](const auto &entry) {
			return entry.account->mtp().environment()
				== MTP::Environment::Test;
		})) {
		state.setupError = u"the disposable profile already contains a "
			u"Test account; use a fresh profile"_q;
		return;
	}

	const auto added = domain.add(MTP::Environment::Test);
	if (!InstallLoopbackDcOptions(state, *added)) {
		return;
	}
	domain.activate(added);
	added->createSession(
		SyntheticSelf(),
		std::make_unique<Main::SessionSettings>());

	state.account = added;
	state.session = &added->session();
	state.history = state.session->data().history(
		state.session->userPeerId());
	state.history->setFolder(
		state.session->data().folder(Data::Folder::kId));
	state.history->markLoadedAtTop();

	state.prepared = (state.history->folderKnown()
		&& state.history->loadedAtTop()
		&& state.history->loadedAtBottom()
		&& !state.history->maybeMessages());
	if (!state.prepared) {
		state.setupError = u"the synthetic Saved Messages history did "
			u"not reach the empty, fully-loaded fixture shape"_q;
	}
}

bool SessionControllerReady(const State &state) {
	const auto controller = Core::App().activePrimaryWindow();
	const auto navigation = controller
		? controller->sessionController()
		: nullptr;
	return state.prepared
		&& navigation
		&& (&navigation->session() == state.session);
}

bool RegisterFreshHistoryMenu(not_null<Runner*> runner) {
	if (!Active()
		|| qEnvironmentVariable(kScenarioEnvironment)
			!= QString::fromLatin1(kScenarioToken)) {
		return false;
	}
	const auto state = std::make_shared<State>();
	runner->add({
		.name = u"FreshGram History UI: create an isolated synthetic Test "
			u"session on loopback"_q,
		.run = [state] {
			Prepare(*state);
		},
		.until = [state] {
			return !state->setupError.isEmpty()
				|| SessionControllerReady(*state);
		},
		.then = [state] {
			const auto ready = SessionControllerReady(*state);
			Check(
				ready,
				u"the synthetic Test session is shown by the primary "
					u"window and Saved Messages history is ready"_q,
				state->setupError.isEmpty()
					? u"endpoint=%1 environment=Test folderKnown=%2 "
						u"loadedAtTop=%3 loadedAtBottom=%4 messagesIndex=%5"_q
						.arg(state->endpoint)
						.arg(state->history->folderKnown() ? 1 : 0)
						.arg(state->history->loadedAtTop() ? 1 : 0)
						.arg(state->history->loadedAtBottom() ? 1 : 0)
						.arg(state->history->maybeMessages() ? 1 : 0)
					: state->setupError);
			if (!ready) {
				state->gate = u"synthetic Test session setup failed"_q;
			}
		},
		.timeout = kStartupStageTimeout,
		.timeoutDetails = [state] {
			return state->setupError.isEmpty()
				? u"primary window has not adopted the synthetic session"_q
				: state->setupError;
		},
	});
	runner->addGated([state] {
		return state->gate;
	}, [=] {
		AppendChatListMenuSelfTest(runner);
	});
	return true;
}

[[maybe_unused]] const auto RegisteredFreshHistoryMenu = [] {
	RegisterScenarioProvider(&RegisterFreshHistoryMenu);
	return true;
}();

} // namespace
} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
