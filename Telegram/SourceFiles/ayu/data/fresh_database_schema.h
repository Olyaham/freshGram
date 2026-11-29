// This file is part of freshGram.
#pragma once

#include "ayu/data/fresh_sqlite_metadata.h"

#include <algorithm>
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

[[nodiscard]] inline Result Inspect(
		sqlite3 *db,
		const std::string &schema,
		int latestVersion) {
	auto result = Result();
	const auto schemaVersion = FreshSqliteMetadata::TableExists(
		db,
		schema,
		"SchemaVersion");
	if (!schemaVersion.ok()) {
		result.error = schemaVersion.error;
		return result;
	}
	if (!schemaVersion.value) {
		auto statement = static_cast<sqlite3_stmt *>(nullptr);
		const auto sql =
			"SELECT count(*) FROM "
			+ FreshSqliteMetadata::QuoteIdentifier(schema)
			+ ".sqlite_master "
			"WHERE name NOT LIKE 'sqlite_%' "
			"AND type IN ('table', 'index', 'view', 'trigger')";
		auto code = sqlite3_prepare_v2(
			db,
			sql.c_str(),
			-1,
			&statement,
			nullptr);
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

	const auto columns = FreshSqliteMetadata::ColumnsOf(
		db,
		schema,
		"SchemaVersion");
	if (!columns.ok()) {
		result.error = columns.error;
		return result;
	}
	if (!columns.value
		|| columns.value->size() != 2
		|| !std::any_of(
			columns.value->begin(),
			columns.value->end(),
			[](const auto &column) { return column.name == "id"; })
		|| !std::any_of(
			columns.value->begin(),
			columns.value->end(),
			[](const auto &column) { return column.name == "version"; })) {
		result.error = "SchemaVersion has an unsupported column layout.";
		return result;
	}

	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	const auto versionSql = "SELECT id, version FROM "
		+ FreshSqliteMetadata::QuoteIdentifier(schema)
		+ ".SchemaVersion";
	auto code = sqlite3_prepare_v2(
		db,
		versionSql.c_str(),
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
	auto rowCount = 0;
	auto version = sqlite3_int64();
	while ((code = sqlite3_step(statement)) == SQLITE_ROW) {
		++rowCount;
		if (rowCount > 1) {
			result.error = "SchemaVersion has multiple version rows.";
			break;
		} else if (sqlite3_column_type(statement, 0) != SQLITE_INTEGER
			|| sqlite3_column_int64(statement, 0) != 1) {
			result.error = "SchemaVersion has an invalid row id.";
			break;
		} else if (sqlite3_column_type(statement, 1) != SQLITE_INTEGER) {
			result.error = "SchemaVersion is not an integer.";
			break;
		}
		version = sqlite3_column_int64(statement, 1);
	}
	if (result.error.empty() && code != SQLITE_DONE) {
		result.error = FreshSqliteMetadata::Error(
			db,
			"Could not read schema version",
			code);
	}
	code = sqlite3_finalize(statement);
	if (result.error.empty() && code != SQLITE_OK) {
		result.error = FreshSqliteMetadata::Error(
			db,
			"Could not finalize schema version query",
			code);
	}
	if (!result.error.empty()) {
		return result;
	} else if (!rowCount) {
		result.error = "SchemaVersion has no version row.";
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

[[nodiscard]] inline Result Inspect(sqlite3 *db, int latestVersion) {
	return Inspect(db, "main", latestVersion);
}

} // namespace FreshDatabaseSchema
