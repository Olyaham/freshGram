// This is the source code of freshGram.
#pragma once

#include "ayu/data/fresh_migration_v4.h"

#include <string>

struct sqlite3;

namespace FreshLegacyCopy {

struct Result {
	bool ok = false;
	long long deleted = 0;
	long long edited = 0;
	long long others = 0;
	double milliseconds = 0.;
	std::string error;
};

// Copies an attached old database into main. The caller owns the transaction;
// FGV envelopes are authenticated before any table is copied.
[[nodiscard]] Result Run(
	sqlite3 *db,
	const char *schema,
	FreshMigrationV4::OpenEnvelope openEnvelope = nullptr);

[[nodiscard]] Result RunAndCommit(
	sqlite3 *db,
	const char *schema,
	int schemaVersion,
	FreshMigrationV4::OpenEnvelope openEnvelope);

[[nodiscard]] Result RunFromFile(
	sqlite3 *db,
	const char *sourcePath,
	int schemaVersion,
	FreshMigrationV4::OpenEnvelope openEnvelope);

} // namespace FreshLegacyCopy
