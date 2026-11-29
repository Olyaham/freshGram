// This is the source code of freshGram.
#include "ayu/data/fresh_legacy_copy.h"

#include "ayu/data/fresh_database_schema.h"
#include "ayu/data/fresh_migration_v4.h"
#include "ayu/data/fresh_sqlite_metadata.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <exception>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace FreshLegacyCopy {
namespace {

using Clock = std::chrono::steady_clock;

[[nodiscard]] std::string Quote(const std::string &name) {
	return FreshSqliteMetadata::QuoteIdentifier(name);
}

[[nodiscard]] std::string SqliteError(sqlite3 *db, const char *operation) {
	return std::string(operation) + ": " + sqlite3_errmsg(db);
}

[[nodiscard]] bool IntegrityCheck(
		sqlite3 *db,
		const std::string &schema,
		std::string &error) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	const auto sql = "PRAGMA " + Quote(schema) + ".quick_check(1)";
	auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
	if (code != SQLITE_OK) {
		error = SqliteError(db, "Could not prepare source quick_check");
		return false;
	}
	code = sqlite3_step(statement);
	if (code != SQLITE_ROW) {
		error = SqliteError(db, "Source quick_check did not return a result");
		sqlite3_finalize(statement);
		return false;
	}
	const auto text = sqlite3_column_text(statement, 0);
	const auto ok = text
		&& std::string(reinterpret_cast<const char*>(text)) == "ok";
	code = sqlite3_step(statement);
	if (!ok) {
		error = "Source SQLite quick_check found damaged database pages";
	} else if (code != SQLITE_DONE) {
		error = SqliteError(db, "Could not finish source quick_check");
	}
	const auto finalize = sqlite3_finalize(statement);
	if (error.empty() && finalize != SQLITE_OK) {
		error = SqliteError(db, "Could not finalize source quick_check");
	}
	return error.empty();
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

	[[nodiscard]] bool Detach(std::string &error) {
		if (!_attached) {
			return true;
		}
		if (!Exec(_db, "DETACH DATABASE legacy", error)) {
			return false;
		}
		_attached = false;
		return true;
	}

	void Release() {
		_attached = false;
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

	[[nodiscard]] bool BeginSnapshot(std::string &error) {
		if (!Exec(_db, "BEGIN", error)) {
			return false;
		}
		auto statement = static_cast<sqlite3_stmt *>(nullptr);
		auto code = sqlite3_prepare_v2(
			_db,
			"SELECT count(*) FROM main.sqlite_master",
			-1,
			&statement,
			nullptr);
		if (code == SQLITE_OK) {
			code = sqlite3_step(statement);
			if (code == SQLITE_ROW) {
				code = sqlite3_step(statement);
			}
		}
		if (code != SQLITE_DONE) {
			error = SqliteError(_db, "Could not establish legacy snapshot");
			sqlite3_finalize(statement);
			return false;
		}
		code = sqlite3_finalize(statement);
		if (code != SQLITE_OK) {
			error = SqliteError(_db, "Could not finish legacy snapshot query");
			return false;
		}
		return true;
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

[[nodiscard]] bool CountRows(
		sqlite3 *db,
		const std::string &schema,
		const std::string &table,
		sqlite3_int64 &count,
		std::string &error) {
	const auto sql = "SELECT count(*) FROM "
		+ Quote(schema) + "." + Quote(table);
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
	if (code != SQLITE_OK) {
		error = SqliteError(db, "Could not inspect source table rows");
		return false;
	}
	code = sqlite3_step(statement);
	if (code == SQLITE_ROW) {
		count = sqlite3_column_int64(statement, 0);
		code = sqlite3_step(statement);
	}
	if (code != SQLITE_DONE) {
		error = SqliteError(db, "Could not count source table rows");
		sqlite3_finalize(statement);
		return false;
	}
	code = sqlite3_finalize(statement);
	if (code != SQLITE_OK) {
		error = SqliteError(db, "Could not finalize source table row count");
		return false;
	}
	return true;
}

[[nodiscard]] bool HasUnsupportedObjects(
		sqlite3 *db,
		const std::string &schema,
		std::string &error) {
	const auto sql = "SELECT type, name FROM "
		+ Quote(schema) + ".sqlite_master "
		"WHERE type IN ('view', 'trigger') "
		"AND name NOT LIKE 'sqlite_%' LIMIT 1";
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
	if (code != SQLITE_OK) {
		error = SqliteError(db, "Could not inspect source schema objects");
		return true;
	}
	code = sqlite3_step(statement);
	if (code == SQLITE_ROW) {
		const auto type = sqlite3_column_text(statement, 0);
		const auto name = sqlite3_column_text(statement, 1);
		error = "Unsupported source schema object "
			+ std::string(type
				? reinterpret_cast<const char*>(type)
				: "unknown")
			+ " "
			+ std::string(name
				? reinterpret_cast<const char*>(name)
				: "unknown")
			+ "; refusing migration before copying data";
	} else if (code != SQLITE_DONE) {
		error = SqliteError(db, "Could not read source schema objects");
	}
	const auto finalize = sqlite3_finalize(statement);
	if (error.empty() && finalize != SQLITE_OK) {
		error = SqliteError(db, "Could not finalize source schema inspection");
	}
	return !error.empty();
}

[[nodiscard]] bool ValidateCopyShape(
		sqlite3 *db,
		const std::string &schema,
		int latestVersion,
		std::string &error) {
	if (!IntegrityCheck(db, schema, error)) {
		return false;
	}
	const auto inspected = FreshDatabaseSchema::Inspect(
		db,
		schema,
		latestVersion);
	if (inspected.kind != FreshDatabaseSchema::Kind::Versioned) {
		error = inspected.error.empty()
			? "Legacy database is not a supported versioned profile."
			: inspected.error;
		return false;
	}
	if (HasUnsupportedObjects(db, schema, error)) {
		return false;
	}
	const auto tables = FreshSqliteMetadata::TablesOf(db, schema);
	if (!tables.ok()) {
		error = tables.error;
		return false;
	}
	const auto handled = std::set<std::string>{
		"DeletedMessage",
		"EditedMessage",
		"SchemaVersion",
	};
	const auto historicalMessageColumns = std::set<std::string>{
		"fakeId",
		"userId",
		"dialogId",
		"messageId",
		"topicId",
		"fromId",
		"groupedId",
		"date",
		"flags",
		"editDate",
		"views",
		"replyMessageId",
		"replyTopId",
		"replyForumTopic",
		"entityCreateDate",
		"text",
		"textEntities",
		"mediaPath",
		"documentType",
		"documentSerialized",
		"postAuthor",
		"peerId",
		"fwdFlags",
		"fwdFromId",
		"fwdName",
		"fwdDate",
		"fwdPostAuthor",
		"replyFlags",
		"replyPeerId",
		"replySerialized",
		"replyMarkupSerialized",
		"hqThumbPath",
		"thumbsSerialized",
		"documentAttributesSerialized",
		"mimeType",
	};
	for (const auto &table : tables.value) {
		const auto source = FreshSqliteMetadata::ColumnsOf(
			db,
			schema,
			table);
		if (!source.ok() || !source.value) {
			error = source.ok()
				? "Source table disappeared while validating: " + table
				: source.error;
			return false;
		}
		if (handled.contains(table)) {
			if (table == "DeletedMessage" || table == "EditedMessage") {
				for (const auto &column : *source.value) {
					if (!historicalMessageColumns.contains(column.name)) {
						error = "Unsupported source column "
							+ schema + "." + table + "." + column.name
							+ "; refusing migration before copying data";
						return false;
					}
				}
			}
			continue;
		}
		const auto target = FreshSqliteMetadata::ColumnsOf(db, "main", table);
		if (!target.ok()) {
			error = target.error;
			return false;
		}
		if (!target.value) {
			auto rows = sqlite3_int64();
			if (!CountRows(db, schema, table, rows, error)) {
				return false;
			} else if (rows) {
				error = "Source-only table " + schema + "." + table
					+ " contains rows with no supported target mapping; "
					"refusing migration before copying data";
				return false;
			}
			continue;
		}
		auto targetColumns = std::set<std::string>();
		for (const auto &column : *target.value) {
			targetColumns.insert(column.name);
		}
		for (const auto &column : *source.value) {
			if (!targetColumns.contains(column.name)) {
				error = "Unsupported source column "
					+ schema + "." + table + "." + column.name
					+ "; refusing migration before copying data";
				return false;
			}
		}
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
	const auto schema = std::string(schemaName ? schemaName : "");
	auto result = Result();
	if (!db || !schemaName || !*schemaName) {
		result.error = "A database handle and legacy schema name are required";
		return result;
	}
	if (!ValidateCopyShape(db, schema, 4, result.error)) {
		return result;
	}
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
	const auto tables = FreshSqliteMetadata::TablesOf(db, schema);
	if (!tables.ok()) {
		result.error = tables.error;
		return result;
	}
	for (const auto &table : tables.value) {
		if (skipped.contains(table)) {
			continue;
		}
		const auto target = FreshSqliteMetadata::ColumnsOf(db, "main", table);
		if (!target.ok()) {
			result.error = target.error;
			return result;
		} else if (!target.value) {
			continue;
		}
		const auto source = FreshSqliteMetadata::ColumnsOf(db, schema, table);
		if (!source.ok()) {
			result.error = source.error;
			return result;
		} else if (!source.value) {
			result.error = "Source table disappeared while staging: " + table;
			return result;
		}
		auto has = std::set<std::string>();
		for (const auto &column : *source.value) {
			has.insert(column.name);
		}
		auto names = std::string();
		auto values = std::string();
		for (const auto &column : *target.value) {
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
	if (!db || !schema || !*schema) {
		result.error = "A database handle and legacy schema name are required";
		return result;
	}
	const auto ownsTransaction = sqlite3_get_autocommit(db) != 0;
	if (ownsTransaction && !Exec(db, "BEGIN", result.error)) {
		return result;
	}
	try {
		result = Run(db, schema, openEnvelope);
		if (!result.ok) {
			if (ownsTransaction) {
				sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
			}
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
			if (ownsTransaction) {
				sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
			}
			return result;
		}
		if (ownsTransaction && !Exec(db, "COMMIT", result.error)) {
			result.ok = false;
			sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
			return result;
		}
		return result;
	} catch (const std::exception &exception) {
		if (ownsTransaction) {
			sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
		}
		result.ok = false;
		result.error = exception.what();
		return result;
	} catch (...) {
		if (ownsTransaction) {
			sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
		}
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
	if (!sqlite3_get_autocommit(db)) {
		result.error =
			"RunFromFile requires autocommit; stage the source before the caller transaction";
		return result;
	}
	const auto staged = StageFromFile(db, sourcePath);
	if (!staged.ok) {
		return staged;
	}
	result = RunAndCommit(db, "legacy", schemaVersion, openEnvelope);
	auto detachError = std::string();
	if (!DetachStaged(db, detachError)) {
		result.attached = true;
		result.ok = false;
		result.error = result.error.empty()
			? detachError
			: result.error + "; " + detachError;
	} else {
		result.attached = false;
	}
	return result;
}

Result StageFromFile(sqlite3 *db, const char *sourcePath) {
	auto result = Result();
	if (!db || !sourcePath || !*sourcePath) {
		result.error = "A database handle and legacy source path are required";
		return result;
	}
	auto source = ReadOnlySource();
	if (!source.Open(sourcePath, result.error)) {
		return result;
	}
	sqlite3_busy_timeout(source.get(), 5000);
	if (!source.BeginSnapshot(result.error)) {
		return result;
	}
	auto attached = AttachedLegacy(db);
	if (!attached.Attach(result.error)) {
		return result;
	}
	if (!CopyDatabase(db, source.get(), result.error)) {
		auto detachError = std::string();
		if (!attached.Detach(detachError)) {
			result.attached = true;
			result.error += "; " + detachError;
			attached.Release();
		}
		return result;
	}
	attached.Release();
	result.ok = true;
	result.attached = true;
	return result;
}

Result StageFromImage(
		sqlite3 *db,
		const unsigned char *data,
		std::size_t size) {
	auto result = Result();
	if (!db || !data || !size
		|| size > std::size_t(std::numeric_limits<sqlite3_int64>::max())) {
		result.error = "A database handle and non-empty SQLite image are required";
		result.sqliteCode = SQLITE_MISUSE;
		return result;
	}
	auto attached = AttachedLegacy(db);
	if (!attached.Attach(result.error)) {
		return result;
	}
	auto buffer = static_cast<unsigned char*>(
		sqlite3_malloc64(sqlite3_uint64(size)));
	if (!buffer) {
		result.error = "Could not allocate SQLite-owned snapshot memory";
		result.sqliteCode = SQLITE_NOMEM;
		auto detachError = std::string();
		if (!attached.Detach(detachError)) {
			result.attached = true;
			result.error += "; " + detachError;
			attached.Release();
		}
		return result;
	}
	std::memcpy(buffer, data, size);
	const auto bytes = sqlite3_int64(size);
	const auto code = sqlite3_deserialize(
		db,
		"legacy",
		buffer,
		bytes,
		bytes,
		SQLITE_DESERIALIZE_READONLY | SQLITE_DESERIALIZE_FREEONCLOSE);
	if (code != SQLITE_OK) {
		result.error = SqliteError(db, "Could not deserialize legacy snapshot");
		result.sqliteCode = code;
		auto detachError = std::string();
		if (!attached.Detach(detachError)) {
			result.attached = true;
			result.error += "; " + detachError;
			attached.Release();
		}
		return result;
	}
	attached.Release();
	result.ok = true;
	result.attached = true;
	return result;
}

namespace {

struct SqliteHandle {
	sqlite3 *db = nullptr;

	~SqliteHandle() {
		if (db) {
			sqlite3_close(db);
		}
	}
};

[[nodiscard]] bool QuickCheck(sqlite3 *db, std::string &error) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	auto code = sqlite3_prepare_v2(
		db,
		"PRAGMA quick_check(1)",
		-1,
		&statement,
		nullptr);
	if (code != SQLITE_OK) {
		error = SqliteError(db, "Could not prepare SQLite quick_check");
		return false;
	}
	code = sqlite3_step(statement);
	if (code != SQLITE_ROW) {
		error = SqliteError(db, "SQLite quick_check did not return a result");
		sqlite3_finalize(statement);
		return false;
	}
	const auto text = sqlite3_column_text(statement, 0);
	const auto ok = text
		&& std::string(reinterpret_cast<const char*>(text)) == "ok";
	code = sqlite3_step(statement);
	if (!ok) {
		error = "SQLite quick_check found damaged database pages";
	} else if (code != SQLITE_DONE) {
		error = SqliteError(db, "Could not finish SQLite quick_check");
	}
	const auto finalize = sqlite3_finalize(statement);
	if (error.empty() && finalize != SQLITE_OK) {
		error = SqliteError(db, "Could not finalize SQLite quick_check");
	}
	return error.empty();
}

[[nodiscard]] bool NormalizeJournalHeader(
		unsigned char *data,
		std::size_t size,
		std::string &error) {
	if (!data || size < 100
		|| std::memcmp(data, "SQLite format 3\0", 16) != 0
		|| (data[18] != 1 && data[18] != 2)
		|| (data[19] != 1 && data[19] != 2)) {
		error = "SQLite image has an invalid or unsupported journal header";
		return false;
	}
	// sqlite3_backup has already folded committed WAL frames into this image.
	// Convert only the file-format read/write markers so a deserialized image
	// does not attempt to find external -wal/-shm files.
	data[18] = 1;
	data[19] = 1;
	return true;
}

} // namespace

bool VerifyImage(
		const unsigned char *data,
		std::size_t size,
		std::string &error) {
	error.clear();
	if (!data || size < 100
		|| std::memcmp(data, "SQLite format 3\0", 16) != 0
		|| size > std::size_t(std::numeric_limits<sqlite3_int64>::max())) {
		error = "SQLite image has an invalid header or size";
		return false;
	}
	auto handle = SqliteHandle();
	auto code = sqlite3_open_v2(
		":memory:",
		&handle.db,
		SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
		nullptr);
	if (code != SQLITE_OK) {
		error = handle.db
			? SqliteError(handle.db, "Could not open SQLite image verifier")
			: "Could not allocate SQLite image verifier";
		return false;
	}
	const auto bytes = sqlite3_int64(size);
	auto copy = static_cast<unsigned char*>(sqlite3_malloc64(sqlite3_uint64(size)));
	if (!copy) {
		error = "Could not allocate SQLite image verification memory";
		return false;
	}
	std::memcpy(copy, data, size);
	if (!NormalizeJournalHeader(copy, size, error)) {
		sqlite3_free(copy);
		return false;
	}
	code = sqlite3_deserialize(
		handle.db,
		"main",
		copy,
		bytes,
		bytes,
		SQLITE_DESERIALIZE_READONLY | SQLITE_DESERIALIZE_FREEONCLOSE);
	if (code != SQLITE_OK) {
		error = SqliteError(handle.db, "Could not deserialize SQLite image");
		return false;
	}
	return QuickCheck(handle.db, error);
}

ImageResult SnapshotFile(const char *sourcePath) {
	auto result = ImageResult();
	if (!sourcePath || !*sourcePath) {
		result.error = "A non-empty SQLite source path is required";
		return result;
	}
	auto source = SqliteHandle();
	auto code = sqlite3_open_v2(
		sourcePath,
		&source.db,
		SQLITE_OPEN_READONLY,
		nullptr);
	if (code != SQLITE_OK) {
		result.error = source.db
			? SqliteError(source.db, "Could not open SQLite source read-only")
			: "Could not allocate SQLite source handle";
		return result;
	}
	sqlite3_busy_timeout(source.db, 5000);
	auto destination = SqliteHandle();
	code = sqlite3_open_v2(
		":memory:",
		&destination.db,
		SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
		nullptr);
	if (code != SQLITE_OK) {
		result.error = destination.db
			? SqliteError(destination.db, "Could not open SQLite snapshot target")
			: "Could not allocate SQLite snapshot target";
		return result;
	}
	auto backup = sqlite3_backup_init(
		destination.db,
		"main",
		source.db,
		"main");
	if (!backup) {
		result.error = SqliteError(destination.db, "Could not start SQLite backup");
		return result;
	}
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
		result.error = SqliteError(destination.db, "Could not capture SQLite snapshot");
		return result;
	} else if (finish != SQLITE_OK) {
		result.error = SqliteError(destination.db, "Could not finish SQLite snapshot");
		return result;
	}
	if (!QuickCheck(destination.db, result.error)) {
		return result;
	}
	auto size = sqlite3_int64();
	const auto serialized = sqlite3_serialize(
		destination.db,
		"main",
		&size,
		0);
	if (!serialized || size <= 0) {
		result.error = "Could not serialize the SQLite backup image";
		sqlite3_free(serialized);
		return result;
	}
	result.bytes.assign(serialized, serialized + size);
	sqlite3_free(serialized);
	if (!NormalizeJournalHeader(
			result.bytes.data(),
			result.bytes.size(),
			result.error)) {
		result.bytes.clear();
		return result;
	}
	if (!VerifyImage(result.bytes.data(), result.bytes.size(), result.error)) {
		result.bytes.clear();
		return result;
	}
	result.ok = true;
	return result;
}

bool DetachStaged(sqlite3 *db, std::string &error) {
	if (!db) {
		error = "Could not detach a staged legacy database without a handle";
		return false;
	}
	return Exec(db, "DETACH DATABASE legacy", error);
}

} // namespace FreshLegacyCopy
