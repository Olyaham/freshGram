#include "ayu/data/fresh_migration_v4.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <iostream>
#include <string>

namespace FreshStorage {

std::string CurrentPath(const std::string &path) {
	return path;
}

} // namespace FreshStorage

namespace {

bool Exec(sqlite3 *db, const char *sql) {
	char *error = nullptr;
	const auto result = sqlite3_exec(db, sql, nullptr, nullptr, &error);
	if (result != SQLITE_OK) {
		std::cerr << (error ? error : sqlite3_errmsg(db)) << '\n';
		sqlite3_free(error);
		return false;
	}
	return true;
}

} // namespace

int main(int argc, char **argv) {
	if (argc != 2) {
		std::cerr << "usage: migration_v4_probe <synthetic-v3.sqlite>\n";
		return 2;
	}
	auto db = static_cast<sqlite3*>(nullptr);
	if (sqlite3_open_v2(argv[1], &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
		std::cerr << (db ? sqlite3_errmsg(db) : "sqlite open failed") << '\n';
		sqlite3_close(db);
		return 2;
	}
	const auto schema = R"SQL(
		CREATE TABLE DeletedMessageV2 (
			fakeId INTEGER PRIMARY KEY AUTOINCREMENT,
			userId INTEGER, dialogId INTEGER, messageId INTEGER,
			topicId INTEGER, fromId INTEGER, groupedId INTEGER,
			date INTEGER, flags INTEGER, editDate INTEGER, views INTEGER,
			replyMessageId INTEGER, replyTopId INTEGER, replyForumTopic INTEGER,
			entityCreateDate INTEGER, text TEXT, textEntities BLOB,
			mediaPath TEXT, documentType INTEGER, documentSerialized BLOB,
			postAuthor TEXT, extra BLOB
		);
		CREATE TABLE EditedMessageV2 (
			fakeId INTEGER PRIMARY KEY AUTOINCREMENT,
			userId INTEGER, dialogId INTEGER, messageId INTEGER,
			topicId INTEGER, fromId INTEGER, groupedId INTEGER,
			date INTEGER, flags INTEGER, editDate INTEGER, views INTEGER,
			replyMessageId INTEGER, replyTopId INTEGER, replyForumTopic INTEGER,
			entityCreateDate INTEGER, text TEXT, textEntities BLOB,
			mediaPath TEXT, documentType INTEGER, documentSerialized BLOB,
			postAuthor TEXT, extra BLOB
		);
	)SQL";
	if (!Exec(db, schema) || !Exec(db, "BEGIN")) {
		sqlite3_close(db);
		return 2;
	}
	const auto result = FreshMigrationV4::Run(db);
	if (!result.ok || !Exec(db, "COMMIT")) {
		std::cerr << "migration failed: " << result.error << '\n';
		Exec(db, "ROLLBACK");
		sqlite3_close(db);
		return 1;
	}
	std::cout << "migrated deleted=" << result.deleted
		<< " edited=" << result.edited << '\n';
	auto statement = static_cast<sqlite3_stmt*>(nullptr);
	if (sqlite3_prepare_v2(
			db,
			"SELECT messageId, substr(text, 1, 5), hex(substr(textEntities, 1, 4)), "
			"entityCreateDate, length(extra) FROM DeletedMessageV2 ORDER BY messageId",
			-1,
			&statement,
			nullptr) != SQLITE_OK) {
		std::cerr << sqlite3_errmsg(db) << '\n';
		sqlite3_close(db);
		return 2;
	}
	auto rows = 0;
	while (sqlite3_step(statement) == SQLITE_ROW) {
		const auto text = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
		const auto magic = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
		std::cout << "messageId=" << sqlite3_column_int(statement, 0)
			<< " textPrefix=" << (text ? text : "")
			<< " entityMagic=" << (magic ? magic : "")
			<< " created=" << sqlite3_column_int(statement, 3)
			<< " extraBytes=" << sqlite3_column_int(statement, 4) << '\n';
		++rows;
	}
	sqlite3_finalize(statement);
	sqlite3_close(db);
	return rows == 4 ? 0 : 1;
}
