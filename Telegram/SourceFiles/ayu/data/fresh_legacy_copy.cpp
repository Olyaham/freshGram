// This is the source code of freshGram.
#include "ayu/data/fresh_legacy_copy.h"

#include "ayu/data/fresh_migration_v4.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <set>
#include <string>
#include <vector>

namespace FreshLegacyCopy {
namespace {

using Clock = std::chrono::steady_clock;

struct Column {
	std::string name;
	std::string type;
	bool notNull = false;
	bool primaryKey = false;
};

[[nodiscard]] std::string Quote(const std::string &name) {
	return "\"" + name + "\"";
}

[[nodiscard]] std::vector<Column> ColumnsOf(
		sqlite3 *db,
		const std::string &schema,
		const std::string &table) {
	auto result = std::vector<Column>();
	sqlite3_stmt *statement = nullptr;
	const auto sql = "PRAGMA " + schema + ".table_info(" + Quote(table) + ")";
	if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
		return result;
	}
	while (sqlite3_step(statement) == SQLITE_ROW) {
		auto column = Column();
		column.name = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
		const auto type = sqlite3_column_text(statement, 2);
		column.type = type ? reinterpret_cast<const char*>(type) : "";
		column.notNull = sqlite3_column_int(statement, 3) != 0;
		column.primaryKey = sqlite3_column_int(statement, 5) != 0;
		result.push_back(std::move(column));
	}
	sqlite3_finalize(statement);
	return result;
}

[[nodiscard]] std::vector<std::string> TablesOf(sqlite3 *db, const std::string &schema) {
	auto result = std::vector<std::string>();
	sqlite3_stmt *statement = nullptr;
	const auto sql = "SELECT name FROM " + schema + ".sqlite_master WHERE type = 'table' "
		"AND name NOT LIKE 'sqlite_%' ORDER BY name";
	if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) != SQLITE_OK) {
		return result;
	}
	while (sqlite3_step(statement) == SQLITE_ROW) {
		result.push_back(reinterpret_cast<const char*>(sqlite3_column_text(statement, 0)));
	}
	sqlite3_finalize(statement);
	return result;
}

[[nodiscard]] std::string SqliteError(sqlite3 *db, const char *operation) {
	return std::string(operation) + ": " + sqlite3_errmsg(db);
}

[[nodiscard]] bool Exec(
		sqlite3 *db,
		const char *sql,
		std::string &error) {
	char *message = nullptr;
	if (sqlite3_exec(db, sql, nullptr, nullptr, &message) == SQLITE_OK) {
		return true;
	}
	error = message ? message : sqlite3_errmsg(db);
	sqlite3_free(message);
	return false;
}

class AttachedLegacy {
public:
	explicit AttachedLegacy(sqlite3 *db) : _db(db) {
	}

	~AttachedLegacy() {
		if (_attached) {
			sqlite3_exec(_db, "DETACH DATABASE legacy", nullptr, nullptr, nullptr);
		}
	}

	[[nodiscard]] bool Attach(std::string &error) {
		if (!Exec(_db, "ATTACH DATABASE ':memory:' AS legacy", error)) {
			return false;
		}
		_attached = true;
		return true;
	}

private:
	sqlite3 *_db = nullptr;
	bool _attached = false;
};

class ReadOnlySource {
public:
	~ReadOnlySource() {
		if (_db) {
			sqlite3_close(_db);
		}
	}

	[[nodiscard]] bool Open(const char *path, std::string &error) {
		const auto code = sqlite3_open_v2(
			path,
			&_db,
			SQLITE_OPEN_READONLY,
			nullptr);
		if (code == SQLITE_OK) {
			return true;
		}
		error = _db
			? SqliteError(_db, "Could not open legacy database read-only")
			: "Could not allocate the legacy database handle";
		return false;
	}

	[[nodiscard]] sqlite3 *get() const {
		return _db;
	}

private:
	sqlite3 *_db = nullptr;
};

[[nodiscard]] bool CopyDatabase(
		sqlite3 *destination,
		sqlite3 *source,
		std::string &error) {
	auto backup = sqlite3_backup_init(
		destination,
		"legacy",
		source,
		"main");
	if (!backup) {
		error = SqliteError(destination, "Could not stage legacy database");
		return false;
	}
	auto code = SQLITE_OK;
	const auto deadline = Clock::now() + std::chrono::seconds(5);
	while (true) {
		code = sqlite3_backup_step(backup, 256);
		if (code == SQLITE_DONE) {
			break;
		} else if (code == SQLITE_OK) {
			continue;
		} else if ((code == SQLITE_BUSY || code == SQLITE_LOCKED)
			&& Clock::now() < deadline) {
			sqlite3_sleep(10);
			continue;
		}
		break;
	}
	const auto finish = sqlite3_backup_finish(backup);
	if (code != SQLITE_DONE) {
		error = SqliteError(destination, "Could not stage legacy database");
		return false;
	} else if (finish != SQLITE_OK) {
		error = SqliteError(destination, "Could not finish legacy database staging");
		return false;
	}
	return true;
}

// What a column that is required gets when the old row has nothing for it.
[[nodiscard]] std::string DefaultFor(const std::string &declared) {
	auto type = declared;
	std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) {
		return char(std::toupper(c));
	});
	if (type.find("BLOB") != std::string::npos) {
		return "X''";
	} else if (type.find("CHAR") != std::string::npos
		|| type.find("TEXT") != std::string::npos
		|| type.find("CLOB") != std::string::npos) {
		return "''";
	}
	return "0";
}

} // namespace

Result Run(
		sqlite3 *db,
		const char *schemaName,
		FreshMigrationV4::OpenEnvelope openEnvelope) {
	const auto started = Clock::now();
	const auto schema = std::string(schemaName);
	auto result = Result();
	const auto messages = FreshMigrationV4::Run(
		db,
		schemaName,
		openEnvelope);
	if (!messages.ok) {
		result.error = messages.error;
		return result;
	}
	result.deleted = messages.deleted;
	result.edited = messages.edited;
	const auto skipped = std::set<std::string>{
		"DeletedMessage",
		"EditedMessage",
		"SchemaVersion",
	};
	for (const auto &table : TablesOf(db, schema)) {
		if (skipped.contains(table)) {
			continue;
		}
		const auto target = ColumnsOf(db, "main", table);
		if (target.empty()) {
			continue;
		}
		const auto source = ColumnsOf(db, schema, table);
		auto has = std::set<std::string>();
		for (const auto &column : source) {
			has.insert(column.name);
		}
		auto names = std::string();
		auto values = std::string();
		for (const auto &column : target) {
			const auto name = Quote(column.name);
			auto value = std::string();
			if (has.contains(column.name)) {
				value = (column.notNull && !column.primaryKey)
					? "COALESCE(" + name + ", " + DefaultFor(column.type) + ")"
					: name;
			} else if (column.notNull && !column.primaryKey) {
				value = DefaultFor(column.type);
			} else {
				value = "NULL";
			}
			names += (names.empty() ? "" : ", ") + name;
			values += (values.empty() ? "" : ", ") + value;
		}
		const auto sql = "INSERT INTO main." + Quote(table) + " (" + names + ") SELECT " + values
			+ " FROM " + schema + "." + Quote(table);
		char *error = nullptr;
		if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
			result.error = "Failed to copy " + table + ": " + (error ? error : sqlite3_errmsg(db));
			sqlite3_free(error);
			return result;
		}
		result.others += sqlite3_changes64(db);
	}
	result.ok = true;
	result.milliseconds = std::chrono::duration<double, std::milli>(
		Clock::now() - started).count();
	return result;
}

Result RunAndCommit(
		sqlite3 *db,
		const char *schema,
		int schemaVersion,
		FreshMigrationV4::OpenEnvelope openEnvelope) {
	auto result = Result();
	if (!Exec(db, "BEGIN", result.error)) {
		return result;
	}
	try {
		result = Run(db, schema, openEnvelope);
		if (!result.ok) {
			sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
			return result;
		}
		auto statement = static_cast<sqlite3_stmt *>(nullptr);
		auto code = sqlite3_prepare_v2(
			db,
			"INSERT OR REPLACE INTO main.SchemaVersion (id, version) "
			"VALUES (1, ?1)",
			-1,
			&statement,
			nullptr);
		if (code == SQLITE_OK) {
			code = sqlite3_bind_int(statement, 1, schemaVersion);
		}
		if (code == SQLITE_OK) {
			code = sqlite3_step(statement);
			if (code == SQLITE_DONE) {
				code = SQLITE_OK;
			}
		}
		sqlite3_finalize(statement);
		if (code != SQLITE_OK) {
			result.ok = false;
			result.error = SqliteError(db, "Could not update the schema version");
			sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
			return result;
		}
		if (!Exec(db, "COMMIT", result.error)) {
			result.ok = false;
			sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
			return result;
		}
		return result;
	} catch (const std::exception &exception) {
		sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
		result.ok = false;
		result.error = exception.what();
		return result;
	} catch (...) {
		sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
		result.ok = false;
		result.error = "Unexpected exception while importing legacy database";
		return result;
	}
}

Result RunFromFile(
		sqlite3 *db,
		const char *sourcePath,
		int schemaVersion,
		FreshMigrationV4::OpenEnvelope openEnvelope) {
	auto result = Result();
	auto source = ReadOnlySource();
	if (!source.Open(sourcePath, result.error)) {
		return result;
	}
	sqlite3_busy_timeout(source.get(), 5000);
	auto attached = AttachedLegacy(db);
	if (!attached.Attach(result.error)) {
		return result;
	}
	if (!CopyDatabase(db, source.get(), result.error)) {
		return result;
	}
	return RunAndCommit(db, "legacy", schemaVersion, openEnvelope);
}

} // namespace FreshLegacyCopy
