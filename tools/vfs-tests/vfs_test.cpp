// Standalone fault-injection tests for FreshEncryptedVfs.
//
// No Telegram/Qt build is needed: the test links the vendored SQLite
// amalgamation and the VFS translation unit directly.
//
// The VFS is compiled with RAND_bytes/HMAC/EVP_* renamed to the Test*
// wrappers below; the wrappers call the real OpenSSL functions unless a
// failpoint is armed.

// The VFS translation unit is compiled with these names redirected to the
// Test* wrappers; the test itself must call the real OpenSSL functions.
#ifdef RAND_bytes
#undef RAND_bytes
#endif
#ifdef HMAC
#undef HMAC
#endif
#ifdef EVP_EncryptUpdate
#undef EVP_EncryptUpdate
#endif
#ifdef EVP_DecryptUpdate
#undef EVP_DecryptUpdate
#endif

#include "ayu/data/fresh_encrypted_vfs.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {

std::atomic<int> RandFailAt{-1};
std::atomic<int> RandCalls{0};
std::atomic<int> HmacFailAt{-1};
std::atomic<int> HmacCalls{0};
std::atomic<int> EncryptFailAt{-1};
std::atomic<int> EncryptCalls{0};
std::atomic<int> DecryptFailAt{-1};
std::atomic<int> DecryptCalls{0};

bool ShouldFail(std::atomic<int> &failAt, std::atomic<int> &calls) {
	const auto at = failAt.load();
	if (at < 0) {
		return false;
	}
	return calls.fetch_add(1) >= at;
}

int Failures = 0;

void Check(bool ok, const std::string &what) {
	if (!ok) {
		++Failures;
		std::cerr << "FAIL: " << what << "\n";
	} else {
		std::cout << "ok: " << what << "\n";
	}
}

std::array<unsigned char, 32> MakeKey(unsigned char seed) {
	auto key = std::array<unsigned char, 32>();
	for (auto i = 0; i != key.size(); ++i) {
		key[i] = static_cast<unsigned char>(seed + i * 17);
	}
	return key;
}

bool Exec(sqlite3 *db, const std::string &sql, std::string *error = nullptr) {
	char *message = nullptr;
	const auto rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &message);
	if (rc != SQLITE_OK && error) {
		*error = message ? message : sqlite3_errmsg(db);
	}
	sqlite3_free(message);
	return rc == SQLITE_OK;
}

std::string Scalar(sqlite3 *db, const std::string &sql, int *rcOut = nullptr) {
	sqlite3_stmt *statement = nullptr;
	auto rc = sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr);
	std::string result;
	if (rc == SQLITE_OK) {
		rc = sqlite3_step(statement);
		if (rc == SQLITE_ROW) {
			if (const auto text = sqlite3_column_text(statement, 0)) {
				result = reinterpret_cast<const char*>(text);
			}
			rc = SQLITE_OK;
		}
	}
	sqlite3_finalize(statement);
	if (rcOut) {
		*rcOut = rc;
	}
	return result;
}

bool Configure(sqlite3 *db) {
	auto reserve = FreshEncryptedVfs::kReserveBytes;
	if (sqlite3_file_control(db, "main", SQLITE_FCNTL_RESERVE_BYTES, &reserve)
		!= SQLITE_OK) {
		return false;
	}
	if (!Exec(db, "PRAGMA page_size = 4096")) {
		return false;
	}
	if (!Exec(db, "PRAGMA journal_mode = TRUNCATE")) {
		return false;
	}
	return Exec(db, "PRAGMA synchronous = FULL");
}

sqlite3 *Open(const std::string &path, unsigned char keySeed, bool create) {
	auto key = MakeKey(keySeed);
	if (!FreshEncryptedVfs::Register(key.data(), key.size(), path.c_str())) {
		return nullptr;
	}
	auto flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_MAIN_DB;
	if (create) {
		flags |= SQLITE_OPEN_CREATE;
	}
	sqlite3 *db = nullptr;
	if (sqlite3_open_v2(path.c_str(), &db, flags, nullptr) != SQLITE_OK) {
		sqlite3_close(db);
		return nullptr;
	}
	sqlite3_busy_timeout(db, 5000);
	if (!Configure(db)) {
		sqlite3_close(db);
		return nullptr;
	}
	return db;
}

bool QueryOk(sqlite3 *db, const std::string &sql, std::string *error = nullptr) {
	return Exec(db, sql, error);
}

bool CreateProfile(const std::string &path, int rows = 120) {
	auto db = Open(path, 1, true);
	if (!db) {
		return false;
	}
	auto ok = QueryOk(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, payload BLOB)");
	sqlite3_stmt *statement = nullptr;
	if (ok) {
		ok = sqlite3_prepare_v2(
			db,
			"INSERT INTO t(payload) VALUES (?)",
			-1,
			&statement,
			nullptr) == SQLITE_OK;
	}
	if (ok) {
		Exec(db, "BEGIN");
		auto payload = std::vector<unsigned char>(2048);
		for (auto row = 0; row != rows && ok; ++row) {
			for (auto i = 0; i != payload.size(); ++i) {
				payload[i] = static_cast<unsigned char>((i * 31 + row * 7) % 251);
			}
			sqlite3_bind_blob(statement, 1, payload.data(), int(payload.size()),
				SQLITE_TRANSIENT);
			ok = sqlite3_step(statement) == SQLITE_DONE;
			sqlite3_reset(statement);
		}
		sqlite3_finalize(statement);
		ok = ok && Exec(db, "COMMIT");
	}
	if (!ok) {
		Exec(db, "ROLLBACK");
	}
	ok = ok && Scalar(db, "PRAGMA integrity_check") == "ok";
	sqlite3_close(db);
	return ok;
}

bool CountIs(const std::string &path, unsigned char keySeed, int expected) {
	auto db = Open(path, keySeed, false);
	if (!db) {
		return false;
	}
	const auto ok = Scalar(db, "SELECT count(*) FROM t") == std::to_string(expected)
		&& Scalar(db, "PRAGMA integrity_check") == "ok";
	sqlite3_close(db);
	return ok;
}

bool CopyFile(const std::string &from, const std::string &to) {
	std::error_code error;
	std::filesystem::copy_file(
		from,
		to,
		std::filesystem::copy_options::overwrite_existing,
		error);
	return !error;
}

bool WriteZeros(const std::string &path, std::streamoff offset, size_t size) {
	std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
	if (!file) {
		return false;
	}
	file.seekp(offset);
	const auto zeros = std::vector<char>(size, 0);
	file.write(zeros.data(), std::streamsize(zeros.size()));
	return bool(file);
}

bool FlipByte(const std::string &path, std::streamoff offset) {
	std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
	if (!file) {
		return false;
	}
	file.seekg(offset);
	char value = 0;
	file.read(&value, 1);
	value ^= 0x5A;
	file.seekp(offset);
	file.write(&value, 1);
	return bool(file);
}

bool TruncateFile(const std::string &path, std::streamoff size) {
	std::error_code error;
	std::filesystem::resize_file(path, std::size_t(size), error);
	return !error;
}

bool WriteRawFile(const std::string &path, const std::vector<unsigned char> &data) {
	std::ofstream file(path, std::ios::binary | std::ios::trunc);
	if (!file) {
		return false;
	}
	file.write(
		reinterpret_cast<const char*>(data.data()),
		std::streamsize(data.size()));
	return bool(file);
}

bool SameContent(const std::string &left, const std::string &right) {
	std::ifstream first(left, std::ios::binary);
	std::ifstream second(right, std::ios::binary);
	if (!first || !second) {
		return false;
	}
	auto a = std::vector<char>(
		std::istreambuf_iterator<char>(first),
		std::istreambuf_iterator<char>());
	auto b = std::vector<char>(
		std::istreambuf_iterator<char>(second),
		std::istreambuf_iterator<char>());
	return a == b;
}

bool SetFileSizeLimit(rlim_t limit, rlim_t *previous) {
	struct rlimit old = {};
	if (getrlimit(RLIMIT_FSIZE, &old) != 0) {
		return false;
	}
	*previous = old.rlim_cur;
	struct rlimit next = old;
	next.rlim_cur = limit;
	return setrlimit(RLIMIT_FSIZE, &next) == 0;
}

bool RestoreFileSizeLimit(rlim_t previous) {
	struct rlimit old = {};
	if (getrlimit(RLIMIT_FSIZE, &old) != 0) {
		return false;
	}
	old.rlim_cur = previous;
	return setrlimit(RLIMIT_FSIZE, &old) == 0;
}

void JournalTest(const std::string &dir) {
	const auto path = dir + "/journal.db";
	Check(CopyFile(dir + "/basic.db", path), "journal: copy");
	std::vector<unsigned char> journal(64 + 4096, 0x5A);
	std::memcpy(journal.data(), "AYUJRN02", 8);
	Check(WriteRawFile(path + "-journal", journal), "journal: write a forged journal");
	Check(CountIs(path, 1, 120), "journal without a valid MAC is ignored");
	std::filesystem::remove(path + "-journal");
}

void CrashTest(const std::string &dir) {
	const auto path = dir + "/crash.db";
	Check(CopyFile(dir + "/basic.db", path), "crash: copy");
	auto db = Open(path, 1, false);
	if (!db) {
		Check(false, "crash: open");
		return;
	}
	Exec(db, "PRAGMA cache_size = 2");
	auto ok = Exec(db, "BEGIN");
	sqlite3_stmt *statement = nullptr;
	if (ok) {
		ok = sqlite3_prepare_v2(
			db,
			"INSERT INTO t(payload) VALUES (zeroblob(2000))",
			-1,
			&statement,
			nullptr) == SQLITE_OK;
	}
	for (auto i = 0; ok && i != 200; ++i) {
		ok = sqlite3_step(statement) == SQLITE_DONE
			&& sqlite3_reset(statement) == SQLITE_OK;
	}
	sqlite3_finalize(statement);
	Check(ok, "crash: write an uncommitted transaction");
	const auto journal = path + "-journal";
	const auto snapshot = dir + "/crash-copy.db";
	Check(std::filesystem::exists(journal), "crash: hot journal exists");
	Check(CopyFile(path, snapshot), "crash: copy the main file");
	Check(CopyFile(journal, snapshot + "-journal"), "crash: copy the hot journal");
	sqlite3_close(db);

	{
		std::ifstream file(snapshot + "-journal", std::ios::binary);
		auto header = std::array<unsigned char, 64>();
		file.read(reinterpret_cast<char*>(header.data()), header.size());
		const auto mac = std::any_of(
			header.begin() + 24,
			header.begin() + 56,
			[](unsigned char value) { return value != 0; });
		Check(mac, "crash: hot journal carries a MAC");
	}
	Check(!SameContent(dir + "/basic.db", snapshot),
		"crash: main file contains uncommitted pages");
	Check(CountIs(snapshot, 1, 120), "crash: hot journal rolls the transaction back");
}

void BenchSync(const std::string &dir) {
	for (const auto mode : { "NORMAL", "FULL" }) {
		const auto path = dir + "/bench-" + mode + ".db";
		std::filesystem::remove(path);
		std::filesystem::remove(path + "-journal");
		auto db = Open(path, 1, true);
		if (!db) {
			Check(false, std::string("bench: open ") + mode);
			continue;
		}
		Exec(db, std::string("PRAGMA synchronous = ") + mode);
		const auto effective = Scalar(db, "PRAGMA synchronous");
		auto ok = Exec(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, payload BLOB)");
		const auto start = std::chrono::steady_clock::now();
		for (auto batch = 0; ok && batch != 1000; ++batch) {
			ok = Exec(db, "BEGIN");
			for (auto row = 0; ok && row != 10; ++row) {
				ok = Exec(db, "INSERT INTO t(payload) VALUES (zeroblob(512))");
			}
			ok = ok && Exec(db, "COMMIT");
		}
		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - start).count();
		sqlite3_close(db);
		Check(ok, std::string("bench: insert with synchronous=") + mode);
		std::cout << "bench: synchronous=" << mode << " (" << effective
			<< ") 1000 commits: " << elapsed << " ms\n";
	}
}

void EnospcTest(const std::string &dir) {	const auto path = dir + "/enospc.db";
	Check(CopyFile(dir + "/basic.db", path), "enospc: copy");
	auto db = Open(path, 1, false);
	if (!db) {
		Check(false, "enospc: open");
		return;
	}
	Check(Exec(db, "BEGIN"), "enospc: begin");
	std::signal(SIGXFSZ, SIG_IGN);
	auto previous = rlim_t();
	const auto limited = SetFileSizeLimit(4096, &previous);
	Check(limited, "enospc: apply a 4 KiB file size limit");
	auto failed = !Exec(db, "INSERT INTO t(payload) SELECT zeroblob(2000) FROM t");
	const auto restored = RestoreFileSizeLimit(previous);
	Check(restored, "enospc: restore the file size limit");
	Exec(db, "ROLLBACK");
	sqlite3_close(db);
	Check(failed, "enospc: the transaction reports an error");
	Check(CountIs(path, 1, 120), "enospc: committed data is still readable");
}

int ReadLogical(const std::string &path, sqlite3_int64 offset,
	unsigned char *buffer, int size) {
	auto *vfs = sqlite3_vfs_find("freshenc");
	if (!vfs) {
		return SQLITE_NOTFOUND;
	}
	auto storage = std::vector<unsigned char>(std::size_t(vfs->szOsFile));
	auto *file = reinterpret_cast<sqlite3_file*>(storage.data());
	auto flags = 0;
	auto rc = vfs->xOpen(
		vfs,
		path.c_str(),
		file,
		SQLITE_OPEN_READWRITE | SQLITE_OPEN_MAIN_DB,
		&flags);
	if (rc == SQLITE_OK) {
		rc = file->pMethods->xRead(file, buffer, size, offset);
		file->pMethods->xClose(file);
	}
	return rc;
}

bool RunWriteFault(const std::string &name, const std::string &path,
	const std::function<void()> &arm, const std::function<void()> &disarm) {
	auto db = Open(path, 1, false);
	if (!db) {
		Check(false, name + ": open");
		return false;
	}
	const auto before = Scalar(db, "SELECT count(*) FROM t");
	arm();
	auto failed = !Exec(db, "BEGIN");
	if (!failed) {
		failed = !Exec(db, "INSERT INTO t(payload) VALUES (zeroblob(2000))");
	}
	if (!failed) {
		failed = !Exec(db, "COMMIT");
	}
	disarm();
	Exec(db, "ROLLBACK");
	sqlite3_close(db);
	Check(failed, name + ": write reports an error");
	const auto ok = CountIs(path, 1, std::stoi(before));
	Check(ok, name + ": previous data is still readable");
	return failed && ok;
}

bool RunReadFault(const std::string &name, const std::string &path,
	const std::function<void()> &arm, const std::function<void()> &disarm) {
	auto db = Open(path, 1, false);
	if (!db) {
		Check(false, name + ": open");
		return false;
	}
	arm();
	std::string error;
	const auto failed = !Exec(db, "SELECT payload FROM t LIMIT 1", &error);
	disarm();
	sqlite3_close(db);
	Check(failed, name + ": read reports an error");
	const auto ok = CountIs(path, 1, 120);
	Check(ok, name + ": data is readable after the fault");
	return failed && ok;
}

void ZeroPageTest(const std::string &dir, const std::string &expect) {
	const auto path = dir + "/zero.db";
	Check(CopyFile(dir + "/basic.db", path), "zero-page: copy");
	const auto pageNo = sqlite3_int64(2);
	const auto physical = std::streamoff(4096 + pageNo * 4096);
	Check(WriteZeros(path, physical, 4096), "zero-page: erase one physical page");

	auto key = MakeKey(1);
	const auto registered = FreshEncryptedVfs::Register(
		key.data(), key.size(), path.c_str());
	Check(registered, "zero-page: register VFS");
	if (!registered) {
		return;
	}
	auto buffer = std::vector<unsigned char>(4096, 0xAA);
	const auto rc = ReadLogical(path, pageNo * 4096, buffer.data(), 4096);
	if (expect == "ok") {
		Check(rc == SQLITE_OK, "zero-page: old VFS accepts the erased page");
	} else {
		Check(rc == SQLITE_CORRUPT, "zero-page: erased page is rejected as corrupt");
	}
}

void RunAll(const std::string &dir) {
	const auto basic = dir + "/basic.db";
	Check(CreateProfile(basic), "create multi-page profile");
	Check(CountIs(basic, 1, 120), "reopen and verify all rows");
	{
		std::ifstream file(basic, std::ios::binary);
		char magic[8] = {};
		file.read(magic, sizeof(magic));
		Check(std::memcmp(magic, "AYUENC01", 8) == 0, "main file has AYUENC01 header");
		Check(std::filesystem::file_size(basic) > 4096 + 4 * 4096,
			"profile spans several pages");
	}

	const auto wrongKey = dir + "/wrong-key.db";
	Check(CopyFile(basic, wrongKey), "wrong-key: copy");
	{
		auto key = MakeKey(2);
		const auto registered = FreshEncryptedVfs::Register(
			key.data(), key.size(), wrongKey.c_str());
		Check(registered, "wrong-key: register VFS");
		if (!registered) {
			return;
		}
		sqlite3 *db = nullptr;
		auto rc = sqlite3_open_v2(
			wrongKey.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_MAIN_DB,
			nullptr);
		if (rc == SQLITE_OK) {
			rc = sqlite3_exec(db, "SELECT count(*) FROM t", nullptr, nullptr, nullptr);
		}
		sqlite3_close(db);
		Check(rc != SQLITE_OK, "wrong key is refused");
	}

	const auto bitflip = dir + "/bitflip.db";
	Check(CopyFile(basic, bitflip), "bitflip: copy");
	Check(FlipByte(bitflip, 4096 + 2 * 4096 + 100), "bitflip: flip ciphertext byte");
	{
		auto db = Open(bitflip, 1, false);
		auto failed = !db;
		if (db) {
			failed = !Exec(db, "PRAGMA integrity_check");
			sqlite3_close(db);
		}
		Check(failed, "bitflip is detected");
	}

	const auto truncated = dir + "/truncated.db";
	Check(CopyFile(basic, truncated), "truncated: copy");
	Check(TruncateFile(truncated, 4096 + 4096 + 100), "truncated: cut a page");
	{
		auto db = Open(truncated, 1, false);
		auto failed = !db;
		if (db) {
			failed = !Exec(db, "SELECT count(*) FROM t");
			sqlite3_close(db);
		}
		Check(failed, "truncated page is detected");
	}

	const auto shortHeader = dir + "/short-header.db";
	Check(CopyFile(basic, shortHeader), "short-header: copy");
	Check(TruncateFile(shortHeader, 40), "short-header: cut the header");
	{
		auto db = Open(shortHeader, 1, false);
		Check(!db, "short header is refused");
		if (db) {
			sqlite3_close(db);
		}
	}

	const auto partialPage = dir + "/partial-page.db";
	Check(CopyFile(basic, partialPage), "partial-page: copy");
	Check(TruncateFile(partialPage, 5000), "partial-page: cut inside the first page");
	{
		auto db = Open(partialPage, 1, false);
		Check(!db, "header without a whole first page is refused");
		if (db) {
			sqlite3_close(db);
		}
	}

	const auto badHeader = dir + "/bad-header.db";
	Check(CopyFile(basic, badHeader), "bad-header: copy");
	Check(FlipByte(badHeader, 40), "bad-header: flip the key check");
	{
		auto db = Open(badHeader, 1, false);
		Check(!db, "bad key check is refused");
		if (db) {
			sqlite3_close(db);
		}
	}

	ZeroPageTest(dir, "corrupt");

	const auto rngNew = dir + "/rng-new.db";
	{
		RandCalls = 0;
		RandFailAt = 0;
		const auto db = Open(rngNew, 1, true);
		Check(!db, "RNG failure aborts creation of a new database");
		if (db) {
			sqlite3_close(db);
		}
		RandFailAt = -1;
		auto retry = Open(rngNew, 1, true);
		Check(retry != nullptr, "database is created after the RNG recovers");
		if (retry) {
			Check(QueryOk(retry, "CREATE TABLE t(x INTEGER)"),
				"new database is usable after the retry");
			sqlite3_close(retry);
		}
	}

	const auto rngWrite = dir + "/rng-write.db";
	Check(CopyFile(basic, rngWrite), "rng-write: copy");
	RunWriteFault(
		"RNG nonce failure",
		rngWrite,
		[] { RandCalls = 0; RandFailAt = 0; },
		[] { RandFailAt = -1; });

	const auto evpWrite = dir + "/evp-write.db";
	Check(CopyFile(basic, evpWrite), "evp-write: copy");
	RunWriteFault(
		"EVP CTR write failure",
		evpWrite,
		[] { EncryptCalls = 0; EncryptFailAt = 0; },
		[] { EncryptFailAt = -1; });

	const auto evpRead = dir + "/evp-read.db";
	Check(CopyFile(basic, evpRead), "evp-read: copy");
	RunReadFault(
		"EVP GCM read failure",
		evpRead,
		[] { DecryptCalls = 0; DecryptFailAt = 0; },
		[] { DecryptFailAt = -1; });

	const auto hmacWrite = dir + "/hmac-write.db";
	Check(CopyFile(basic, hmacWrite), "hmac-write: copy");
	RunWriteFault(
		"HMAC failure",
		hmacWrite,
		[] { HmacCalls = 0; HmacFailAt = 0; },
		[] { HmacFailAt = -1; });

	const auto hmacOpen = dir + "/hmac-open.db";
	Check(CopyFile(basic, hmacOpen), "hmac-open: copy");
	{
		HmacCalls = 0;
		HmacFailAt = 0;
		auto db = Open(hmacOpen, 1, false);
		Check(!db, "HMAC failure aborts opening the database");
		if (db) {
			sqlite3_close(db);
		}
		HmacFailAt = -1;
	}

	JournalTest(dir);
	CrashTest(dir);
	EnospcTest(dir);
}

} // namespace

extern "C" int TestRAND_bytes(unsigned char *buffer, int size) {
	if (ShouldFail(RandFailAt, RandCalls)) {
		std::memset(buffer, 0, size_t(size));
		return 0;
	}
	return RAND_bytes(buffer, size);
}

extern "C" unsigned char *TestHMAC(
		const EVP_MD *digest,
		const void *key,
		int keyLength,
		const unsigned char *data,
		size_t dataLength,
		unsigned char *result,
		unsigned int *resultLength) {
	if (ShouldFail(HmacFailAt, HmacCalls)) {
		return nullptr;
	}
	return HMAC(digest, key, keyLength, data, dataLength, result, resultLength);
}

extern "C" int TestEVP_EncryptUpdate(
		EVP_CIPHER_CTX *context,
		unsigned char *out,
		int *outLength,
		const unsigned char *in,
		int inLength) {
	if (ShouldFail(EncryptFailAt, EncryptCalls)) {
		return 0;
	}
	return EVP_EncryptUpdate(context, out, outLength, in, inLength);
}

extern "C" int TestEVP_DecryptUpdate(
		EVP_CIPHER_CTX *context,
		unsigned char *out,
		int *outLength,
		const unsigned char *in,
		int inLength) {
	if (ShouldFail(DecryptFailAt, DecryptCalls)) {
		return 0;
	}
	return EVP_DecryptUpdate(context, out, outLength, in, inLength);
}

int main(int argc, char **argv) {
	auto dir = std::string();
	auto zeroOnly = false;
	auto bench = false;
	auto zeroExpect = std::string("corrupt");
	for (auto i = 1; i < argc; ++i) {
		const auto arg = std::string(argv[i]);
		if (arg == "--dir" && i + 1 < argc) {
			dir = argv[++i];
		} else if (arg == "--zero-only") {
			zeroOnly = true;
		} else if (arg == "--bench") {
			bench = true;
		} else if (arg == "--zero-expect" && i + 1 < argc) {
			zeroExpect = argv[++i];
		}
	}
	if (dir.empty()) {
		auto pattern = (std::filesystem::temp_directory_path()
			/ "freshgram-vfs-XXXXXX").string();
		if (!mkdtemp(pattern.data())) {
			std::cerr << "cannot create a temporary directory\n";
			return 2;
		}
		dir = pattern;
	}
	std::filesystem::create_directories(dir);

	if (zeroOnly) {
		ZeroPageTest(dir, zeroExpect);
	} else if (bench) {
		BenchSync(dir);
	} else {
		RunAll(dir);
	}

	std::cout << (Failures ? "FAILURES: " : "ALL OK: ") << Failures << "\n";
	std::cout << "artifacts: " << dir << "\n";
	return Failures ? 1 : 0;
}
