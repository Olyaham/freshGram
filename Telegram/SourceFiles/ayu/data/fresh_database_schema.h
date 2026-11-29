// This file is part of freshGram.
#pragma once

#include "ayu/data/fresh_sqlite_metadata.h"

#include <string>

namespace FreshDatabaseSchema {

enum class Kind {
	Fresh,
	Versioned,
	Unknown,
};

struct Result {
	Kind kind = Kind::Unknown;
	int version = 0;
	std::string error;
};

[[nodiscard]] inline Result Inspect(sqlite3 *db, int latestVersion) {
	auto result = Result();
	const auto schemaVersion = FreshSqliteMetadata::TableExists(
		db,
		"main",
		"SchemaVersion");
	if (!schemaVersion.ok()) {
		result.error = schemaVersion.error;
		return result;
	}
	if (!schemaVersion.value) {
		auto statement = static_cast<sqlite3_stmt *>(nullptr);
		const auto sql =
			"SELECT count(*) FROM main.sqlite_master "
			"WHERE name NOT LIKE 'sqlite_%' "
			"AND type IN ('table', 'index', 'view', 'trigger')";
		auto code = sqlite3_prepare_v2(db, sql, -1, &statement, nullptr);
		if (code != SQLITE_OK) {
			result.error = FreshSqliteMetadata::Error(
				db,
				"Could not inspect unversioned database",
				code);
			return result;
		}
		code = sqlite3_step(statement);
		if (code != SQLITE_ROW) {
			result.error = FreshSqliteMetadata::Error(
				db,
				"Could not read unversioned database metadata",
				code);
			sqlite3_finalize(statement);
			return result;
		}
		const auto objectCount = sqlite3_column_int64(statement, 0);
		code = sqlite3_step(statement);
		if (code != SQLITE_DONE) {
			result.error = FreshSqliteMetadata::Error(
				db,
				"Could not finish unversioned database metadata query",
				code);
			sqlite3_finalize(statement);
			return result;
		}
		code = sqlite3_finalize(statement);
		if (code != SQLITE_OK) {
			result.error = FreshSqliteMetadata::Error(
				db,
				"Could not finalize unversioned database metadata query",
				code);
			return result;
		}
		if (objectCount == 0) {
			result.kind = Kind::Fresh;
		} else {
			result.error =
				"Database has user schema objects but no SchemaVersion table.";
		}
		return result;
	}

	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	auto code = sqlite3_prepare_v2(
		db,
		"SELECT version FROM main.SchemaVersion WHERE id = 1",
		-1,
		&statement,
		nullptr);
	if (code != SQLITE_OK) {
		result.error = FreshSqliteMetadata::Error(
			db,
			"Could not prepare schema version query",
			code);
		return result;
	}
	code = sqlite3_step(statement);
	if (code == SQLITE_DONE) {
		result.error = "SchemaVersion has no version row.";
		sqlite3_finalize(statement);
		return result;
	} else if (code != SQLITE_ROW) {
		result.error = FreshSqliteMetadata::Error(
			db,
			"Could not read schema version",
			code);
		sqlite3_finalize(statement);
		return result;
	} else if (sqlite3_column_type(statement, 0) != SQLITE_INTEGER) {
		result.error = "SchemaVersion is not an integer.";
		sqlite3_finalize(statement);
		return result;
	}
	const auto version = sqlite3_column_int64(statement, 0);
	code = sqlite3_step(statement);
	if (code != SQLITE_DONE) {
		result.error = FreshSqliteMetadata::Error(
			db,
			"Could not finish schema version query",
			code);
		sqlite3_finalize(statement);
		return result;
	}
	code = sqlite3_finalize(statement);
	if (code != SQLITE_OK) {
		result.error = FreshSqliteMetadata::Error(
			db,
			"Could not finalize schema version query",
			code);
		return result;
	}
	if (version < 0 || version > latestVersion) {
		result.error = "Unsupported database schema version: "
			+ std::to_string(version);
		return result;
	}
	result.kind = Kind::Versioned;
	result.version = int(version);
	return result;
}

} // namespace FreshDatabaseSchema
