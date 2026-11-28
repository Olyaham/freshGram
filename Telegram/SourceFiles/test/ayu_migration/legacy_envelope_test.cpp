#include "ayu/data/fresh_migration_v4.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <QtCore/QByteArray>

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace FreshStorage {

std::string CurrentPath(const std::string &path) {
	return path;
}

} // namespace FreshStorage

namespace {

void Require(bool condition, const char *message) {
	if (!condition) {
		throw std::runtime_error(message);
	}
}

bool RejectEnvelope(
		const unsigned char*,
		std::size_t,
		const std::string &,
		std::vector<unsigned char> &) {
	return false;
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

void Insert(
		sqlite3 *db,
		const std::string &table,
		const std::string &column,
		const void *value,
		int size,
		bool isBlob) {
	auto statement = static_cast<sqlite3_stmt*>(nullptr);
	const auto sql = "INSERT INTO \"" + table + "\" (\"" + column + "\") VALUES (?1)";
	Require(
		sqlite3_prepare_v2(
			db,
			sql.c_str(),
			-1,
			&statement,
			nullptr) == SQLITE_OK,
		"could not prepare the fixture insert");
	const auto bound = isBlob
		? sqlite3_bind_blob(statement, 1, value, size, SQLITE_TRANSIENT)
		: sqlite3_bind_text(
			statement,
			1,
			static_cast<const char*>(value),
			size,
			SQLITE_TRANSIENT);
	const auto stepResult = (bound == SQLITE_OK) ? sqlite3_step(statement) : SQLITE_ERROR;
	sqlite3_finalize(statement);
	Require(stepResult == SQLITE_DONE, "could not insert the fixture row");
}

void RunCase(
		const std::string &name,
		const std::string &table,
		const std::string &column,
		const void *value,
		int size,
		bool isBlob,
		bool expectRejected) {
	auto db = static_cast<sqlite3*>(nullptr);
	Require(
		sqlite3_open(":memory:", &db) == SQLITE_OK,
		"could not create the in-memory fixture database");
	try {
		const auto create = "CREATE TABLE \"" + table + "\" (\""
			+ column + "\" " + (isBlob ? "BLOB" : "TEXT") + ")";
		Exec(db, create.c_str());
		Insert(db, table, column, value, size, isBlob);

		const auto result = FreshMigrationV4::Run(
			db,
			"main",
			RejectEnvelope);
		if (expectRejected) {
			Require(!result.ok, "legacy FGV envelope unexpectedly passed migration");
			Require(
				result.error.find("Cannot authenticate legacy FGV envelope")
					!= std::string::npos,
				"migration did not explain the FGV authentication failure");
		} else {
			Require(
				result.ok,
				("benign legacy value was rejected: " + result.error).c_str());
		}

		auto count = static_cast<sqlite3_stmt*>(nullptr);
		const auto countSql = "SELECT count(*) FROM \"" + table + "\"";
		Require(
			sqlite3_prepare_v2(
				db,
				countSql.c_str(),
				-1,
				&count,
				nullptr) == SQLITE_OK,
			"could not prepare the preservation check");
		const auto step = sqlite3_step(count);
		const auto rows = (step == SQLITE_ROW)
			? sqlite3_column_int(count, 0)
			: -1;
		sqlite3_finalize(count);
		Require(rows == 1, "the preflight changed the legacy source row");
		auto preserved = static_cast<sqlite3_stmt*>(nullptr);
		const auto valueSql = "SELECT \"" + column + "\" FROM \"" + table + "\"";
		Require(
			sqlite3_prepare_v2(
				db,
				valueSql.c_str(),
				-1,
				&preserved,
				nullptr) == SQLITE_OK,
			"could not prepare the source-value preservation check");
		const auto valueStep = sqlite3_step(preserved);
		const auto actualSize = (valueStep == SQLITE_ROW)
			? sqlite3_column_bytes(preserved, 0)
			: -1;
		const auto actualValue = (valueStep == SQLITE_ROW)
			? (isBlob
				? sqlite3_column_blob(preserved, 0)
				: sqlite3_column_text(preserved, 0))
			: nullptr;
		const auto sameValue = actualSize == size
			&& actualValue
			&& !std::memcmp(actualValue, value, size);
		sqlite3_finalize(preserved);
		Require(sameValue, "the preflight changed the legacy source value");
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
	sqlite3_close(db);
	std::cout << "PASS " << name << '\n';
}

} // namespace

int main(int argc, char **argv) {
	try {
		if (argc == 2) {
			auto db = static_cast<sqlite3*>(nullptr);
			Require(
				sqlite3_open_v2(argv[1], &db, SQLITE_OPEN_READONLY, nullptr)
					== SQLITE_OK,
				"could not open the supplied synthetic profile");
			const auto result = FreshMigrationV4::Run(
				db,
				"main",
				RejectEnvelope);
			sqlite3_close(db);
			Require(!result.ok, "the synthetic legacy profile was not rejected");
			Require(
				result.error.find("Cannot authenticate legacy FGV envelope")
					!= std::string::npos,
				"the synthetic profile failed for an unexpected reason");
			std::cout << "PASS MIG-04 reject synthetic profile before copying\n";
			return 0;
		} else if (argc != 1) {
			throw std::runtime_error("usage: freshgram_ayu_migration_test [synthetic-db]");
		}

		auto fgv = QByteArray(32, '\0');
		std::memcpy(fgv.data(), "FGV2", 4);
		const auto fgvText = std::string("ayu1:")
			+ fgv.toBase64().toStdString();
		RunCase(
			"MIG-01 reject FGV text in a historically sealed field",
			"DeletedMessage",
			"text",
			fgvText.data(),
			int(fgvText.size()),
			false,
			true);
		RunCase(
			"MIG-02 reject FGV blob in a known encrypted field",
			"SecretChat",
			"keyData",
			fgv.constData(),
			fgv.size(),
			true,
			true);
		RunCase(
			"MIG-03 do not inspect unrelated regex filter text",
			"RegexFilter",
			"text",
			"ayu1:RkdWMQ",
			11,
			false,
			false);
		RunCase(
			"MIG-03 preserve non-envelope strings and unrelated columns",
			"LegacyValues",
			"notes",
			fgvText.data(),
			int(fgvText.size()),
			false,
			false);
		const auto fgvBlob = "FGV1";
		RunCase(
			"MIG-03 preserve unrelated binary columns",
			"LegacyValues",
			"payload",
			fgvBlob,
			4,
			true,
			false);
		RunCase(
			"MIG-04 preserve ordinary plaintext without a database migration",
			"RegexFilter",
			"text",
			"legacy plaintext",
			16,
			false,
			false);
		RunCase(
			"MIG-05 reject truncated FGV binary marker",
			"SecretChat",
			"keyData",
			fgvBlob,
			4,
			true,
			true);
	} catch (const std::exception &error) {
		std::cerr << "FAIL " << error.what() << '\n';
		return 1;
	}
	return 0;
}
