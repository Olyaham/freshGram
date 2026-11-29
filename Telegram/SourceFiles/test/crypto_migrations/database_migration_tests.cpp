#include "core/application.h"

#include "ayu/data/fresh_legacy_copy.h"
#include "ayu/data/fresh_database_schema.h"
#include "ayu/data/fresh_migration_v4.h"
#include "ayu/data/fresh_migration_step.h"
#include "ayu/data/fresh_sqlite_metadata.h"
#include "ayu/data/fresh_database_state.h"
#include "ayu/data/fresh_vault.h"
#include "ayu/data/message_rows.h"
#include "ayu/libs/sqlite/sqlite3.h"
#include "ayu/secret/secret_vault.h"

#include <QtCore/QByteArray>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QSaveFile>
#include <QtCore/QTemporaryDir>

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace FreshStorage {

std::string CurrentPath(const std::string &path) { return path; }

} // namespace FreshStorage

namespace {

using FreshSecret::Bytes;
namespace Vault = FreshSecret::Vault;

constexpr auto kFgv1 =
		"46475631000102030405060708090a0b1461c62116d836f1ee8c1c54c7e18499"
		"5aeb18694151358b87d3a7718a77b7742d784b";
// Synthetic unsupported-prefix input. The audited repository history has no
// production writer for ayu2:; migration must preserve it by failing closed.
constexpr auto kUnverifiedAyu2Text =
		"ayu2:RkdWMmw6vMRQvqxRuLk6NaW47Wc7nxO5HIiFsDrNAAXUVD9D8oBBtGHQWJjO7+rQi0tghIoJjiDbkwQmcm8=";

void Require(bool condition, const char *message) {
	if (!condition) {
		throw std::runtime_error(message);
	}
}

void Exec(sqlite3 *db, const char *sql) {
	char *error = nullptr;
	if (sqlite3_exec(db, sql, nullptr, nullptr, &error) != SQLITE_OK) {
		const auto message = error ? error : sqlite3_errmsg(db);
		const auto copy = std::string(message);
		sqlite3_free(error);
		throw std::runtime_error(copy);
	}
}

[[nodiscard]] int ScalarInt(sqlite3 *db, const char *sql) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(
		sqlite3_prepare_v2(db, sql, -1, &statement, nullptr) == SQLITE_OK,
		"could not prepare a scalar query");
	Require(sqlite3_step(statement) == SQLITE_ROW,
			"scalar query did not return a row");
	const auto result = sqlite3_column_int(statement, 0);
	sqlite3_finalize(statement);
	return result;
}

bool OpenEnvelope(const unsigned char *sealed, std::size_t size,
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

[[nodiscard]] Bytes Seal(const std::string &plain, const std::string &context) {
	return Vault::Seal(Bytes(plain.begin(), plain.end()), context);
}

[[nodiscard]] std::string WrapText(const Bytes &sealed) {
	const auto encoded =
			QByteArray(reinterpret_cast<const char *>(sealed.data()),
					   qsizetype(sealed.size()))
					.toBase64();
	return "ayu1:" + encoded.toStdString();
}

void BindText(sqlite3_stmt *statement, int index, const std::string &value) {
	Require(sqlite3_bind_text(statement, index, value.data(), int(value.size()),
							  SQLITE_TRANSIENT) == SQLITE_OK,
			"could not bind synthetic text");
}

void BindBlob(sqlite3_stmt *statement, int index, const Bytes &value) {
	Require(sqlite3_bind_blob(statement, index, value.data(), int(value.size()),
							  SQLITE_TRANSIENT) == SQLITE_OK,
			"could not bind synthetic blob");
}

[[nodiscard]] Bytes ReadBlob(sqlite3_stmt *statement, int index) {
	const auto data = static_cast<const unsigned char *>(
			sqlite3_column_blob(statement, index));
	const auto size = sqlite3_column_bytes(statement, index);
	return data ? Bytes(data, data + size) : Bytes();
}

void WriteFile(const QString &path, const QByteArray &bytes) {
	auto file = QFile(path);
	Require(file.open(QIODevice::WriteOnly),
			"could not open synthetic media fixture");
	Require(file.write(bytes) == bytes.size(),
			"could not write synthetic media fixture");
	file.close();
}

[[nodiscard]] QByteArray ReadFile(const QString &path) {
	auto file = QFile(path);
	Require(file.open(QIODevice::ReadOnly),
			"could not read synthetic media fixture");
	return file.readAll();
}

void TestLegacySavedMediaMigration() {
	auto temporary = QTemporaryDir();
	Require(temporary.isValid(),
			"could not create a temporary media directory");
	const auto directory = temporary.path() + "/tdata/fresh_media";
	Require(QDir().mkpath(directory),
			"could not create synthetic media directory");
	const auto mediaPath = directory + "/7_-3_42.bin";
	const auto badPath = directory + "/7_-3_43.bin";
	const auto legacyV1Path = directory + "/7_-3_44.bin";
	const auto media = QByteArray("legacy saved media\0bytes", 24);
	const auto goodContext = "ayu-media-v1:./tdata/ayu_media/7_-3_42.bin";
	const auto badContext = "ayu-media-v1:./tdata/ayu_media/not-this-file.bin";
	const auto goodEnvelope =
			Vault::Seal(Bytes(media.begin(), media.end()), goodContext);
	const auto badEnvelope =
			Vault::Seal(Bytes(media.begin(), media.end()), badContext);
	const auto legacyV1 = QByteArray::fromHex(kFgv1);
	Require(!goodEnvelope.empty(), "could not seal synthetic legacy media");
	Require(!badEnvelope.empty(), "could not seal wrong-context media");
	WriteFile(mediaPath,
			  QByteArray(reinterpret_cast<const char *>(goodEnvelope.data()),
						 qsizetype(goodEnvelope.size())));
	WriteFile(badPath,
			  QByteArray(reinterpret_cast<const char *>(badEnvelope.data()),
						 qsizetype(badEnvelope.size())));
	WriteFile(legacyV1Path, legacyV1);

	FreshVault::SealFilesIn(directory);
	const auto migrated = ReadFile(mediaPath);
	Require(FreshVault::IsSealed(migrated),
			"authenticated FGV2 media was not atomically rewritten as AYV1");
	const auto opened = FreshVault::ReadFile(mediaPath, true);
	Require(opened && *opened == media,
			"migrated saved media did not roundtrip");
	const auto openedV1 = FreshVault::ReadFile(legacyV1Path, true);
	const auto expectedV1 =
			QByteArray::fromHex("6b6e6f776e007661756c74ff7061796c6f6164");
	Require(openedV1 && *openedV1 == expectedV1,
			"legacy FGV1 saved media was not migrated");
	Require(ReadFile(badPath) == QByteArray(reinterpret_cast<const char *>(
													badEnvelope.data()),
											qsizetype(badEnvelope.size())),
			"wrong-context saved media was modified instead of left intact");
	std::cout << "PASS legacy saved-media FGV2 migration\n";
}

void CreateCompactDeletedTable(sqlite3 *db) {
	Exec(db,
		 "CREATE TABLE DeletedMessageV2 ("
		 "fakeId INTEGER PRIMARY KEY AUTOINCREMENT, userId INTEGER, dialogId "
		 "INTEGER, "
		 "messageId INTEGER, topicId INTEGER, fromId INTEGER, groupedId "
		 "INTEGER, "
		 "date INTEGER, flags INTEGER, editDate INTEGER, views INTEGER, "
		 "replyMessageId INTEGER, replyTopId INTEGER, replyForumTopic INTEGER, "
		 "entityCreateDate INTEGER, text TEXT, textEntities BLOB, mediaPath "
		 "TEXT, "
		 "documentType INTEGER, documentSerialized BLOB, postAuthor TEXT, "
		 "extra BLOB)");
}

void CreateCompactEditedTable(sqlite3 *db) {
	Exec(db,
		 "CREATE TABLE EditedMessageV2 ("
		 "fakeId INTEGER PRIMARY KEY AUTOINCREMENT, userId INTEGER, dialogId "
		 "INTEGER, "
		 "messageId INTEGER, topicId INTEGER, fromId INTEGER, groupedId "
		 "INTEGER, "
		 "date INTEGER, flags INTEGER, editDate INTEGER, views INTEGER, "
		 "replyMessageId INTEGER, replyTopId INTEGER, replyForumTopic INTEGER, "
		 "entityCreateDate INTEGER, text TEXT, textEntities BLOB, mediaPath "
		 "TEXT, "
		 "documentType INTEGER, documentSerialized BLOB, postAuthor TEXT, "
		 "extra BLOB)");
}

void CreateUnverifiedAyu2Fixture(sqlite3 *db, int userId) {
	CreateCompactDeletedTable(db);
	Exec(db, "CREATE TABLE DeletedMessage ("
			 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			 "messageId INTEGER, text TEXT)");
	auto insert = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
					db,
					"INSERT INTO DeletedMessage VALUES (1, ?1, 2, 3, ?2)",
					-1,
					&insert,
					nullptr) == SQLITE_OK,
			"could not prepare unsupported-prefix fixture");
	Require(sqlite3_bind_int(insert, 1, userId) == SQLITE_OK,
			"could not bind unsupported-prefix context");
	BindText(insert, 2, kUnverifiedAyu2Text);
	Require(sqlite3_step(insert) == SQLITE_DONE,
			"could not insert unsupported-prefix fixture");
	sqlite3_finalize(insert);
}

void InsertDeletedFixtures(
		sqlite3 *db,
		bool mismatchedContext = false,
		bool mismatchedHqThumbContext = false) {
	Exec(db, "CREATE TABLE DeletedMessage ("
			 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			 "messageId INTEGER, "
			 "text TEXT, textEntities BLOB, fwdName TEXT, replySerialized "
			 "BLOB, mediaPath TEXT, hqThumbPath TEXT)");
	auto insert = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
					db,
					"INSERT INTO DeletedMessage "
					"(fakeId, userId, dialogId, messageId, text, textEntities, "
					"fwdName, replySerialized, mediaPath, hqThumbPath) "
					"VALUES (?1, 7, -3, ?2, ?3, ?4, ?5, ?6, ?7, ?8)",
					-1, &insert, nullptr) == SQLITE_OK,
			"could not prepare the synthetic message insert");

	const auto text42 = std::string("decrypted message \0 text", 24);
	const auto textContext = std::string("ayu-row-v1:DeletedMessage:7:-3:") +
							 (mismatchedContext ? "44" : "42") + ":text";
	const auto entitiesContext =
			"ayu-row-v1:DeletedMessage:7:-3:42:textEntities";
	const auto fwdContext = "ayu-row-v1:DeletedMessage:7:-3:42:fwdName";
	const auto replyContext =
			"ayu-row-v1:DeletedMessage:7:-3:42:replySerialized";
	const auto mediaPathContext = "ayu-row-v1:DeletedMessage:7:-3:42:mediaPath";
	const auto thumbContext = std::string("ayu-row-v1:DeletedMessage:7:-3:")
		+ (mismatchedHqThumbContext ? "44" : "42")
		+ ":hqThumbPath";
	const auto sealedText = Seal(text42, textContext);
	const auto sealedEntities =
			Vault::Seal(Bytes{0, 2, 128, 255}, entitiesContext);
	const auto sealedForwardName = Seal("historical channel", fwdContext);
	const auto sealedReply = Vault::Seal(Bytes{16, 0, 32, 255}, replyContext);
	const auto sealedMediaPath =
			Seal("./tdata/ayu_media/7_-3_42.bin", mediaPathContext);
	const auto sealedThumb = Seal("historical high-resolution thumbnail", thumbContext);
	Require(!sealedText.empty(), "could not seal synthetic text");
	Require(!sealedEntities.empty(), "could not seal synthetic entities");
	Require(!sealedForwardName.empty(),
			"could not seal synthetic forward name");
	Require(!sealedReply.empty(), "could not seal synthetic reply data");
	Require(!sealedMediaPath.empty(), "could not seal synthetic media path");
	Require(!sealedThumb.empty(), "could not seal synthetic thumbnail path");

	sqlite3_bind_int(insert, 1, 1);
	sqlite3_bind_int(insert, 2, 42);
	BindText(insert, 3, WrapText(sealedText));
	BindBlob(insert, 4, sealedEntities);
	BindText(insert, 5, WrapText(sealedForwardName));
	BindBlob(insert, 6, sealedReply);
	BindText(insert, 7, WrapText(sealedMediaPath));
	BindText(insert, 8, WrapText(sealedThumb));
	Require(sqlite3_step(insert) == SQLITE_DONE,
			"could not insert encrypted row");
	sqlite3_reset(insert);
	sqlite3_clear_bindings(insert);

	const auto fgv1 = QByteArray::fromHex(kFgv1);
	const auto legacyBlob = Bytes(fgv1.begin(), fgv1.end());
	sqlite3_bind_int(insert, 1, 2);
	sqlite3_bind_int(insert, 2, 43);
	BindText(insert, 3, "legacy plaintext");
	BindBlob(insert, 4, legacyBlob);
	BindText(insert, 5, "");
	BindBlob(insert, 6, Bytes());
	BindText(insert, 7, "");
	BindText(insert, 8, "");
	Require(sqlite3_step(insert) == SQLITE_DONE,
			"could not insert FGV1 fixture");
	sqlite3_reset(insert);
	sqlite3_clear_bindings(insert);
	sqlite3_bind_int(insert, 1, 3);
	sqlite3_bind_int(insert, 2, 44);
	BindText(insert, 3, "ayu1:RkdWMQ");
	BindBlob(insert, 4, Bytes());
	BindText(insert, 5, "");
	BindBlob(insert, 6, Bytes());
	BindText(insert, 7, "");
	BindText(insert, 8, "");
	Require(sqlite3_step(insert) == SQLITE_DONE,
			"could not insert prefix-like text fixture");
	sqlite3_reset(insert);
	sqlite3_clear_bindings(insert);
	sqlite3_bind_int(insert, 1, 4);
	sqlite3_bind_int(insert, 2, 45);
	BindText(insert, 3, WrapText(legacyBlob));
	BindBlob(insert, 4, Bytes());
	BindText(insert, 5, "");
	BindBlob(insert, 6, Bytes());
	BindText(insert, 7, "");
	BindText(insert, 8, "");
	Require(sqlite3_step(insert) == SQLITE_DONE,
			"could not insert FGV1 text fixture");
	sqlite3_finalize(insert);
}

void VerifyDecryptedMessageRows(sqlite3 *db) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
					db,
					"SELECT messageId, text, textEntities, extra, mediaPath "
					"FROM DeletedMessageV2 ORDER BY messageId",
					-1, &statement, nullptr) == SQLITE_OK,
			"could not query migrated compact rows");
	Require(sqlite3_step(statement) == SQLITE_ROW,
			"first migrated row is missing");
	const auto messageId = sqlite3_column_int(statement, 0);
	const auto textData =
			reinterpret_cast<const char *>(sqlite3_column_text(statement, 1));
	const auto textSize = sqlite3_column_bytes(statement, 1);
	const auto expectedText = std::string("decrypted message \0 text", 24);
	const auto textMatches = messageId == 42 && textData &&
							 std::string(textData, textSize) == expectedText;
	const auto entities = ReadBlob(statement, 2);
	const auto extraBytes = ReadBlob(statement, 3);
	const auto mediaPath =
			reinterpret_cast<const char *>(sqlite3_column_text(statement, 4));
	auto extra = FreshMessageRows::Extra();
	const auto extraDecoded = FreshMessageRows::DecodeExtra(
			std::vector<char>(extraBytes.begin(), extraBytes.end()), extra);
	Require(textMatches,
			"FGV2 text was not decrypted with its historical row context");
	Require(entities == Bytes({0, 2, 128, 255}),
			"FGV2 BLOB was not decrypted with its historical row context");
	Require(extraDecoded, "decrypted rare message fields could not be decoded");
	Require(extra.fwdName == "historical channel",
			"FGV2 forward name was not decrypted");
	Require(extra.replySerialized == std::vector<char>({16, 0, 32, char(255)}),
			"FGV2 reply data was not decrypted");
	Require(mediaPath &&
					std::string(mediaPath) == "./tdata/ayu_media/7_-3_42.bin",
			"FGV2 mediaPath was not decrypted");
	Require(
		extra.hqThumbPath == "historical high-resolution thumbnail",
		"FGV2 hqThumbPath was not decrypted");
	Require(sqlite3_step(statement) == SQLITE_ROW,
			"second migrated row is missing");
	const auto fgv1Plain =
			QByteArray::fromHex("6b6e6f776e007661756c74ff7061796c6f6164");
	const auto fgv1Entities = ReadBlob(statement, 2);
	Require(fgv1Entities == Bytes(fgv1Plain.begin(), fgv1Plain.end()),
			"FGV1 BLOB was not migrated using its context-free historical "
			"format");
	Require(sqlite3_step(statement) == SQLITE_ROW,
			"prefix-like text row is missing");
	const auto literalData =
			reinterpret_cast<const char *>(sqlite3_column_text(statement, 1));
	Require(sqlite3_column_int(statement, 0) == 44 && literalData &&
					std::string(literalData) == "ayu1:RkdWMQ",
			"an incomplete FGV-like user string was not preserved as "
			"plaintext");
	Require(sqlite3_step(statement) == SQLITE_ROW, "FGV1 text row is missing");
	const auto fgv1Text =
			reinterpret_cast<const char *>(sqlite3_column_text(statement, 1));
	const auto fgv1TextSize = sqlite3_column_bytes(statement, 1);
	const auto expectedFgv1Text =
			QByteArray::fromHex("6b6e6f776e007661756c74ff7061796c6f6164");
	Require(sqlite3_column_int(statement, 0) == 45 && fgv1Text &&
					std::string(fgv1Text, fgv1TextSize) ==
							std::string(expectedFgv1Text.constData(),
										expectedFgv1Text.size()),
			"FGV1 TEXT wrapper was not migrated with the context-free format");
	Require(sqlite3_step(statement) == SQLITE_DONE,
			"unexpected migrated message row");
	sqlite3_finalize(statement);
}

void InsertEditedFixture(sqlite3 *db, bool mismatchedHqThumbContext = false) {
	Exec(db, "CREATE TABLE EditedMessage ("
			 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			 "messageId INTEGER, "
			 "fwdName TEXT, replySerialized BLOB, hqThumbPath TEXT)");
	const auto fwdName = WrapText(
			Seal("edited channel", "ayu-row-v1:EditedMessage:6:8:100:fwdName"));
	const auto reply =
			Vault::Seal(Bytes{11, 0, 22, 255},
						"ayu-row-v1:EditedMessage:6:8:100:replySerialized");
	const auto thumbContext = mismatchedHqThumbContext
		? "ayu-row-v1:EditedMessage:6:8:101:hqThumbPath"
		: "ayu-row-v1:EditedMessage:6:8:100:hqThumbPath";
	const auto thumb = WrapText(Seal("edited thumbnail", thumbContext));
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
					db,
					"INSERT INTO EditedMessage VALUES (1, 6, 8, 100, ?1, ?2, ?3)",
					-1, &statement, nullptr) == SQLITE_OK,
			"could not prepare the edited-message fixture");
	BindText(statement, 1, fwdName);
	BindBlob(statement, 2, reply);
	BindText(statement, 3, thumb);
	Require(sqlite3_step(statement) == SQLITE_DONE,
			"could not insert edited-message fixture");
	sqlite3_finalize(statement);
}

void VerifyDecryptedEditedRow(sqlite3 *db) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(db,
							   "SELECT extra FROM EditedMessageV2 WHERE userId "
							   "= 6 AND dialogId = 8 "
							   "AND messageId = 100",
							   -1, &statement, nullptr) == SQLITE_OK,
			"could not query migrated edited row");
	Require(sqlite3_step(statement) == SQLITE_ROW,
			"migrated edited row is missing");
	const auto bytes = ReadBlob(statement, 0);
	auto extra = FreshMessageRows::Extra();
	Require(FreshMessageRows::DecodeExtra(
					std::vector<char>(bytes.begin(), bytes.end()), extra),
			"decrypted edited extras could not be decoded");
	Require(extra.fwdName == "edited channel",
			"EditedMessage AAD was not applied");
	Require(extra.replySerialized == std::vector<char>({11, 0, 22, char(255)}),
			"EditedMessage binary field was not decrypted");
	Require(extra.hqThumbPath == "edited thumbnail",
			"EditedMessage hqThumbPath was not decrypted");
	sqlite3_finalize(statement);
}

void TestMessageMigration() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		CreateCompactDeletedTable(db);
		CreateCompactEditedTable(db);
		InsertDeletedFixtures(db);
		InsertEditedFixture(db);
		const auto result = FreshMigrationV4::Run(db, "main", OpenEnvelope);
		Require(result.ok, result.error.c_str());
		Require(result.deleted == 4,
				"migration row count did not match the synthetic source");
		Require(result.edited == 1,
				"edited migration row count did not match the source");
		VerifyDecryptedMessageRows(db);
		VerifyDecryptedEditedRow(db);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS FGV1/FGV2 message row migration\n";
}

void TestWrongMessageContextFailsBeforeCopy() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		CreateCompactDeletedTable(db);
		InsertDeletedFixtures(db, true);
		const auto result = FreshMigrationV4::Run(db, "main", OpenEnvelope);
		Require(!result.ok,
				"FGV2 row accepted an incorrect historical context");
		Require(result.error.find("Cannot authenticate legacy FGV envelope") !=
						std::string::npos,
				"wrong-context migration failed for an unexpected reason");
		auto count = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(db, "SELECT count(*) FROM DeletedMessageV2",
								   -1, &count, nullptr) == SQLITE_OK,
				"could not verify no target rows were copied");
		Require(sqlite3_step(count) == SQLITE_ROW &&
						sqlite3_column_int(count, 0) == 0,
				"migration copied rows before authenticating the complete "
				"source");
		sqlite3_finalize(count);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS FGV2 wrong context rejected before copy\n";
}

void TestWrongHqThumbPathContextFailsBeforeCopy() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		CreateCompactDeletedTable(db);
		InsertDeletedFixtures(db, false, true);
		const auto result = FreshMigrationV4::Run(db, "main", OpenEnvelope);
		Require(!result.ok,
				"DeletedMessage accepted a mismatched hqThumbPath context");
		Require(
			result.error.find("DeletedMessage.hqThumbPath") != std::string::npos,
			"DeletedMessage hqThumbPath failed for an unexpected reason");
		auto count = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			db,
			"SELECT count(*) FROM DeletedMessageV2",
			-1,
			&count,
			nullptr) == SQLITE_OK,
			"could not query the DeletedMessage target");
		Require(
			sqlite3_step(count) == SQLITE_ROW
				&& sqlite3_column_int(count, 0) == 0,
			"DeletedMessage copied rows before authenticating hqThumbPath");
		sqlite3_finalize(count);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS DeletedMessage hqThumbPath preflight context\n";
}

void TestWrongEditedHqThumbPathContextFailsBeforeCopy() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		CreateCompactEditedTable(db);
		InsertEditedFixture(db, true);
		const auto result = FreshMigrationV4::Run(db, "main", OpenEnvelope);
		Require(!result.ok,
				"EditedMessage accepted a mismatched hqThumbPath context");
		Require(
			result.error.find("EditedMessage.hqThumbPath") != std::string::npos,
			"EditedMessage hqThumbPath failed for an unexpected reason");
		auto count = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			db,
			"SELECT count(*) FROM EditedMessageV2",
			-1,
			&count,
			nullptr) == SQLITE_OK,
			"could not query the EditedMessage target");
		Require(
			sqlite3_step(count) == SQLITE_ROW
				&& sqlite3_column_int(count, 0) == 0,
			"EditedMessage copied rows before authenticating hqThumbPath");
		sqlite3_finalize(count);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS EditedMessage hqThumbPath preflight context\n";
}

void TestPreflightFailureLeavesSourceUntouched() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		InsertDeletedFixtures(db, false, true);
		auto before = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			db,
			"SELECT count(*) FROM DeletedMessage",
			-1,
			&before,
			nullptr) == SQLITE_OK,
			"could not count preflight source rows");
		Require(sqlite3_step(before) == SQLITE_ROW,
				"could not read preflight source row count");
		const auto sourceRows = sqlite3_column_int(before, 0);
		sqlite3_finalize(before);

		auto error = std::string();
		Require(
			!FreshMigrationV4::Preflight(db, "main", OpenEnvelope, error),
			"preflight accepted a mismatched hqThumbPath context");
		Require(
			error.find("DeletedMessage.hqThumbPath") != std::string::npos,
			"read-only preflight failed for an unexpected reason");

		auto after = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			db,
			"SELECT count(*) FROM DeletedMessage",
			-1,
			&after,
			nullptr) == SQLITE_OK,
			"could not count source rows after preflight");
		Require(
			sqlite3_step(after) == SQLITE_ROW
				&& sqlite3_column_int(after, 0) == sourceRows,
			"failed preflight modified its source table");
		sqlite3_finalize(after);

		auto targets = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			db,
			"SELECT count(*) FROM sqlite_master "
			"WHERE type='table' AND name='DeletedMessageV2'",
			-1,
			&targets,
			nullptr) == SQLITE_OK,
			"could not inspect target schema after preflight");
		Require(
			sqlite3_step(targets) == SQLITE_ROW
				&& sqlite3_column_int(targets, 0) == 0,
			"failed preflight created a target table");
		sqlite3_finalize(targets);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS migration preflight failure leaves source untouched\n";
}

void TestUnverifiedAyu2PrefixFailsClosed() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		CreateUnverifiedAyu2Fixture(db, 1);
		const auto result = FreshMigrationV4::Run(db, "main", OpenEnvelope);
		Require(!result.ok,
				"unverified ayu2 prefix was treated as a supported format");
		Require(result.error.find("Unsupported legacy FGV text prefix")
					!= std::string::npos,
				"unverified ayu2 prefix failed for an unexpected reason");
		Require(ScalarInt(db, "SELECT count(*) FROM DeletedMessage") == 1,
				"failed ayu2 preflight modified its source row");
		Require(ScalarInt(db, "SELECT count(*) FROM DeletedMessageV2") == 0,
				"unverified ayu2 data was copied before rejection");
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS unverified ayu2 prefix fails closed\n";
}

void TestMalformedHistoricalAyu1FailsClosed() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		CreateCompactDeletedTable(db);
		Exec(db, "CREATE TABLE DeletedMessage ("
				 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
				 "messageId INTEGER, text TEXT)");
		auto insert = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			db,
			"INSERT INTO DeletedMessage VALUES (1, 1, 2, 3, ?1)",
			-1,
			&insert,
			nullptr) == SQLITE_OK,
			"could not prepare malformed ayu1 fixture");
		const auto malformed = std::string("ayu1:") + std::string(48, '!');
		BindText(insert, 1, malformed);
		Require(sqlite3_step(insert) == SQLITE_DONE,
			"could not insert malformed ayu1 fixture");
		sqlite3_finalize(insert);
		const auto result = FreshMigrationV4::Run(db, "main", OpenEnvelope);
		Require(!result.ok,
				"malformed historical ayu1 envelope fell back to plaintext");
		Require(result.error.find("Cannot authenticate legacy FGV envelope")
					!= std::string::npos,
				"malformed ayu1 failed for an unexpected reason");
		Require(ScalarInt(db, "SELECT count(*) FROM DeletedMessage") == 1,
				"failed ayu1 preflight modified its source row");
		Require(ScalarInt(db, "SELECT count(*) FROM DeletedMessageV2") == 0,
				"malformed ayu1 data was copied before rejection");
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS malformed ayu1 marker fails closed\n";
}

void CreateSecretTables(sqlite3 *db, const char *schema) {
	const auto sql =
			std::string("CREATE TABLE ") + schema +
			".SecretChat (fakeId INTEGER, userId INTEGER, chatId INTEGER, "
			"keyData BLOB);" +
			"CREATE TABLE " + schema +
			".SecretMessage (fakeId INTEGER, userId INTEGER, chatId INTEGER, "
			"randomId INTEGER, payload BLOB)";
	Exec(db, sql.c_str());
}

[[nodiscard]] std::string InsertAttachedDeletedFixture(sqlite3 *db) {
	Exec(db, "CREATE TABLE legacy.DeletedMessage ("
			 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			 "messageId INTEGER, text TEXT)");
	const auto stored = WrapText(Seal(
			"attached legacy text", "ayu-row-v1:DeletedMessage:7:-3:42:text"));
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(db,
							   "INSERT INTO legacy.DeletedMessage VALUES (1, "
							   "7, -3, 42, ?1)",
							   -1, &statement, nullptr) == SQLITE_OK,
			"could not prepare attached message fixture");
	BindText(statement, 1, stored);
	Require(sqlite3_step(statement) == SQLITE_DONE,
			"could not insert attached message fixture");
	sqlite3_finalize(statement);
	return stored;
}

void TestLegacyCopyKeepsAuthenticatedSecretRows() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		Exec(
			db,
			"ATTACH DATABASE ':memory:' AS legacy;"
			"CREATE TABLE legacy.SchemaVersion ("
			"id INTEGER PRIMARY KEY, version INTEGER);"
			"INSERT INTO legacy.SchemaVersion VALUES (1, 2)");
		CreateCompactDeletedTable(db);
		CreateSecretTables(db, "main");
		CreateSecretTables(db, "legacy");
		const auto storedMessage = InsertAttachedDeletedFixture(db);
		const auto chatBlob = Vault::Seal(Bytes{1, 3, 5, 7}, "chat:5:11");
		const auto messageBlob = Vault::Seal(Bytes{2, 4, 6, 8}, "msg:5:11:777");
		Require(!chatBlob.empty(), "could not seal synthetic secret chat");
		Require(!messageBlob.empty(),
				"could not seal synthetic secret message");
		auto chat = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
						db,
						"INSERT INTO legacy.SecretChat VALUES (1, 5, 11, ?1)",
						-1, &chat, nullptr) == SQLITE_OK,
				"could not prepare secret chat fixture");
		BindBlob(chat, 1, chatBlob);
		Require(sqlite3_step(chat) == SQLITE_DONE,
				"could not insert secret chat fixture");
		sqlite3_finalize(chat);
		auto message = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(db,
								   "INSERT INTO legacy.SecretMessage VALUES "
								   "(1, 5, 11, 777, ?1)",
								   -1, &message, nullptr) == SQLITE_OK,
				"could not prepare secret message fixture");
		BindBlob(message, 1, messageBlob);
		Require(sqlite3_step(message) == SQLITE_DONE,
				"could not insert secret message fixture");
		sqlite3_finalize(message);

		const auto result = FreshLegacyCopy::Run(db, "legacy", OpenEnvelope);
		Require(result.ok, result.error.c_str());
		Require(result.deleted == 1, "legacy-copy message count was incorrect");
		auto verify = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(db,
								   "SELECT text FROM DeletedMessageV2 WHERE "
								   "userId = 7 AND dialogId = -3 "
								   "AND messageId = 42",
								   -1, &verify, nullptr) == SQLITE_OK,
				"could not query imported deleted message");
		const auto text = sqlite3_step(verify) == SQLITE_ROW
								  ? reinterpret_cast<const char *>(
											sqlite3_column_text(verify, 0))
								  : nullptr;
		Require(text && std::string(text) == "attached legacy text",
				"attached legacy FGV2 text was not decrypted");
		sqlite3_finalize(verify);
		Require(sqlite3_prepare_v2(db, "SELECT text FROM legacy.DeletedMessage",
								   -1, &verify, nullptr) == SQLITE_OK,
				"could not verify attached source preservation");
		const auto sourceText =
				sqlite3_step(verify) == SQLITE_ROW
						? reinterpret_cast<const char *>(
								  sqlite3_column_text(verify, 0))
						: nullptr;
		Require(sourceText && std::string(sourceText) == storedMessage,
				"legacy import modified the source FGV envelope");
		sqlite3_finalize(verify);
		Require(sqlite3_prepare_v2(db, "SELECT keyData FROM SecretChat", -1,
								   &verify, nullptr) == SQLITE_OK,
				"could not query copied secret chat");
		Require(sqlite3_step(verify) == SQLITE_ROW &&
						ReadBlob(verify, 0) == chatBlob,
				"authenticated SecretChat FGV2 bytes were not preserved");
		sqlite3_finalize(verify);
		Require(sqlite3_prepare_v2(db, "SELECT payload FROM SecretMessage", -1,
								   &verify, nullptr) == SQLITE_OK,
				"could not query copied secret message");
		Require(sqlite3_step(verify) == SQLITE_ROW &&
						ReadBlob(verify, 0) == messageBlob,
				"authenticated SecretMessage FGV2 bytes were not preserved");
		sqlite3_finalize(verify);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS secret-chat FGV2 context validation and copy\n";
}

void TestWrongSecretContextFailsBeforeCopy() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		Exec(
			db,
			"ATTACH DATABASE ':memory:' AS legacy;"
			"CREATE TABLE legacy.SchemaVersion ("
			"id INTEGER PRIMARY KEY, version INTEGER);"
			"INSERT INTO legacy.SchemaVersion VALUES (1, 2)");
		CreateSecretTables(db, "main");
		CreateSecretTables(db, "legacy");
		const auto wrongChatBlob = Vault::Seal(Bytes{1, 2, 3}, "chat:5:99");
		auto insert = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
						db,
						"INSERT INTO legacy.SecretChat VALUES (1, 5, 11, ?1)",
						-1, &insert, nullptr) == SQLITE_OK,
				"could not prepare wrong-context secret chat fixture");
		BindBlob(insert, 1, wrongChatBlob);
		Require(sqlite3_step(insert) == SQLITE_DONE,
				"could not insert secret chat fixture");
		sqlite3_finalize(insert);
		const auto result = FreshLegacyCopy::Run(db, "legacy", OpenEnvelope);
		Require(!result.ok, "SecretChat accepted a mismatched FGV2 context");
		Require(result.error.find("Cannot authenticate legacy FGV envelope") !=
						std::string::npos,
				"wrong-context secret migration failed for an unexpected "
				"reason");
		auto count = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(db, "SELECT count(*) FROM SecretChat", -1,
								   &count, nullptr) == SQLITE_OK,
				"could not query the secret-chat target");
		Require(sqlite3_step(count) == SQLITE_ROW &&
						sqlite3_column_int(count, 0) == 0,
				"wrong-context secret data was copied before validation");
		sqlite3_finalize(count);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS wrong SecretChat context rejected before copy\n";
}

void TestMigrationSequenceRollbackPreservesDatabase() {
	enum class Fault {
		None,
		AfterInitialSchemaSync,
		AfterV3,
		AfterV4,
		AfterFinalSchemaSync,
		AtCommit,
	};
	const auto cases = std::vector<Fault>{
		Fault::None,
		Fault::AfterInitialSchemaSync,
		Fault::AfterV3,
		Fault::AfterV4,
		Fault::AfterFinalSchemaSync,
		Fault::AtCommit,
	};
	for (const auto fault : cases) {
		auto temporary = QTemporaryDir();
		Require(temporary.isValid(),
				"could not create a migration-state fixture directory");
		const auto path = temporary.path() + "/migration.sqlite";
		auto db = static_cast<sqlite3 *>(nullptr);
		Require(sqlite3_open(path.toUtf8().constData(), &db) == SQLITE_OK,
				"could not create a migration-state database");
		try {
			Exec(db,
				"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
				"INSERT INTO SchemaVersion VALUES (1, 2);"
				"CREATE TABLE Data (id INTEGER PRIMARY KEY, value TEXT);"
				"INSERT INTO Data VALUES (1, 'original');");
			auto preservationCalls = 0;
			auto failed = false;
			try {
				FreshMigrationStep::RunTransaction(
					[&] { Exec(db, "BEGIN"); },
					[&] {
						Exec(db,
							"CREATE TABLE SchemaSyncBefore (value TEXT);"
							"INSERT INTO SchemaSyncBefore VALUES ('pending');");
						if (fault == Fault::AfterInitialSchemaSync) {
							throw std::runtime_error("injected initial sync fault");
						}
						for (auto version = 3; version <= 4; ++version) {
							Exec(db, "UPDATE Data SET value = 'versioned'");
							const auto sql = "CREATE TABLE Migration"
								+ std::to_string(version) + " (value TEXT)";
							Exec(db, sql.c_str());
							const auto update = "UPDATE SchemaVersion SET version = "
								+ std::to_string(version) + " WHERE id = 1";
							Exec(db, update.c_str());
							if ((version == 3 && fault == Fault::AfterV3)
								|| (version == 4 && fault == Fault::AfterV4)) {
								throw std::runtime_error("injected migration fault");
							}
						}
						Exec(db,
							"CREATE TABLE SchemaSyncAfter (value TEXT);"
							"INSERT INTO SchemaSyncAfter VALUES ('pending');");
						if (fault == Fault::AfterFinalSchemaSync) {
							throw std::runtime_error("injected final sync fault");
						}
					},
					[&] {
						if (fault == Fault::AtCommit) {
							throw std::runtime_error("injected commit fault");
						}
						Exec(db, "COMMIT");
					},
					[&] { Exec(db, "ROLLBACK"); },
					[&] { ++preservationCalls; });
			} catch (const std::runtime_error &) {
				failed = true;
			}
			const auto shouldFail = (fault != Fault::None);
			Require(failed == shouldFail,
					"state-machine fault injection returned an unexpected result");
			Require(preservationCalls == (shouldFail ? 1 : 0),
					"rollback did not invoke preservation exactly once");
			sqlite3_close(db);
			db = nullptr;
			Require(sqlite3_open(path.toUtf8().constData(), &db) == SQLITE_OK,
					"could not reopen migration database after restart");
			const auto inspected = FreshDatabaseSchema::Inspect(db, 4);
			Require(
				inspected.kind == FreshDatabaseSchema::Kind::Versioned,
				"reopened database did not retain a valid schema state");
			const auto expectedVersion = shouldFail ? 2 : 4;
			Require(inspected.version == expectedVersion,
					"reopened database has an unexpected schema version");
			const auto expectedValue = shouldFail ? "original" : "versioned";
			const auto valueQuery = "SELECT count(*) FROM Data WHERE value = '"
				+ std::string(expectedValue) + "'";
			Require(
				ScalarInt(db, valueQuery.c_str()) == 1,
				"restart observed a partially committed data migration");
			Require(
				ScalarInt(
					db,
					"SELECT count(*) FROM sqlite_master WHERE type = 'table' "
					"AND name IN ('SchemaSyncBefore', 'Migration3', 'Migration4', "
					"'SchemaSyncAfter')") == (shouldFail ? 0 : 4),
				"restart observed partially committed schema synchronization");
		} catch (...) {
			sqlite3_close(db);
			throw;
		}
		sqlite3_close(db);
	}
	std::cout
		<< "PASS stateful migration restart and rollback at sync/V3/V4/commit boundaries\n";
}

void TestLegacyFileFailureRollsBackAndPreservesSource() {
	auto temporary = QTemporaryDir();
	Require(temporary.isValid(),
			"could not create a legacy-file fixture directory");
	const auto path = temporary.path() + "/legacy.db";
	auto source = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(path.toUtf8().constData(), &source) == SQLITE_OK,
			"could not create a legacy-file source database");
	try {
		Exec(
			source,
			"PRAGMA journal_mode = WAL;"
			"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
			"INSERT INTO SchemaVersion VALUES (1, 2);"
			"CREATE TABLE DeletedMessage ("
			"fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			"messageId INTEGER, text TEXT);"
			"CREATE TABLE Other (value TEXT);");
		const auto sealed = WrapText(Seal(
			"source message",
			"ayu-row-v1:DeletedMessage:7:-3:42:text"));
		auto insert = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			source,
			"INSERT INTO DeletedMessage VALUES (1, 7, -3, 42, ?1)",
			-1,
			&insert,
			nullptr) == SQLITE_OK,
			"could not prepare the legacy message row");
		BindText(insert, 1, sealed);
		Require(sqlite3_step(insert) == SQLITE_DONE,
				"could not insert the legacy message row");
		sqlite3_finalize(insert);
		Exec(source, "INSERT INTO Other VALUES ('duplicate'), ('duplicate')");
	} catch (...) {
		sqlite3_close(source);
		throw;
	}
	const auto sourceBytes = ReadFile(path);
	const auto walPath = path + "-wal";
	const auto sourceWalBytes = ReadFile(walPath);
	Require(!sourceWalBytes.isEmpty(),
			"legacy-file fixture did not retain committed WAL contents");

	auto target = static_cast<sqlite3 *>(nullptr);
	if (sqlite3_open(":memory:", &target) != SQLITE_OK) {
		sqlite3_close(source);
		Require(false, "could not create a legacy-import target");
	}
	try {
		Exec(
			target,
			"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
			"INSERT INTO SchemaVersion VALUES (1, 2);"
			"CREATE TABLE Other (value TEXT UNIQUE);");
		CreateCompactDeletedTable(target);
		const auto sourcePath = path.toUtf8();
		const auto staged = FreshLegacyCopy::StageFromFile(
			target,
			sourcePath.constData());
		Require(staged.ok, "legacy source could not be staged before the transaction");
		// Production wraps schema sync, import and V1-V4 in one outer
		// transaction; the staging attachment remains until that owner finishes.
		Exec(target, "BEGIN");
		const auto result = FreshLegacyCopy::RunAndCommit(
			target,
			"legacy",
			4,
			OpenEnvelope);
		Require(!result.ok,
				"legacy import unexpectedly accepted a uniqueness failure");
		Require(
			result.deleted == 1,
			"read-only import did not include the committed message row in its WAL");
		Require(
			result.error.find("Failed to copy Other") != std::string::npos,
			"legacy import failed before the injected transactional copy error");
		Require(
			sqlite3_get_autocommit(target) == 0,
			"legacy import unexpectedly ended the caller-owned transaction");
		Require(
			ScalarInt(
				target,
				"SELECT count(*) FROM pragma_database_list WHERE name = 'legacy'") == 1,
			"legacy source was detached before the caller finished its transaction");
		Require(
			ReadFile(path) == sourceBytes,
			"failed legacy import modified the source database file");
		Require(
			ReadFile(walPath) == sourceWalBytes,
			"failed legacy import modified the source WAL file");
		Exec(target, "ROLLBACK");
		auto detachError = std::string();
		Require(
			FreshLegacyCopy::DetachStaged(target, detachError),
			"could not detach legacy source after caller rollback");
		Require(
			ScalarInt(target, "SELECT version FROM SchemaVersion WHERE id = 1") == 2,
			"failed legacy import advanced the target schema version");
		Require(
			ScalarInt(target, "SELECT count(*) FROM DeletedMessageV2") == 0,
			"failed legacy import left migrated message rows in the target");
		Require(
			ScalarInt(target, "SELECT count(*) FROM Other") == 0,
			"failed legacy import left partially copied rows in the target");
	} catch (...) {
		sqlite3_close(target);
		sqlite3_close(source);
		throw;
	}
	sqlite3_close(target);
	sqlite3_close(source);
	std::cout << "PASS failed legacy import rolls back target and preserves source\n";
}

void TestLegacyFileCopyUsesSchemaDefaults() {
	auto temporary = QTemporaryDir();
	Require(temporary.isValid(),
			"could not create a legacy-default fixture directory");
	const auto path = temporary.path() + "/legacy-defaults.db";
	const auto sourcePath = path.toUtf8();
	auto source = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(path.toUtf8().constData(), &source) == SQLITE_OK,
			"could not create a legacy-default source");
	try {
		Exec(
			source,
			"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
			"INSERT INTO SchemaVersion VALUES (1, 2);"
			"CREATE TABLE Other (id INTEGER PRIMARY KEY, from_source TEXT);"
			"INSERT INTO Other VALUES (7, NULL);");
	} catch (...) {
		sqlite3_close(source);
		throw;
	}
	sqlite3_close(source);

	auto target = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &target) == SQLITE_OK,
			"could not create a legacy-default target");
	try {
		Exec(
			target,
			"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
			"INSERT INTO SchemaVersion VALUES (1, 2);"
			"CREATE TABLE Other ("
			"id INTEGER PRIMARY KEY,"
			"from_source TEXT NOT NULL,"
			"body TEXT NOT NULL,"
			"label VARCHAR(16) NOT NULL,"
			"note CLOB NOT NULL,"
			"payload BLOB NOT NULL,"
			"item_count INTEGER NOT NULL,"
			"optional TEXT);");

		auto error = std::string();
		Require(!FreshLegacyCopy::DetachStaged(nullptr, error),
				"detaching a null database handle unexpectedly succeeded");
		Require(
			!FreshLegacyCopy::StageFromFile(nullptr, sourcePath.constData()).ok,
			"staging accepted a null database handle");
		Require(
			!FreshLegacyCopy::StageFromFile(target, nullptr).ok,
			"staging accepted a null source path");
		Require(
			!FreshLegacyCopy::StageFromFile(target, "").ok,
			"staging accepted an empty source path");
		const auto missing = temporary.path() + "/missing.db";
		Require(
			!FreshLegacyCopy::StageFromFile(
				target,
				missing.toUtf8().constData()).ok,
			"staging accepted a missing source database");
		const auto corrupt = temporary.path() + "/corrupt.db";
		WriteFile(corrupt, QByteArray("synthetic invalid SQLite file"));
		const auto corruptStage = FreshLegacyCopy::StageFromFile(
			target,
			corrupt.toUtf8().constData());
		Require(!corruptStage.ok,
				"staging accepted a non-SQLite database image");
		Require(
			ScalarInt(
				target,
				"SELECT count(*) FROM pragma_database_list "
				"WHERE name = 'legacy'") == 0,
			"failed source staging leaked its temporary attachment");

		Exec(target, "ATTACH DATABASE ':memory:' AS legacy");
		const auto alreadyAttached = FreshLegacyCopy::StageFromFile(
			target,
			sourcePath.constData());
		Require(!alreadyAttached.ok && !alreadyAttached.error.empty(),
				"staging silently replaced an existing legacy attachment");
		Exec(target, "DETACH DATABASE legacy");

		const auto result = FreshLegacyCopy::RunFromFile(
			target,
			sourcePath.constData(),
			4,
			OpenEnvelope);
		Require(result.ok,
				"legacy copy with schema-compatible defaults failed");
		Require(result.others == 1,
				"legacy copy did not report the imported row");
		Require(
			ScalarInt(
				target,
				"SELECT count(*) FROM Other WHERE id = 7 "
				"AND from_source = '' AND body = '' AND label = '' "
				"AND note = '' AND payload = X'' AND item_count = 0 "
				"AND optional IS NULL") == 1,
			"legacy copy did not apply typed defaults to missing or NULL fields");
		Require(
			ScalarInt(
				target,
				"SELECT version FROM SchemaVersion WHERE id = 1") == 4,
			"successful legacy copy did not publish its schema version");
		Require(
			ScalarInt(
				target,
				"SELECT count(*) FROM pragma_database_list "
				"WHERE name = 'legacy'") == 0,
			"successful file import left its staging attachment open");

		Exec(target, "BEGIN");
		const auto nested = FreshLegacyCopy::RunFromFile(
			target,
			sourcePath.constData(),
			4,
			OpenEnvelope);
		Require(!nested.ok
				&& nested.error.find("requires autocommit") != std::string::npos,
				"file import accepted a caller-owned transaction");
		Exec(target, "ROLLBACK");
	} catch (...) {
		sqlite3_close(target);
		throw;
	}
	sqlite3_close(target);
	std::cout << "PASS legacy file copy applies typed defaults and owns its transaction\n";
}

int DenyDetach(
		void *,
		int action,
		const char *,
		const char *,
		const char *,
		const char *) {
	return action == SQLITE_DETACH ? SQLITE_DENY : SQLITE_OK;
}

void TestSnapshotStageOwnsMemoryAcrossDetachFailure() {
	auto source = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &source) == SQLITE_OK,
			"could not create a snapshot image source");
	Exec(source,
		"CREATE TABLE Payload (id INTEGER PRIMARY KEY, value BLOB);"
		"INSERT INTO Payload VALUES (7, X'000102ff');");
	auto size = sqlite3_int64();
	auto serialized = sqlite3_serialize(source, "main", &size, 0);
	Require(serialized && size > 0,
			"could not serialize the synthetic snapshot image");
	auto image = QByteArray(
		reinterpret_cast<const char*>(serialized),
		qsizetype(size));
	sqlite3_free(serialized);
	sqlite3_close(source);

	auto target = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &target) == SQLITE_OK,
			"could not create a snapshot staging target");
	try {
		const auto staged = FreshLegacyCopy::StageFromImage(
			target,
			reinterpret_cast<const unsigned char*>(image.constData()),
			std::size_t(image.size()));
		Require(staged.ok && staged.attached,
				"valid immutable snapshot image was not staged");
		image.fill(char(0xA5));
		Require(
			ScalarInt(
				target,
				"SELECT count(*) FROM legacy.Payload "
				"WHERE id = 7 AND value = X'000102ff'") == 1,
			"staged snapshot still referenced caller-owned memory");

		Require(
			sqlite3_set_authorizer(target, DenyDetach, nullptr) == SQLITE_OK,
			"could not install the synthetic detach failure");
		auto error = std::string();
		Require(
			!FreshLegacyCopy::DetachStaged(target, error)
				&& !error.empty(),
			"the injected DETACH failure was not observed");
		Require(
			ScalarInt(
				target,
				"SELECT count(*) FROM legacy.Payload "
				"WHERE id = 7 AND value = X'000102ff'") == 1,
			"SQLite lost its owned snapshot after DETACH failed");
		Require(
			sqlite3_set_authorizer(target, nullptr, nullptr) == SQLITE_OK,
			"could not remove the synthetic detach failure");
		Require(
			FreshLegacyCopy::DetachStaged(target, error),
			"could not detach the snapshot after removing the fault");
	} catch (...) {
		sqlite3_close(target);
		throw;
	}
	sqlite3_close(target);
	std::cout << "PASS snapshot image is SQLite-owned across failed DETACH\n";
}

void TestSqliteBackupSnapshotIncludesWalWithoutMutatingSource() {
	auto temporary = QTemporaryDir();
	Require(temporary.isValid(),
			"could not create a WAL snapshot fixture directory");
	const auto path = temporary.path() + "/wal-source.db";
	auto source = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(path.toUtf8().constData(), &source) == SQLITE_OK,
			"could not create the WAL snapshot source");
	try {
		Exec(
			source,
			"PRAGMA journal_mode = WAL;"
			"PRAGMA wal_autocheckpoint = 0;"
			"CREATE TABLE Payload (id INTEGER PRIMARY KEY, value TEXT);"
			"INSERT INTO Payload VALUES (41, 'committed-in-wal');");
	} catch (...) {
		sqlite3_close(source);
		throw;
	}
	const auto walPath = path + "-wal";
	const auto mainBefore = ReadFile(path);
	const auto walBefore = ReadFile(walPath);
	Require(!walBefore.isEmpty(),
			"committed WAL fixture unexpectedly has no WAL frames");
	const auto utf8 = path.toUtf8();
	const auto snapshot = FreshLegacyCopy::SnapshotFile(utf8.constData());
	if (!snapshot.ok || snapshot.bytes.empty()) {
		throw std::runtime_error(
			"SQLite Backup API could not snapshot the WAL-backed source: "
			+ snapshot.error);
	}
	Require(
		ReadFile(path) == mainBefore && ReadFile(walPath) == walBefore,
		"read-only backup snapshot modified the source database or WAL");
	auto error = std::string();
	Require(
		FreshLegacyCopy::VerifyImage(
			snapshot.bytes.data(),
			snapshot.bytes.size(),
			error),
		"SQLite Backup API returned an unverifiable image");

	auto staged = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &staged) == SQLITE_OK,
			"could not open the WAL snapshot verification target");
	try {
		const auto result = FreshLegacyCopy::StageFromImage(
			staged,
			snapshot.bytes.data(),
			snapshot.bytes.size());
		Require(result.ok, "could not stage the verified SQLite backup image");
		Require(
			ScalarInt(
				staged,
				"SELECT count(*) FROM legacy.Payload "
				"WHERE id = 41 AND value = 'committed-in-wal'") == 1,
			"SQLite backup snapshot omitted committed WAL data");
		Require(
			ReadFile(path) == mainBefore && ReadFile(walPath) == walBefore,
			"staging the logical image altered the original database or WAL");
		auto detachError = std::string();
		Require(
			FreshLegacyCopy::DetachStaged(staged, detachError),
			"could not detach the verified SQLite backup image");
	} catch (...) {
		sqlite3_close(staged);
		sqlite3_close(source);
		throw;
	}
	sqlite3_close(staged);
	sqlite3_close(source);
	std::cout << "PASS SQLite backup snapshot includes WAL without changing source\n";
}

void TestUnknownLegacySchemaIsRejectedBeforeCopy() {
	enum class Shape {
		FutureVersion,
		MissingVersion,
		ExtraColumn,
		UnknownPopulatedTable,
		MultipleVersionRows,
	};
	for (const auto shape : {
			Shape::FutureVersion,
			Shape::MissingVersion,
			Shape::ExtraColumn,
			Shape::UnknownPopulatedTable,
			Shape::MultipleVersionRows,
		}) {
		auto db = static_cast<sqlite3 *>(nullptr);
		Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
				"could not create legacy-schema validation fixture");
		try {
			Exec(
				db,
				"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
				"INSERT INTO SchemaVersion VALUES (1, 2);"
				"CREATE TABLE Other (id INTEGER PRIMARY KEY, value TEXT);"
				"ATTACH DATABASE ':memory:' AS legacy;");
			switch (shape) {
			case Shape::FutureVersion:
				Exec(
					db,
					"CREATE TABLE legacy.SchemaVersion (id INTEGER, version INTEGER);"
					"INSERT INTO legacy.SchemaVersion VALUES (1, 5);"
					"CREATE TABLE legacy.Other (id INTEGER PRIMARY KEY, value TEXT);"
					"INSERT INTO legacy.Other VALUES (9, 'must-not-copy');");
				break;
			case Shape::MissingVersion:
				Exec(
					db,
					"CREATE TABLE legacy.Other (id INTEGER PRIMARY KEY, value TEXT);"
					"INSERT INTO legacy.Other VALUES (9, 'must-not-copy');");
				break;
			case Shape::ExtraColumn:
				Exec(
					db,
					"CREATE TABLE legacy.SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
					"INSERT INTO legacy.SchemaVersion VALUES (1, 2);"
					"CREATE TABLE legacy.Other ("
					"id INTEGER PRIMARY KEY, value TEXT, future_data BLOB);"
					"INSERT INTO legacy.Other VALUES (9, 'must-not-copy', X'ff');");
				break;
			case Shape::UnknownPopulatedTable:
				Exec(
					db,
					"CREATE TABLE legacy.SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
					"INSERT INTO legacy.SchemaVersion VALUES (1, 2);"
					"CREATE TABLE legacy.Other (id INTEGER PRIMARY KEY, value TEXT);"
					"INSERT INTO legacy.Other VALUES (9, 'must-not-copy');"
					"CREATE TABLE legacy.FutureTable (payload BLOB);"
					"INSERT INTO legacy.FutureTable VALUES (X'0001');");
				break;
			case Shape::MultipleVersionRows:
				Exec(
					db,
					"CREATE TABLE legacy.SchemaVersion (id INTEGER, version INTEGER);"
					"INSERT INTO legacy.SchemaVersion VALUES (1, 2), (2, 2);"
					"CREATE TABLE legacy.Other (id INTEGER PRIMARY KEY, value TEXT);"
					"INSERT INTO legacy.Other VALUES (9, 'must-not-copy');");
				break;
			}
			const auto result = FreshLegacyCopy::RunAndCommit(
				db,
				"legacy",
				4,
				OpenEnvelope);
			Require(!result.ok && !result.error.empty(),
					"unsupported legacy schema was accepted");
			Require(
				ScalarInt(db, "SELECT version FROM SchemaVersion WHERE id = 1") == 2,
				"schema validation changed the target version");
			Require(
				ScalarInt(db, "SELECT count(*) FROM Other") == 0,
				"schema validation copied rows before refusing the source");
			if (shape == Shape::ExtraColumn
				|| shape == Shape::UnknownPopulatedTable) {
				Require(
					result.error.find(shape == Shape::ExtraColumn
							? "Unsupported source column"
							: "Source-only table")
						!= std::string::npos,
					"unknown source data failed for an unexpected reason");
			}
		} catch (...) {
			sqlite3_close(db);
			throw;
		}
		sqlite3_close(db);
	}
	std::cout << "PASS unsupported legacy versions, tables and columns fail closed\n";
}

void TestRecoveryAttemptIndexSurvivesRestart() {
	auto temporary = QTemporaryDir();
	Require(temporary.isValid(),
			"could not create a recovery-state fixture directory");
	const auto path = temporary.path() + "/recovery_required";
	const auto persist = [&](int index) {
		const auto contents = QByteArray::fromStdString(
			FreshDatabaseState::FormatRecoveryIndex(index));
		auto file = QSaveFile(path);
		return !contents.isEmpty()
			&& file.open(QIODevice::WriteOnly)
			&& file.write(contents) == contents.size()
			&& file.commit();
	};
	const auto read = [&] {
		auto file = QFile(path);
		Require(file.open(QIODevice::ReadOnly),
				"could not reopen persisted recovery state");
		const auto contents = file.readAll();
		return FreshDatabaseState::ParseRecoveryIndex(
			std::string_view(
				contents.constData(),
				std::size_t(contents.size())));
	};
	Require(persist(0), "could not persist initial recovery attempt state");
	Require(read() == 0,
			"recovery attempt state did not survive a fresh file handle");
	Require(persist(2), "could not persist progress past rejected backups");
	Require(read() == 2,
			"restart would retry a previously rejected recovery backup");
	Require(
		FreshDatabaseState::ParseRecoveryIndex("recovery required\n") == 0,
		"legacy recovery marker did not default to the newest backup");
	Require(
		!FreshDatabaseState::ParseRecoveryIndex(
			"recovery required\nnext_backup_index=-1\n"),
		"negative recovery attempt index was accepted");
	Require(
		!FreshDatabaseState::ParseRecoveryIndex(
			"recovery required\nnext_backup_index=999999999999999999999\n"),
		"overflowing recovery attempt index was accepted");
	Require(
		FreshDatabaseState::FormatRecoveryIndex(-1).empty(),
		"negative recovery index produced a persistent marker");
	std::cout << "PASS recovery candidate progress survives restart\n";
}

int DenyMetadataPragma(
		void *,
		int action,
		const char *,
		const char *,
		const char *,
		const char *) {
	return (action == SQLITE_PRAGMA) ? SQLITE_DENY : SQLITE_OK;
}

int DenyTableListRead(
		void *,
		int action,
		const char *table,
		const char *column,
		const char *,
		const char *) {
	return (action == SQLITE_READ
		&& table
		&& column
		&& std::string(table) == "sqlite_master"
		&& std::string(column) == "name")
		? SQLITE_DENY
		: SQLITE_OK;
}

int DenySchemaVersionRead(
		void *,
		int action,
		const char *table,
		const char *column,
		const char *,
		const char *) {
	return (action == SQLITE_READ
		&& table
		&& column
		&& std::string(table) == "SchemaVersion"
		&& std::string(column) == "version")
		? SQLITE_DENY
		: SQLITE_OK;
}

int DenyCountFunction(
		void *,
		int action,
		const char *,
		const char *function,
		const char *,
		const char *) {
	return (action == SQLITE_FUNCTION
		&& function
		&& std::string(function) == "count")
		? SQLITE_DENY
		: SQLITE_OK;
}

struct CountFunctionInterrupt {
	bool seen = false;
};

int MarkCountFunction(
		void *context,
		int action,
		const char *,
		const char *function,
		const char *,
		const char *) {
	if (action == SQLITE_FUNCTION
		&& function
		&& std::string(function) == "count") {
		static_cast<CountFunctionInterrupt *>(context)->seen = true;
	}
	return SQLITE_OK;
}

int InterruptAfterCountFunction(void *context) {
	return static_cast<CountFunctionInterrupt *>(context)->seen ? 1 : 0;
}

int InterruptSqlite(void *) {
	return 1;
}

void TestSqliteMetadataErrorsAreNotAbsence() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite metadata fixture");
	try {
		Exec(db, "CREATE TABLE MetadataFixture (id INTEGER, value TEXT)");
		const auto tables = FreshSqliteMetadata::TablesOf(db, "main");
		Require(tables.ok(), "table metadata query failed unexpectedly");
		Require(tables.value == std::vector<std::string>{"MetadataFixture"},
				"table metadata query returned an unexpected table list");

		const auto columns = FreshSqliteMetadata::ColumnsOf(
			db,
			"main",
			"MetadataFixture");
		Require(columns.ok() && columns.value,
				"existing table metadata was not reported");
		Require(columns.value->size() == 2,
				"existing table returned incomplete column metadata");
		const auto absent = FreshSqliteMetadata::ColumnsOf(
			db,
			"main",
			"MissingFixture");
		Require(absent.ok() && !absent.value,
				"an absent table was not distinguished from a query error");
		Exec(db, "CREATE TABLE DeletedMessage ("
			"fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			"messageId INTEGER, text TEXT)");

		Require(
			sqlite3_set_authorizer(db, DenyMetadataPragma, nullptr) == SQLITE_OK,
			"could not install metadata failure injection");
		const auto denied = FreshSqliteMetadata::ColumnsOf(
			db,
			"main",
			"MetadataFixture");
		Require(!denied.ok() && !denied.error.empty(),
				"PRAGMA failure was mistaken for an absent table");
		auto migrationError = std::string();
		Require(
			!FreshMigrationV4::Preflight(
				db,
				"main",
				OpenEnvelope,
				migrationError),
			"migration preflight accepted unreadable column metadata");
		Require(!migrationError.empty(),
				"migration preflight did not preserve the metadata error");
		sqlite3_set_authorizer(db, nullptr, nullptr);

		Require(
			sqlite3_set_authorizer(db, DenyTableListRead, nullptr) == SQLITE_OK,
			"could not install table-list failure injection");
		const auto deniedTables = FreshSqliteMetadata::TablesOf(db, "main");
		Require(!deniedTables.ok() && !deniedTables.error.empty(),
				"table-list read failure was mistaken for an empty schema");
		sqlite3_set_authorizer(db, nullptr, nullptr);

		sqlite3_progress_handler(db, 1, InterruptSqlite, nullptr);
		const auto interrupted = FreshSqliteMetadata::TablesOf(db, "main");
		sqlite3_progress_handler(db, 0, nullptr, nullptr);
		Require(!interrupted.ok() && !interrupted.error.empty(),
				"sqlite3_step failure was mistaken for end-of-results");

		CreateCompactDeletedTable(db);
		Require(
			sqlite3_set_authorizer(db, DenyMetadataPragma, nullptr) == SQLITE_OK,
			"could not reinstall metadata failure injection");
		const auto copy = FreshLegacyCopy::Run(db, "main", OpenEnvelope);
		Require(!copy.ok && !copy.error.empty(),
				"legacy import reported success after metadata failure");
		sqlite3_set_authorizer(db, nullptr, nullptr);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS SQLite metadata errors fail closed\n";
}

void TestUnversionedDatabaseIsUnknownNotFresh() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create schema-state fixture");
	try {
		auto result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Fresh,
				"an empty SQLite database was not classified as fresh");

		Require(
			sqlite3_set_authorizer(db, DenyCountFunction, nullptr) == SQLITE_OK,
			"could not deny unversioned object-count metadata");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(
			result.kind == FreshDatabaseSchema::Kind::Unknown
				&& result.error.find("Could not inspect unversioned") != std::string::npos,
			"a failed unversioned prepare was mistaken for an empty database");
		sqlite3_set_authorizer(db, nullptr, nullptr);

		auto interrupt = CountFunctionInterrupt();
		Require(
			sqlite3_set_authorizer(db, MarkCountFunction, &interrupt) == SQLITE_OK,
			"could not observe unversioned object-count preparation");
		sqlite3_progress_handler(
			db,
			1,
			InterruptAfterCountFunction,
			&interrupt);
		result = FreshDatabaseSchema::Inspect(db, 4);
		sqlite3_progress_handler(db, 0, nullptr, nullptr);
		sqlite3_set_authorizer(db, nullptr, nullptr);
		Require(
			interrupt.seen
				&& result.kind == FreshDatabaseSchema::Kind::Unknown
				&& !result.error.empty(),
			"an interrupted unversioned metadata query was mistaken for an empty database");

		Exec(
			db,
			"CREATE TABLE HistoricalMessage (id INTEGER PRIMARY KEY, body TEXT);"
			"INSERT INTO HistoricalMessage VALUES (7, 'preserve-me')");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Unknown,
				"an unversioned database containing data was treated as fresh");
		Require(
			result.error.find("no SchemaVersion") != std::string::npos,
			"unversioned database failed for an unexpected reason");
		Require(
			ScalarInt(
				db,
				"SELECT count(*) FROM HistoricalMessage "
				"WHERE id = 7 AND body = 'preserve-me'") == 1,
			"schema inspection modified unversioned historical data");

		Exec(db,
			"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Unknown,
				"SchemaVersion without a row was treated as fresh");
		Exec(db, "INSERT INTO SchemaVersion VALUES (1, 2)");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Versioned
				&& result.version == 2,
				"a valid version row was not recognized");

		Require(
			sqlite3_set_authorizer(db, DenySchemaVersionRead, nullptr) == SQLITE_OK,
			"could not deny schema-version metadata reads");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(
			result.kind == FreshDatabaseSchema::Kind::Unknown
				&& result.error.find("prepare schema version") != std::string::npos,
			"a denied schema-version query was not reported as unknown");
		sqlite3_set_authorizer(db, nullptr, nullptr);

		Exec(db, "UPDATE SchemaVersion SET version = 'not-an-integer' WHERE id = 1");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Unknown
				&& result.error.find("not an integer") != std::string::npos,
				"a non-integer schema version was accepted");
		Exec(db, "UPDATE SchemaVersion SET version = -1 WHERE id = 1");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Unknown
				&& result.error.find("Unsupported") != std::string::npos,
				"a negative schema version was accepted");
		Exec(db, "UPDATE SchemaVersion SET version = 5 WHERE id = 1");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Unknown
				&& result.error.find("Unsupported") != std::string::npos,
				"a schema version newer than the client was accepted");

		Require(
			sqlite3_set_authorizer(db, DenyTableListRead, nullptr) == SQLITE_OK,
			"could not deny schema-object metadata reads");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(result.kind == FreshDatabaseSchema::Kind::Unknown
				&& !result.error.empty(),
				"a denied schema-object query was mistaken for an empty database");
		sqlite3_set_authorizer(db, nullptr, nullptr);

		Exec(
			db,
			"DROP TABLE SchemaVersion;"
			"CREATE TABLE SchemaVersion (id INTEGER, version INTEGER);"
			"INSERT INTO SchemaVersion VALUES (1, 2), (1, 3);");
		result = FreshDatabaseSchema::Inspect(db, 4);
		Require(
			result.kind == FreshDatabaseSchema::Kind::Unknown
				&& result.error.find("multiple version rows") != std::string::npos,
			"multiple schema-version rows were not rejected");
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS unversioned historical schema fails closed\n";
}

} // namespace

void RunDatabaseMigrationTests() {
	TestRuntime::ResetKey();
	FreshVault::SetKey(Core::App().domain().local().localKey());
	TestLegacySavedMediaMigration();
	TestMessageMigration();
	TestWrongMessageContextFailsBeforeCopy();
	TestWrongHqThumbPathContextFailsBeforeCopy();
	TestWrongEditedHqThumbPathContextFailsBeforeCopy();
	TestPreflightFailureLeavesSourceUntouched();
	TestUnverifiedAyu2PrefixFailsClosed();
	TestMalformedHistoricalAyu1FailsClosed();
	TestLegacyCopyKeepsAuthenticatedSecretRows();
	TestWrongSecretContextFailsBeforeCopy();
	TestMigrationSequenceRollbackPreservesDatabase();
	TestLegacyFileFailureRollsBackAndPreservesSource();
	TestLegacyFileCopyUsesSchemaDefaults();
	TestSnapshotStageOwnsMemoryAcrossDetachFailure();
	TestSqliteBackupSnapshotIncludesWalWithoutMutatingSource();
	TestUnknownLegacySchemaIsRejectedBeforeCopy();
	TestRecoveryAttemptIndexSurvivesRestart();
	TestSqliteMetadataErrorsAreNotAbsence();
	TestUnversionedDatabaseIsUnknownNotFresh();
}
