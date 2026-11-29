/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "test/test_fresh_startup_fixture.h"

#include "ayu/ayu_settings.h"
#include "ayu/data/ayu_database.h"
#include "ayu/data/fresh_vault.h"
#include "ayu/data/message_types.h"
#include "ayu/libs/sqlite/sqlite3.h"
#include "test/test_agent.h"
#include "test/test_log.h"
#include "test/test_runner.h"

#include "settings.h"

#include <QtCore/QDir>
#include <QtCore/QFile>

#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

namespace Test {
namespace {

constexpr auto kFixtureEnvironment = "TDESKTOP_TEST_FRESH_STARTUP_FIXTURE";
constexpr auto kFixtureName = "historical-v4";
constexpr auto kSyntheticUserId = uint64(74700001);
constexpr auto kSyntheticShadowBanId = int64(74700002);
constexpr auto kSyntheticDialogId = ID(-74700003);
constexpr auto kSyntheticMessageId = 747;
constexpr auto kSyntheticMessageText = "synthetic whole-snapshot message";

struct FixtureState {
	bool accountPrepared = false;
	bool accountAttachObserved = false;
	bool accountAttachReadBack = false;
	bool accountGhostReadMessages = true;
	bool accountGhostReadStories = true;
	bool accountShadowBanReadBack = false;
	bool accountUsesGlobalGhostMode = true;
	bool databasePrepared = false;
	bool snapshotRetained = false;
	QString accountError;
	QString databaseError;
	std::vector<DeletedMessage> importedMessages;
};

FixtureState &State() {
	static auto result = FixtureState();
	return result;
}

bool Requested() {
	return Active()
		&& qEnvironmentVariable(kFixtureEnvironment)
			== QString::fromLatin1(kFixtureName)
		&& QFile::exists(cWorkingDir() + u"testing"_q);
}

void SetError(QString &target, const char *message) {
	if (target.isEmpty()) {
		target = QString::fromUtf8(message);
	}
}

void Exec(sqlite3 *db, const char *sql) {
	auto error = static_cast<char*>(nullptr);
	const auto code = sqlite3_exec(db, sql, nullptr, nullptr, &error);
	const auto message = error ? std::string(error) : std::string();
	sqlite3_free(error);
	if (code != SQLITE_OK) {
		throw std::runtime_error(message.empty()
			? sqlite3_errmsg(db)
			: message);
	}
}

QByteArray HistoricalSnapshotImage() {
	auto db = static_cast<sqlite3*>(nullptr);
	if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
		throw std::runtime_error("could not create the synthetic v4 snapshot");
	}
	try {
		Exec(
			db,
			"CREATE TABLE SchemaVersion ("
			"id INTEGER PRIMARY KEY, version INTEGER);"
			"INSERT INTO SchemaVersion VALUES (1, 4);"
			"CREATE TABLE DeletedMessage ("
			"fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			"messageId INTEGER, text TEXT);"
			"CREATE TABLE EditedMessage ("
			"fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			"messageId INTEGER, text TEXT);");

		auto statement = static_cast<sqlite3_stmt*>(nullptr);
		auto code = sqlite3_prepare_v2(
			db,
			"INSERT INTO DeletedMessage "
			"(fakeId, userId, dialogId, messageId, text) "
			"VALUES (1, ?1, ?2, ?3, ?4)",
			-1,
			&statement,
			nullptr);
		if (code == SQLITE_OK) {
			code = sqlite3_bind_int64(statement, 1, kSyntheticUserId);
		}
		if (code == SQLITE_OK) {
			code = sqlite3_bind_int64(statement, 2, kSyntheticDialogId);
		}
		if (code == SQLITE_OK) {
			code = sqlite3_bind_int(statement, 3, kSyntheticMessageId);
		}
		if (code == SQLITE_OK) {
			code = sqlite3_bind_text(
				statement,
				4,
				kSyntheticMessageText,
				-1,
				SQLITE_STATIC);
		}
		if (code == SQLITE_OK) {
			code = sqlite3_step(statement);
			if (code == SQLITE_DONE) {
				code = SQLITE_OK;
			}
		}
		if (code != SQLITE_OK) {
			const auto error = std::string(sqlite3_errmsg(db));
			sqlite3_finalize(statement);
			throw std::runtime_error(
				"could not populate the synthetic v4 snapshot: " + error);
		}
		if (sqlite3_finalize(statement) != SQLITE_OK) {
			throw std::runtime_error(
				"could not finalize the synthetic v4 snapshot");
		}

		auto size = sqlite3_int64();
		const auto data = sqlite3_serialize(db, "main", &size, 0);
		if (!data || size <= 0) {
			throw std::runtime_error(
				"could not serialize the synthetic v4 snapshot");
		}
		const auto result = QByteArray(
			reinterpret_cast<const char*>(data),
			qsizetype(size));
		sqlite3_free(data);
		if (sqlite3_close(db) != SQLITE_OK) {
			throw std::runtime_error(
				"could not close the synthetic v4 snapshot");
		}
		db = nullptr;
		return result;
	} catch (...) {
		if (db) {
			sqlite3_close(db);
		}
		throw;
	}
}

bool RegisterFreshStartupFixture(not_null<Runner*> runner) {
	if (!Requested()) {
		return false;
	}
	const auto state = &State();
	runner->add({
		.name = u"FreshGram startup: production AYV1 attach and v4 snapshot import"_q,
		.run = [state] {
			state->importedMessages = AyuDatabase::getDeletedMessages(
				kSyntheticUserId,
				kSyntheticDialogId,
				0,
				0,
				0,
				10);
			state->snapshotRetained = QFile::exists(
				cWorkingDir() + u"tdata/freshdata_premigration_v4.enc"_q);
		},
		.then = [state] {
			const auto accountPassed = state->accountPrepared
				&& state->accountAttachObserved
				&& state->accountAttachReadBack
				&& state->accountError.isEmpty();
			Check(
				accountPassed,
				u"the real Storage::Domain startup path attached the "
					"synthetic AYV1 account vault"_q,
				state->accountError.isEmpty()
					? u"prepared=%1 attachReturned=%2 readBack=%3 "
						u"sendReadMessages=%4 sendReadStories=%5 "
						u"shadowBan=%6 globalGhost=%7"_q.arg(
						state->accountPrepared ? 1 : 0)
						.arg(state->accountAttachObserved ? 1 : 0)
						.arg(state->accountAttachReadBack ? 1 : 0)
						.arg(state->accountGhostReadMessages ? 1 : 0)
						.arg(state->accountGhostReadStories ? 1 : 0)
						.arg(state->accountShadowBanReadBack ? 1 : 0)
						.arg(state->accountUsesGlobalGhostMode ? 1 : 0)
					: state->accountError);
			Check(
				state->databasePrepared && state->databaseError.isEmpty(),
				u"the historical v4 whole-snapshot was staged before the "
					"real AyuDatabase::initialize call"_q,
				state->databaseError.isEmpty()
					? u"prepared=%1"_q.arg(
						state->databasePrepared ? 1 : 0)
					: state->databaseError);
			const auto messagePassed = state->importedMessages.size() == 1
				&& state->importedMessages.front().messageId
					== kSyntheticMessageId
				&& state->importedMessages.front().text
					== kSyntheticMessageText;
			Check(
				messagePassed,
				u"the production startup import exposed the synthetic v4 "
					"message from the current database"_q,
				u"rows=%1 messageId=%2 text=%3"_q.arg(
					state->importedMessages.size())
					.arg(state->importedMessages.empty()
						? 0
						: state->importedMessages.front().messageId)
					.arg(state->importedMessages.empty()
						? QString()
						: QString::fromStdString(
							state->importedMessages.front().text)));
			Check(
				state->snapshotRetained,
				u"the imported AYV1 snapshot was retained as the "
					"pre-migration source"_q,
				u"retained=%1"_q.arg(state->snapshotRetained ? 1 : 0));
		},
	});
	return true;
}

[[maybe_unused]] const auto RegisteredFreshStartupFixture = [] {
	RegisterScenarioProvider(&RegisterFreshStartupFixture);
	return true;
}();

} // namespace

void PrepareFreshStartupAccountFixture() {
	if (!Requested()) {
		return;
	}
	auto &state = State();
	if (state.accountPrepared || !state.accountError.isEmpty()) {
		return;
	}
	try {
		const auto path = cWorkingDir() + u"tdata/fresh_accounts.enc"_q;
		if (!FreshVault::HasKey()
			|| QFile::exists(path)
			|| !QDir().mkpath(cWorkingDir() + u"tdata"_q)) {
			SetError(
				state.accountError,
				"no local key, pre-existing account vault, or tdata directory");
			return;
		}
		// The production default routes every account to ghost user 0. Make
		// this fixture exercise the attached per-account record instead.
		AyuSettings::getInstance().setUseGlobalGhostMode(false);
		const auto plain = QByteArray(
			"{\"ghostModeSettings\":{\"74700001\":{"
			"\"sendReadMessages\":false,"
			"\"sendReadStories\":false}},"
			"\"shadowBanIds\":[74700002]}");
		if (!FreshVault::WriteSealedFile(path, plain)) {
			SetError(
				state.accountError,
				"could not write the synthetic AYV1 account fixture");
			return;
		}
		const auto reopened = FreshVault::ReadFile(path, true);
		if (!reopened || *reopened != plain) {
			SetError(
				state.accountError,
				"the synthetic account fixture did not round-trip");
			return;
		}
		state.accountPrepared = true;
	} catch (const std::exception &error) {
		state.accountError = QString::fromUtf8(error.what());
	}
}

void ObserveFreshStartupAccountAttach() {
	if (!Requested()) {
		return;
	}
	auto &state = State();
	state.accountAttachObserved = true;
	const auto &settings = AyuSettings::getInstance();
	const auto &ghost = AyuSettings::ghost(kSyntheticUserId);
	state.accountUsesGlobalGhostMode = settings.useGlobalGhostMode();
	state.accountGhostReadMessages = ghost.sendReadMessages();
	state.accountGhostReadStories = ghost.sendReadStories();
	state.accountShadowBanReadBack = settings.isShadowBanned(
		kSyntheticShadowBanId);
	state.accountAttachReadBack = state.accountPrepared
		&& state.accountError.isEmpty()
		&& !state.accountUsesGlobalGhostMode
		&& !state.accountGhostReadMessages
		&& !state.accountGhostReadStories
		&& state.accountShadowBanReadBack;
}

void PrepareFreshStartupDatabaseFixture() {
	if (!Requested()) {
		return;
	}
	auto &state = State();
	if (state.databasePrepared || !state.databaseError.isEmpty()) {
		return;
	}
	try {
		const auto root = cWorkingDir() + u"tdata/"_q;
		const auto snapshot = root + u"freshdata.enc"_q;
		if (!FreshVault::HasKey()
			|| QFile::exists(root + u"freshdata.sqlite"_q)
			|| QFile::exists(snapshot)
			|| QFile::exists(
				root + u"freshdata.sqlite.recovery_required"_q)
			|| !QDir().mkpath(root)) {
			SetError(
				state.databaseError,
				"no local key or the disposable profile already has "
				"database/recovery state");
			return;
		}
		const auto plain = HistoricalSnapshotImage();
		if (!FreshVault::WriteSealedFile(snapshot, plain)) {
			SetError(
				state.databaseError,
				"could not write the synthetic AYV1 v4 snapshot");
			return;
		}
		const auto reopened = FreshVault::ReadFile(snapshot, true);
		if (!reopened || *reopened != plain) {
			SetError(
				state.databaseError,
				"the synthetic v4 snapshot did not round-trip");
			return;
		}
		state.databasePrepared = true;
	} catch (const std::exception &error) {
		state.databaseError = QString::fromUtf8(error.what());
	}
}

} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
