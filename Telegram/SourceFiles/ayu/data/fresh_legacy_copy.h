// This is the source code of freshGram.
#pragma once

#include "ayu/data/fresh_migration_v4.h"

#include <cstddef>
#include <string>
#include <vector>

struct sqlite3;

namespace FreshLegacyCopy {

struct Result {
	bool ok = false;
	// A failed stage may still own an attachment when SQLite refused DETACH.
	// The connection must remain alive until that attachment is detached or
	// the connection is closed.
	bool attached = false;
	int sqliteCode = 0;
	long long deleted = 0;
	long long edited = 0;
	long long others = 0;
	double milliseconds = 0.;
	std::string error;
};

struct ImageResult {
	bool ok = false;
	std::vector<unsigned char> bytes;
	std::string error;
};

// Copies a supported, versioned historical database into main. Unknown
// source-only tables with rows and source-only columns are rejected before
// copying; missing target columns are intentionally mapped to typed defaults
// because those columns were introduced by later schema versions. The caller
// owns the transaction; FGV envelopes are authenticated before any table is
// copied.
[[nodiscard]] Result Run(
	sqlite3 *db,
	const char *schema,
	FreshMigrationV4::OpenEnvelope openEnvelope = nullptr);

[[nodiscard]] Result RunAndCommit(
	sqlite3 *db,
	const char *schema,
	int schemaVersion,
	FreshMigrationV4::OpenEnvelope openEnvelope);

// Staging attaches an immutable in-memory copy as "legacy". Call it before
// starting a caller-owned transaction; detach only after commit or rollback.
[[nodiscard]] Result StageFromFile(sqlite3 *db, const char *sourcePath);
// Attaches a SQLite-owned immutable image. SQLite owns the copied allocation
// until DETACH/connection close, including when DETACH itself fails.
[[nodiscard]] Result StageFromImage(
	sqlite3 *db,
	const unsigned char *data,
	std::size_t size);
// Captures the committed SQLite logical image (including committed WAL
// frames) through the read-only SQLite Backup API. The source and sidecars
// are never modified or removed.
[[nodiscard]] ImageResult SnapshotFile(const char *sourcePath);
[[nodiscard]] bool VerifyImage(
	const unsigned char *data,
	std::size_t size,
	std::string &error);
[[nodiscard]] bool DetachStaged(sqlite3 *db, std::string &error);

// Convenience for callers without an outer transaction.
[[nodiscard]] Result RunFromFile(
	sqlite3 *db,
	const char *sourcePath,
	int schemaVersion,
	FreshMigrationV4::OpenEnvelope openEnvelope);

} // namespace FreshLegacyCopy
