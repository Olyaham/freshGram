// This is the source code of freshGram.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

struct sqlite3;

namespace FreshMigrationV4 {

using OpenEnvelope = bool (*)(
	const unsigned char *sealed,
	std::size_t size,
	const std::string &context,
	std::vector<unsigned char> &plain);

struct Result {
	bool ok = false;
	bool migrated = false;
	long long deleted = 0;
	long long edited = 0;
	double milliseconds = 0.;
	std::string error;
};

// Read-only validation that runs before schema synchronization or migrations.
[[nodiscard]] bool Preflight(
	sqlite3 *db,
	const char *schema,
	OpenEnvelope openEnvelope,
	std::string &error);

// Copies the wide message tables into the compact tables in main. Historical
// row envelopes are authenticated and decrypted before they are copied.
// Secret-chat envelopes are authenticated but left sealed for SecretManager.
// An envelope opener backed by the matching local vault key is required when
// the source contains FGV data. Main source tables are dropped after a
// successful copy; attached source tables are never modified.
// The compact tables must exist already, the caller owns the transaction.
[[nodiscard]] Result Run(
	sqlite3 *db,
	const char *schema = "main",
	OpenEnvelope openEnvelope = nullptr);

} // namespace FreshMigrationV4
