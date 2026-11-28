#include "core/application.h"

#include "ayu/data/fresh_legacy_copy.h"
#include "ayu/data/fresh_migration_v4.h"
#include "ayu/data/fresh_vault.h"
#include "ayu/data/message_rows.h"
#include "ayu/libs/sqlite/sqlite3.h"
#include "ayu/secret/secret_vault.h"

#include <QtCore/QByteArray>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QTemporaryDir>

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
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

void InsertDeletedFixtures(sqlite3 *db, bool mismatchedContext = false) {
	Exec(db, "CREATE TABLE DeletedMessage ("
			 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			 "messageId INTEGER, "
			 "text TEXT, textEntities BLOB, fwdName TEXT, replySerialized "
			 "BLOB, mediaPath TEXT)");
	auto insert = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
					db,
					"INSERT INTO DeletedMessage "
					"(fakeId, userId, dialogId, messageId, text, textEntities, "
					"fwdName, replySerialized, mediaPath) "
					"VALUES (?1, 7, -3, ?2, ?3, ?4, ?5, ?6, ?7)",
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
	const auto sealedText = Seal(text42, textContext);
	const auto sealedEntities =
			Vault::Seal(Bytes{0, 2, 128, 255}, entitiesContext);
	const auto sealedForwardName = Seal("historical channel", fwdContext);
	const auto sealedReply = Vault::Seal(Bytes{16, 0, 32, 255}, replyContext);
	const auto sealedMediaPath =
			Seal("./tdata/ayu_media/7_-3_42.bin", mediaPathContext);
	Require(!sealedText.empty(), "could not seal synthetic text");
	Require(!sealedEntities.empty(), "could not seal synthetic entities");
	Require(!sealedForwardName.empty(),
			"could not seal synthetic forward name");
	Require(!sealedReply.empty(), "could not seal synthetic reply data");
	Require(!sealedMediaPath.empty(), "could not seal synthetic media path");

	sqlite3_bind_int(insert, 1, 1);
	sqlite3_bind_int(insert, 2, 42);
	BindText(insert, 3, WrapText(sealedText));
	BindBlob(insert, 4, sealedEntities);
	BindText(insert, 5, WrapText(sealedForwardName));
	BindBlob(insert, 6, sealedReply);
	BindText(insert, 7, WrapText(sealedMediaPath));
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

void InsertEditedFixture(sqlite3 *db) {
	Exec(db, "CREATE TABLE EditedMessage ("
			 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			 "messageId INTEGER, "
			 "fwdName TEXT, replySerialized BLOB)");
	const auto fwdName = WrapText(
			Seal("edited channel", "ayu-row-v1:EditedMessage:6:8:100:fwdName"));
	const auto reply =
			Vault::Seal(Bytes{11, 0, 22, 255},
						"ayu-row-v1:EditedMessage:6:8:100:replySerialized");
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(sqlite3_prepare_v2(
					db,
					"INSERT INTO EditedMessage VALUES (1, 6, 8, 100, ?1, ?2)",
					-1, &statement, nullptr) == SQLITE_OK,
			"could not prepare the edited-message fixture");
	BindText(statement, 1, fwdName);
	BindBlob(statement, 2, reply);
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

void TestUnconfirmedTextPrefixFailsClosed() {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
			"could not create SQLite fixture");
	try {
		CreateCompactDeletedTable(db);
		Exec(db,
			 "CREATE TABLE DeletedMessage ("
			 "fakeId INTEGER PRIMARY KEY, userId INTEGER, dialogId INTEGER, "
			 "messageId INTEGER, text TEXT)");
		auto stored = WrapText(Seal("unknown wrapper",
									"ayu-row-v1:DeletedMessage:1:2:3:text"));
		stored.replace(0, 5, "ayu2:");
		auto insert = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
						db,
						"INSERT INTO DeletedMessage VALUES (1, 1, 2, 3, ?1)",
						-1, &insert, nullptr) == SQLITE_OK,
				"could not prepare unknown-wrapper fixture");
		BindText(insert, 1, stored);
		Require(sqlite3_step(insert) == SQLITE_DONE,
				"could not insert unknown-wrapper fixture");
		sqlite3_finalize(insert);

		const auto result = FreshMigrationV4::Run(db, "main", OpenEnvelope);
		Require(!result.ok, "unconfirmed ayu2 wrapper was accepted");
		Require(result.error.find("Cannot authenticate legacy FGV envelope") !=
						std::string::npos,
				"unconfirmed wrapper failed for an unexpected reason");
		auto count = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(db, "SELECT count(*) FROM DeletedMessageV2",
								   -1, &count, nullptr) == SQLITE_OK,
				"could not verify unknown-wrapper preflight");
		Require(sqlite3_step(count) == SQLITE_ROW &&
						sqlite3_column_int(count, 0) == 0,
				"unconfirmed wrapper was copied before rejection");
		sqlite3_finalize(count);
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS unconfirmed ayu2 wrapper rejected before copy\n";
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
		Exec(db, "ATTACH DATABASE ':memory:' AS legacy");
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
		Exec(db, "ATTACH DATABASE ':memory:' AS legacy");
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

} // namespace

void RunDatabaseMigrationTests() {
	TestRuntime::ResetKey();
	FreshVault::SetKey(Core::App().domain().local().localKey());
	TestLegacySavedMediaMigration();
	TestMessageMigration();
	TestWrongMessageContextFailsBeforeCopy();
	TestUnconfirmedTextPrefixFailsClosed();
	TestLegacyCopyKeepsAuthenticatedSecretRows();
	TestWrongSecretContextFailsBeforeCopy();
}
