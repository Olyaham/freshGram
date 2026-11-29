#include "core/application.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include "ayu/data/fresh_legacy_copy.h"
#include "ayu/data/fresh_migration_v4.h"
#include "ayu/data/fresh_vault.h"
#include "ayu/data/message_rows.h"
#include "ayu/libs/sqlite/sqlite3.h"
#include "ayu/secret/secret_vault.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace FreshStorage {

std::string CurrentPath(const std::string &path) {
	return path;
}

} // namespace FreshStorage

namespace {

using FreshSecret::Bytes;
namespace Vault = FreshSecret::Vault;

bool OpenEnvelope(
		const unsigned char *sealed,
		std::size_t size,
		const std::string &context,
		std::vector<unsigned char> &plain) {
	if (!sealed || !size) {
		return false;
	}
	const auto stored = Bytes(sealed, sealed + size);
	auto opened = Bytes();
	if (!Vault::Open(stored, opened, context)) {
		return false;
	}
	plain.assign(opened.begin(), opened.end());
	return true;
}

[[nodiscard]] std::string TextInput(
		const std::uint8_t *data,
		std::size_t size,
		unsigned mode,
		const std::string &context) {
	if (mode == 1 || mode == 2) {
		const auto plain = size
			? Bytes(data, data + size)
			: Bytes();
		auto sealed = Vault::Seal(plain, context);
		if (mode == 2 && size && (data[0] & 1) && !sealed.empty()) {
			sealed.back() ^= 0x80;
		}
		const auto bytes = QByteArray(
			reinterpret_cast<const char*>(sealed.data()),
			qsizetype(sealed.size()));
		return (mode == 2 ? "ayu2:" : "ayu1:")
			+ bytes.toBase64().toStdString();
	}
	const auto bytes = size
		? QByteArray(reinterpret_cast<const char*>(data), qsizetype(size))
		: QByteArray();
	if (mode == 3) {
		return "ayu1:" + bytes.toBase64().toStdString();
	}
	return size
		? std::string(bytes.constData(), size_t(bytes.size()))
		: std::string();
}

void Bind(
		sqlite3_stmt *statement,
		int index,
		const std::uint8_t *data,
		std::size_t size) {
	const auto bounded = std::min<std::size_t>(
		size,
		std::size_t(64 * 1024));
	sqlite3_bind_blob(
		statement,
		index,
		data,
		int(bounded),
		SQLITE_TRANSIENT);
}

void ExerciseMigrationParsers(
		const std::uint8_t *data,
		std::size_t size) {
	auto db = static_cast<sqlite3 *>(nullptr);
	if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
		sqlite3_close(db);
		return;
	}
	const auto close = [&] { sqlite3_close(db); };
	char *message = nullptr;
	const auto schema = sqlite3_exec(
		db,
		"CREATE TABLE main.DeletedMessageV2 ("
		"fakeId INTEGER PRIMARY KEY AUTOINCREMENT, userId INTEGER, dialogId INTEGER, "
		"messageId INTEGER, topicId INTEGER, fromId INTEGER, groupedId INTEGER, "
		"date INTEGER, flags INTEGER, editDate INTEGER, views INTEGER, "
		"replyMessageId INTEGER, replyTopId INTEGER, replyForumTopic INTEGER, "
		"entityCreateDate INTEGER, text TEXT, textEntities BLOB, mediaPath TEXT, "
		"documentType INTEGER, documentSerialized BLOB, postAuthor TEXT, extra BLOB);"
		"CREATE TABLE main.EditedMessageV2 ("
		"fakeId INTEGER PRIMARY KEY AUTOINCREMENT, userId INTEGER, dialogId INTEGER, "
		"messageId INTEGER, topicId INTEGER, fromId INTEGER, groupedId INTEGER, "
		"date INTEGER, flags INTEGER, editDate INTEGER, views INTEGER, "
		"replyMessageId INTEGER, replyTopId INTEGER, replyForumTopic INTEGER, "
		"entityCreateDate INTEGER, text TEXT, textEntities BLOB, mediaPath TEXT, "
		"documentType INTEGER, documentSerialized BLOB, postAuthor TEXT, extra BLOB);"
		"ATTACH DATABASE ':memory:' AS legacy;"
		"CREATE TABLE legacy.DeletedMessage ("
		"fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
		"messageId INTEGER, text TEXT, textEntities BLOB, mediaPath TEXT, "
		"hqThumbPath TEXT, fwdName TEXT);"
		"CREATE TABLE legacy.FuzzCopy (id INTEGER PRIMARY KEY, body TEXT, data BLOB);"
		"CREATE TABLE main.FuzzCopy (id INTEGER PRIMARY KEY, body TEXT, data BLOB);",
		nullptr,
		nullptr,
		&message);
	if (schema != SQLITE_OK) {
		sqlite3_free(message);
		close();
		return;
	}
	auto insert = static_cast<sqlite3_stmt *>(nullptr);
	if (sqlite3_prepare_v2(
			db,
			"INSERT INTO legacy.DeletedMessage "
			"(fakeId, userId, dialogId, messageId, text, textEntities, "
			"mediaPath, hqThumbPath, fwdName) "
			"VALUES (?1, 7, -3, ?2, ?3, ?4, ?5, ?6, ?7)",
			-1,
			&insert,
			nullptr) == SQLITE_OK) {
		for (auto mode = 0U; mode != 4; ++mode) {
			const auto messageId = 42 + int(mode);
			const auto context = "ayu-row-v1:DeletedMessage:7:-3:"
				+ std::to_string(messageId) + ":";
			const auto text = TextInput(
				data,
				size,
				mode,
				context + "text");
			const auto media = TextInput(
				data,
				size,
				mode == 1 ? 1 : 0,
				context + "mediaPath");
			const auto thumbnail = TextInput(
				data,
				size,
				mode == 2 ? 1 : 0,
				context + "hqThumbPath");
			const auto forwarder = TextInput(
				data,
				size,
				mode == 3 ? 1 : 0,
				context + "fwdName");
			sqlite3_bind_int(insert, 1, int(mode + 1));
			sqlite3_bind_int(insert, 2, messageId);
			sqlite3_bind_text(
				insert,
				3,
				text.data(),
				int(text.size()),
				SQLITE_TRANSIENT);
			Bind(insert, 4, data, size);
			sqlite3_bind_text(
				insert,
				5,
				media.data(),
				int(media.size()),
				SQLITE_TRANSIENT);
			sqlite3_bind_text(
				insert,
				6,
				thumbnail.data(),
				int(thumbnail.size()),
				SQLITE_TRANSIENT);
			sqlite3_bind_text(
				insert,
				7,
				forwarder.data(),
				int(forwarder.size()),
				SQLITE_TRANSIENT);
			sqlite3_step(insert);
			sqlite3_reset(insert);
			sqlite3_clear_bindings(insert);
		}
	}
	sqlite3_finalize(insert);

	auto copy = static_cast<sqlite3_stmt *>(nullptr);
	if (sqlite3_prepare_v2(
			db,
			"INSERT INTO legacy.FuzzCopy(id, body, data) VALUES(1, ?1, ?2)",
			-1,
			&copy,
			nullptr) == SQLITE_OK) {
		const auto text = TextInput(
			data,
			size,
			size ? data[0] % 4 : 0,
			"fuzz:copy");
		sqlite3_bind_text(
			copy,
			1,
			text.data(),
			int(text.size()),
			SQLITE_TRANSIENT);
		Bind(copy, 2, data, size);
		sqlite3_step(copy);
	}
	sqlite3_finalize(copy);

	auto extra = FreshMessageRows::Extra();
	if (size) {
		(void)FreshMessageRows::DecodeExtra(
			std::vector<char>(
				reinterpret_cast<const char*>(data),
				reinterpret_cast<const char*>(data) + size),
			extra);
	} else {
		(void)FreshMessageRows::DecodeExtra({}, extra);
	}

	auto error = std::string();
	(void)FreshMigrationV4::Preflight(
		db,
		"legacy",
		OpenEnvelope,
		error);
	(void)FreshLegacyCopy::Run(db, "legacy", OpenEnvelope);
	close();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(
		const std::uint8_t *data,
		std::size_t size) {
	if ((!data && size) || size > 64 * 1024) {
		return 0;
	}
	TestRuntime::ResetKey();
	FreshVault::SetKey(Core::App().domain().local().localKey());
	ExerciseMigrationParsers(data, size);
	return 0;
}
