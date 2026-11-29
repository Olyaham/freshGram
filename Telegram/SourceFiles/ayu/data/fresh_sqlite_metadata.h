// This file is part of freshGram.
#pragma once

#include "ayu/libs/sqlite/sqlite3.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace FreshSqliteMetadata {

template <typename T>
struct Result {
	T value{};
	std::string error;

	[[nodiscard]] bool ok() const {
		return error.empty();
	}
};

struct Column {
	std::string name;
	std::string type;
	bool notNull = false;
	bool primaryKey = false;
};

[[nodiscard]] inline std::string QuoteIdentifier(const std::string &name) {
	auto result = std::string("\"");
	for (const auto ch : name) {
		result += (ch == '"') ? "\"\"" : std::string(1, ch);
	}
	return result + '"';
}

[[nodiscard]] inline std::string Error(
		sqlite3 *db,
		const char *operation,
		int code) {
	return std::string(operation) + " (SQLite "
		+ std::to_string(code) + "): "
		+ (db ? sqlite3_errmsg(db) : "no database handle");
}

[[nodiscard]] inline Result<bool> TableExists(
		sqlite3 *db,
		const std::string &schema,
		const std::string &name) {
	auto result = Result<bool>();
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	const auto sql = "SELECT 1 FROM " + QuoteIdentifier(schema)
		+ ".sqlite_master WHERE type = 'table' AND name = ?1 LIMIT 1";
	auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
	if (code != SQLITE_OK) {
		result.error = Error(db, "Could not prepare table metadata query", code);
		return result;
	}
	code = sqlite3_bind_text(
		statement,
		1,
		name.data(),
		int(name.size()),
		SQLITE_TRANSIENT);
	if (code != SQLITE_OK) {
		result.error = Error(db, "Could not bind table metadata query", code);
		sqlite3_finalize(statement);
		return result;
	}
	code = sqlite3_step(statement);
	if (code == SQLITE_ROW) {
		result.value = true;
		code = sqlite3_step(statement);
	}
	if (code != SQLITE_DONE) {
		result.error = Error(db, "Could not read table metadata", code);
		sqlite3_finalize(statement);
		return result;
	}
	code = sqlite3_finalize(statement);
	if (code != SQLITE_OK) {
		result.error = Error(db, "Could not finalize table metadata query", code);
	}
	return result;
}

[[nodiscard]] inline Result<std::vector<std::string>> TablesOf(
		sqlite3 *db,
		const std::string &schema) {
	auto result = Result<std::vector<std::string>>();
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	const auto sql = "SELECT name FROM " + QuoteIdentifier(schema)
		+ ".sqlite_master WHERE type = 'table' "
		"AND name NOT LIKE 'sqlite_%' ORDER BY name";
	auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
	if (code != SQLITE_OK) {
		result.error = Error(db, "Could not prepare table list query", code);
		return result;
	}
	while ((code = sqlite3_step(statement)) == SQLITE_ROW) {
		const auto name = sqlite3_column_text(statement, 0);
		if (!name) {
			result.error = "Table metadata contained a null table name.";
			break;
		}
		result.value.emplace_back(
			reinterpret_cast<const char*>(name));
	}
	if (result.error.empty() && code != SQLITE_DONE) {
		result.error = Error(db, "Could not read table list", code);
	}
	const auto finalize = sqlite3_finalize(statement);
	if (result.error.empty() && finalize != SQLITE_OK) {
		result.error = Error(db, "Could not finalize table list query", finalize);
	}
	return result;
}

[[nodiscard]] inline Result<std::optional<std::vector<Column>>> ColumnsOf(
		sqlite3 *db,
		const std::string &schema,
		const std::string &table) {
	auto result = Result<std::optional<std::vector<Column>>>();
	const auto exists = TableExists(db, schema, table);
	if (!exists.ok()) {
		result.error = exists.error;
		return result;
	} else if (!exists.value) {
		return result;
	}

	auto columns = std::vector<Column>();
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	const auto sql = "PRAGMA " + QuoteIdentifier(schema)
		+ ".table_info(" + QuoteIdentifier(table) + ")";
	auto code = sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
	if (code != SQLITE_OK) {
		result.error = Error(db, "Could not prepare column metadata query", code);
		return result;
	}
	while ((code = sqlite3_step(statement)) == SQLITE_ROW) {
		const auto name = sqlite3_column_text(statement, 1);
		if (!name) {
			result.error = "Column metadata contained a null column name.";
			break;
		}
		auto column = Column();
		column.name = reinterpret_cast<const char*>(name);
		const auto type = sqlite3_column_text(statement, 2);
		column.type = type
			? reinterpret_cast<const char*>(type)
			: "";
		column.notNull = sqlite3_column_int(statement, 3) != 0;
		column.primaryKey = sqlite3_column_int(statement, 5) != 0;
		columns.push_back(std::move(column));
	}
	if (result.error.empty() && code != SQLITE_DONE) {
		result.error = Error(db, "Could not read column metadata", code);
	}
	const auto finalize = sqlite3_finalize(statement);
	if (result.error.empty() && finalize != SQLITE_OK) {
		result.error = Error(db, "Could not finalize column metadata query", finalize);
	} else if (result.error.empty() && columns.empty()) {
		result.error = "Existing table returned no column metadata.";
	}
	if (result.error.empty()) {
		result.value = std::move(columns);
	}
	return result;
}

} // namespace FreshSqliteMetadata
