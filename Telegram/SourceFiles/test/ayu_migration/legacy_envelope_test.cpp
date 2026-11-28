#include "ayu/data/fresh_migration_v4.h"
#include "ayu/libs/sqlite/sqlite3.h"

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
		const std::string &text,
		const void *blob,
		int blobSize) {
	auto statement = static_cast<sqlite3_stmt*>(nullptr);
	Require(
		sqlite3_prepare_v2(
			db,
			"INSERT INTO LegacyValues (text_value, blob_value) VALUES (?1, ?2)",
			-1,
			&statement,
			nullptr) == SQLITE_OK,
		"could not prepare the fixture insert");
	const auto textResult = sqlite3_bind_text(
		statement,
		1,
		text.data(),
		int(text.size()),
		SQLITE_TRANSIENT);
	const auto blobResult = sqlite3_bind_blob(
		statement,
		2,
		blob,
		blobSize,
		SQLITE_TRANSIENT);
	const auto stepResult = (textResult == SQLITE_OK && blobResult == SQLITE_OK)
		? sqlite3_step(statement)
		: SQLITE_ERROR;
	sqlite3_finalize(statement);
	Require(stepResult == SQLITE_DONE, "could not insert the fixture row");
}

void RunCase(
		const std::string &name,
		const std::string &text,
		const void *blob,
		int blobSize,
		bool expectRejected) {
	auto db = static_cast<sqlite3*>(nullptr);
	Require(
		sqlite3_open(":memory:", &db) == SQLITE_OK,
		"could not create the in-memory fixture database");
	try {
		Exec(db, "CREATE TABLE LegacyValues (text_value TEXT, blob_value BLOB)");
		Insert(db, text, blob, blobSize);

		const auto result = FreshMigrationV4::Run(db);
		if (expectRejected) {
			Require(!result.ok, "legacy FGV envelope unexpectedly passed migration");
			Require(
				result.error.find("Unsupported legacy FGV row envelope")
					!= std::string::npos,
				"migration did not explain why the legacy data was rejected");
		} else {
			Require(
				result.ok,
				("benign legacy value was rejected: " + result.error).c_str());
		}

		auto count = static_cast<sqlite3_stmt*>(nullptr);
		Require(
			sqlite3_prepare_v2(
				db,
				"SELECT count(*) FROM LegacyValues",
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
			const auto result = FreshMigrationV4::Run(db);
			sqlite3_close(db);
			Require(!result.ok, "the synthetic legacy profile was not rejected");
			Require(
				result.error.find("Unsupported legacy FGV row envelope")
					!= std::string::npos,
				"the synthetic profile failed for an unexpected reason");
			std::cout << "PASS reject synthetic legacy profile before copying\n";
			return 0;
		} else if (argc != 1) {
			throw std::runtime_error("usage: freshgram_ayu_migration_test [synthetic-db]");
		}

		auto fgvText = std::string("ayu2:RkdWMg");
		fgvText.append(38, 'A');
		RunCase("reject FGV-wrapped text", fgvText, nullptr, 0, true);
		RunCase(
			"reject truncated FGV-wrapped text",
			"ayu1:RkdWMQ",
			nullptr,
			0,
			true);

		const auto fgvBlob = "FGV1";
		RunCase("reject FGV blob", "", fgvBlob, 4, true);

		RunCase(
			"preserve literal prefix strings",
			"ayu1:literal-not-base64; ayu2:also-not-an-envelope",
			nullptr,
			0,
			false);
	} catch (const std::exception &error) {
		std::cerr << "FAIL " << error.what() << '\n';
		return 1;
	}
	return 0;
}
