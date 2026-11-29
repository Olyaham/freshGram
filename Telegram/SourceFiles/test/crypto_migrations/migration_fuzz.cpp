#include "core/application.h"

#include <QtCore/QByteArray>

#include "ayu/data/fresh_legacy_copy.h"
#include "ayu/data/fresh_vault.h"
#include "ayu/data/message_rows.h"
#include "ayu/libs/sqlite/sqlite3.h"
#include "ayu/secret/secret_vault.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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
		return "ayu1:" + bytes.toBase64().toStdString();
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
	const auto code = bounded
		? sqlite3_bind_blob(
			statement,
			index,
			data,
			int(bounded),
			SQLITE_TRANSIENT)
		: sqlite3_bind_zeroblob(statement, index, 0);
	if (code != SQLITE_OK) {
		std::abort();
	}
}

void Require(bool condition) {
	if (!condition) {
		std::abort();
	}
}

[[nodiscard]] int ScalarInt(sqlite3 *db, const char *sql) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) == SQLITE_OK);
	Require(sqlite3_step(statement) == SQLITE_ROW);
	const auto result = sqlite3_column_int(statement, 0);
	Require(sqlite3_step(statement) == SQLITE_DONE);
	Require(sqlite3_finalize(statement) == SQLITE_OK);
	return result;
}

[[nodiscard]] std::vector<unsigned char> DatabaseImage(
		sqlite3 *db,
		const char *schema) {
	auto size = sqlite3_int64();
	const auto data = sqlite3_serialize(db, schema, &size, 0);
	Require(data && size > 0);
	const auto result = std::vector<unsigned char>(data, data + size);
	sqlite3_free(data);
	return result;
}

[[nodiscard]] std::string ExpectedStoredText(
		const std::string &stored,
		const std::string &context) {
	if (stored.starts_with("ayu1:")) {
		const auto encoded = QByteArray::fromBase64Encoding(
			QByteArray::fromStdString(stored.substr(5)),
			QByteArray::AbortOnBase64DecodingErrors);
		if (encoded) {
			auto plain = std::vector<unsigned char>();
			if (OpenEnvelope(
					reinterpret_cast<const unsigned char*>(
						encoded.decoded.constData()),
					std::size_t(encoded.decoded.size()),
					context,
					plain)) {
				return std::string(plain.begin(), plain.end());
			}
		}
	}
	return stored;
}

[[nodiscard]] std::vector<unsigned char> ExpectedStoredBlob(
		const std::uint8_t *data,
		std::size_t size,
		const std::string &context) {
	auto plain = std::vector<unsigned char>();
	return OpenEnvelope(data, size, context, plain)
		? plain
		: (size ? std::vector<unsigned char>(data, data + size)
				: std::vector<unsigned char>());
}

void ExerciseMigrationParsers(
		const std::uint8_t *data,
	std::size_t size) {
	auto db = static_cast<sqlite3 *>(nullptr);
	if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
		sqlite3_close(db);
		std::abort();
	}
	const auto close = [&] { sqlite3_close(db); };
	char *schemaError = nullptr;
	const auto schema = sqlite3_exec(
		db,
		"CREATE TABLE main.SchemaVersion ("
		"id INTEGER PRIMARY KEY, version INTEGER);"
		"INSERT INTO main.SchemaVersion VALUES (1, 2);"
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
		"CREATE TABLE legacy.SchemaVersion ("
		"id INTEGER PRIMARY KEY, version INTEGER);"
		"INSERT INTO legacy.SchemaVersion VALUES (1, 2);"
		"CREATE TABLE legacy.DeletedMessage ("
		"fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
		"messageId INTEGER, text TEXT, textEntities BLOB, mediaPath TEXT, "
		"hqThumbPath TEXT, fwdName TEXT);"
		"CREATE TABLE legacy.FuzzCopy (id INTEGER PRIMARY KEY, body TEXT, data BLOB);"
		"CREATE TABLE main.FuzzCopy (id INTEGER PRIMARY KEY, body TEXT, data BLOB);",
		nullptr,
		nullptr,
		&schemaError);
	if (schema != SQLITE_OK) {
		sqlite3_free(schemaError);
		close();
		std::abort();
	}
	auto insert = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
			db,
			"INSERT INTO legacy.DeletedMessage "
			"(fakeId, userId, dialogId, messageId, text, textEntities, "
			"mediaPath, hqThumbPath, fwdName) "
			"VALUES (?1, 7, -3, ?2, ?3, ?4, ?5, ?6, ?7)",
			-1,
			&insert,
			nullptr) == SQLITE_OK);
	struct RowInput {
		int messageId = 0;
		std::string text;
		std::string media;
		std::string thumbnail;
		std::string forwarder;
	};
	auto rows = std::vector<RowInput>();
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
		Require(sqlite3_bind_int(insert, 1, int(mode + 1)) == SQLITE_OK);
		Require(sqlite3_bind_int(insert, 2, messageId) == SQLITE_OK);
		Require(sqlite3_bind_text(
			insert,
			3,
			text.data(),
			int(text.size()),
			SQLITE_TRANSIENT) == SQLITE_OK);
		Bind(insert, 4, data, size);
		Require(sqlite3_bind_text(
			insert,
			5,
			media.data(),
			int(media.size()),
			SQLITE_TRANSIENT) == SQLITE_OK);
		Require(sqlite3_bind_text(
			insert,
			6,
			thumbnail.data(),
			int(thumbnail.size()),
			SQLITE_TRANSIENT) == SQLITE_OK);
		Require(sqlite3_bind_text(
			insert,
			7,
			forwarder.data(),
			int(forwarder.size()),
			SQLITE_TRANSIENT) == SQLITE_OK);
		Require(sqlite3_step(insert) == SQLITE_DONE);
		Require(sqlite3_reset(insert) == SQLITE_OK);
		Require(sqlite3_clear_bindings(insert) == SQLITE_OK);
		rows.push_back({
			messageId,
			text,
			media,
			thumbnail,
			forwarder,
		});
	}
	Require(sqlite3_finalize(insert) == SQLITE_OK);

	auto copyInsert = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
			db,
			"INSERT INTO legacy.FuzzCopy(id, body, data) VALUES(1, ?1, ?2)",
			-1,
			&copyInsert,
			nullptr) == SQLITE_OK);
	const auto copyText = TextInput(
		data,
		size,
		size ? data[0] % 4 : 0,
		"fuzz:copy");
	Require(sqlite3_bind_text(
			copyInsert,
			1,
			copyText.data(),
			int(copyText.size()),
			SQLITE_TRANSIENT) == SQLITE_OK);
	Bind(copyInsert, 2, data, size);
	Require(sqlite3_step(copyInsert) == SQLITE_DONE);
	Require(sqlite3_finalize(copyInsert) == SQLITE_OK);

	const auto sourceBefore = DatabaseImage(db, "legacy");
	const auto targetBefore = DatabaseImage(db, "main");
	const auto result = FreshLegacyCopy::RunAndCommit(
		db,
		"legacy",
		4,
		OpenEnvelope);
	const auto sourceAfter = DatabaseImage(db, "legacy");
	Require(sourceAfter == sourceBefore);
	if (!result.ok) {
		Require(DatabaseImage(db, "main") == targetBefore);
		// Mode 2's odd-byte case deliberately damages a correctly bound
		// FGV2 envelope. It must fail before publishing any target rows.
		if (size && (data[0] & 1)) {
			Require(!result.error.empty());
		}
		close();
		return;
	}

	Require(!(size && (data[0] & 1)));
	Require(ScalarInt(
		db,
		"SELECT version FROM main.SchemaVersion WHERE id = 1") == 4);
	Require(ScalarInt(
		db,
		"SELECT count(*) FROM main.DeletedMessageV2") == 4);
	Require(ScalarInt(
		db,
		"SELECT count(*) FROM main.FuzzCopy WHERE id = 1") == 1);

	auto copyRead = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
		db,
		"SELECT body, data FROM main.FuzzCopy WHERE id = 1",
		-1,
		&copyRead,
		nullptr) == SQLITE_OK);
	Require(sqlite3_step(copyRead) == SQLITE_ROW);
	Require(sqlite3_column_type(copyRead, 0) == SQLITE_TEXT);
	const auto copiedText = sqlite3_column_text(copyRead, 0);
	const auto copiedTextSize = sqlite3_column_bytes(copyRead, 0);
	Require(copiedTextSize == int(copyText.size()));
	Require(!copiedTextSize
		|| std::memcmp(copiedText, copyText.data(), size_t(copiedTextSize)) == 0);
	Require(sqlite3_column_type(copyRead, 1) == SQLITE_BLOB);
	const auto copiedBlob = static_cast<const std::uint8_t*>(
		sqlite3_column_blob(copyRead, 1));
	const auto copiedBlobSize = sqlite3_column_bytes(copyRead, 1);
	Require(copiedBlobSize == int(size));
	Require(!copiedBlobSize
		|| std::memcmp(copiedBlob, data, size_t(copiedBlobSize)) == 0);
	Require(sqlite3_step(copyRead) == SQLITE_DONE);
	Require(sqlite3_finalize(copyRead) == SQLITE_OK);

	auto messageRows = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
		db,
		"SELECT text, textEntities, mediaPath, extra "
		"FROM main.DeletedMessageV2 WHERE messageId = ?1",
		-1,
		&messageRows,
		nullptr) == SQLITE_OK);
	for (const auto &row : rows) {
		const auto context = "ayu-row-v1:DeletedMessage:7:-3:"
			+ std::to_string(row.messageId) + ":";
		Require(sqlite3_bind_int(messageRows, 1, row.messageId) == SQLITE_OK);
		Require(sqlite3_step(messageRows) == SQLITE_ROW);
		Require(sqlite3_column_type(messageRows, 0) == SQLITE_TEXT);
		const auto actualText = sqlite3_column_text(messageRows, 0);
		const auto actualTextSize = sqlite3_column_bytes(messageRows, 0);
		const auto expectedText = ExpectedStoredText(
			row.text,
			context + "text");
		Require(actualTextSize == int(expectedText.size()));
		Require(!actualTextSize
			|| std::memcmp(
				actualText,
				expectedText.data(),
				size_t(actualTextSize)) == 0);

		Require(sqlite3_column_type(messageRows, 1) == SQLITE_BLOB);
		const auto actualEntities = static_cast<const std::uint8_t*>(
			sqlite3_column_blob(messageRows, 1));
		const auto actualEntitiesSize = sqlite3_column_bytes(messageRows, 1);
		const auto expectedEntities = ExpectedStoredBlob(
			data,
			size,
			context + "textEntities");
		Require(actualEntitiesSize == int(expectedEntities.size()));
		Require(!actualEntitiesSize
			|| std::memcmp(
				actualEntities,
				expectedEntities.data(),
				size_t(actualEntitiesSize)) == 0);

		Require(sqlite3_column_type(messageRows, 2) == SQLITE_TEXT);
		const auto actualMedia = sqlite3_column_text(messageRows, 2);
		const auto actualMediaSize = sqlite3_column_bytes(messageRows, 2);
		const auto expectedMedia = ExpectedStoredText(
			row.media,
			context + "mediaPath");
		Require(actualMediaSize == int(expectedMedia.size()));
		Require(!actualMediaSize
			|| std::memcmp(
				actualMedia,
				expectedMedia.data(),
				size_t(actualMediaSize)) == 0);

		const auto actualExtra = static_cast<const char*>(
			sqlite3_column_blob(messageRows, 3));
		const auto actualExtraSize = sqlite3_column_bytes(messageRows, 3);
		const auto encodedExtra = actualExtraSize
			? std::vector<char>(
				actualExtra,
				actualExtra + actualExtraSize)
			: std::vector<char>();
		auto decodedExtra = FreshMessageRows::Extra();
		Require(FreshMessageRows::DecodeExtra(encodedExtra, decodedExtra));
		Require(decodedExtra.hqThumbPath == ExpectedStoredText(
			row.thumbnail,
			context + "hqThumbPath"));
		Require(decodedExtra.fwdName == ExpectedStoredText(
			row.forwarder,
			context + "fwdName"));
		Require(sqlite3_step(messageRows) == SQLITE_DONE);
		Require(sqlite3_reset(messageRows) == SQLITE_OK);
		Require(sqlite3_clear_bindings(messageRows) == SQLITE_OK);
	}
	Require(sqlite3_finalize(messageRows) == SQLITE_OK);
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
