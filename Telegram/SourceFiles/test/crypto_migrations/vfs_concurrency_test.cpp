#include "ayu/data/fresh_encrypted_vfs.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <QtCore/QTemporaryDir>

#include <array>
#include <atomic>
#include <barrier>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr auto kWorkers = 4;
constexpr auto kWritesPerWorker = 48;

void Require(bool condition, const std::string &message) {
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

[[nodiscard]] sqlite3 *Open(const std::string &path) {
	auto db = static_cast<sqlite3 *>(nullptr);
	const auto flags = SQLITE_OPEN_READWRITE
		| SQLITE_OPEN_CREATE
		| SQLITE_OPEN_FULLMUTEX;
	const auto code = sqlite3_open_v2(path.c_str(), &db, flags, "freshenc");
	if (code != SQLITE_OK) {
		const auto message = db ? sqlite3_errmsg(db) : "no SQLite handle";
		const auto copy = std::string("Could not open encrypted test database: ")
			+ message;
		sqlite3_close(db);
		throw std::runtime_error(copy);
	}
	sqlite3_busy_timeout(db, 5000);
	return db;
}

void Configure(sqlite3 *db) {
	auto reserve = FreshEncryptedVfs::kReserveBytes;
	Require(
		sqlite3_file_control(db, "main", SQLITE_FCNTL_RESERVE_BYTES,
			&reserve) == SQLITE_OK,
		"could not configure encrypted page reserve bytes");
	Exec(db, "PRAGMA page_size = 4096");
	Exec(db, "PRAGMA journal_mode = TRUNCATE");
	Exec(db,
		"CREATE TABLE Writes ("
		"worker INTEGER NOT NULL, sequence INTEGER NOT NULL, "
		"payload TEXT NOT NULL, PRIMARY KEY(worker, sequence))");
}

void Insert(sqlite3 *db, int worker, int sequence) {
	Exec(db, "BEGIN IMMEDIATE");
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	auto code = sqlite3_prepare_v2(
		db,
		"INSERT INTO Writes(worker, sequence, payload) VALUES(?1, ?2, ?3)",
		-1,
		&statement,
		nullptr);
	if (code == SQLITE_OK) {
		code = sqlite3_bind_int(statement, 1, worker);
	}
	if (code == SQLITE_OK) {
		code = sqlite3_bind_int(statement, 2, sequence);
	}
	const auto payload = "synthetic:" + std::to_string(worker)
		+ ":" + std::to_string(sequence);
	if (code == SQLITE_OK) {
		code = sqlite3_bind_text(
			statement,
			3,
			payload.data(),
			int(payload.size()),
			SQLITE_TRANSIENT);
	}
	if (code == SQLITE_OK) {
		code = sqlite3_step(statement);
		if (code == SQLITE_DONE) {
			code = SQLITE_OK;
		}
	}
	const auto finalize = sqlite3_finalize(statement);
	if (code == SQLITE_OK && finalize != SQLITE_OK) {
		code = finalize;
	}
	if (code != SQLITE_OK) {
		sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
		throw std::runtime_error(
			std::string("concurrent VFS insert failed: ")
			+ sqlite3_errmsg(db));
	}
	Exec(db, "COMMIT");
}

void Read(sqlite3 *db) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	auto code = sqlite3_prepare_v2(
		db,
		"SELECT count(*) FROM Writes",
		-1,
		&statement,
		nullptr);
	if (code == SQLITE_OK) {
		code = sqlite3_step(statement);
	}
	if (code == SQLITE_ROW) {
		code = sqlite3_step(statement);
		if (code == SQLITE_DONE) {
			code = SQLITE_OK;
		}
	}
	const auto finalize = sqlite3_finalize(statement);
	if (code == SQLITE_OK && finalize != SQLITE_OK) {
		code = finalize;
	}
	Require(
		code == SQLITE_OK,
		std::string("concurrent VFS read failed: ") + sqlite3_errmsg(db));
}

[[nodiscard]] int Count(sqlite3 *db) {
	auto statement = static_cast<sqlite3_stmt *>(nullptr);
	Require(
		sqlite3_prepare_v2(
			db,
			"SELECT count(*) FROM Writes",
			-1,
			&statement,
			nullptr) == SQLITE_OK,
		"could not prepare final concurrent row count");
	auto code = sqlite3_step(statement);
	const auto count = (code == SQLITE_ROW)
		? sqlite3_column_int(statement, 0)
		: -1;
	if (code == SQLITE_ROW) {
		code = sqlite3_step(statement);
	}
	const auto finalize = sqlite3_finalize(statement);
	Require(
		code == SQLITE_DONE && finalize == SQLITE_OK,
		"could not finish final concurrent row count");
	return count;
}

} // namespace

int main() {
	try {
		auto temporary = QTemporaryDir();
		Require(temporary.isValid(), "could not create VFS stress directory");
		const auto path = (temporary.path() + "/fresh-vfs.sqlite").toStdString();
		auto key = std::array<unsigned char, 32>();
		for (auto i = size_t(); i != key.size(); ++i) {
			key[i] = static_cast<unsigned char>(17 + i);
		}
		Require(
			FreshEncryptedVfs::Register(key.data(), key.size(), path.c_str()),
			"could not register encrypted VFS with synthetic key");
		{
			auto db = Open(path);
			Configure(db);
			sqlite3_close(db);
		}

		auto start = std::barrier(kWorkers + 1);
		auto failure = std::atomic<bool>(false);
		auto failureMutex = std::mutex();
		auto failureMessage = std::string();
		auto workers = std::vector<std::thread>();
		workers.reserve(kWorkers);
		for (auto worker = 0; worker != kWorkers; ++worker) {
			workers.emplace_back([&, worker] {
				auto awaitingStart = true;
				auto db = static_cast<sqlite3 *>(nullptr);
				try {
					db = Open(path);
					start.arrive_and_wait();
					awaitingStart = false;
					for (auto sequence = 0; sequence != kWritesPerWorker; ++sequence) {
						Insert(db, worker, sequence);
						if ((sequence % 3) == 0) {
							Read(db);
						}
						if ((sequence % 8) == 7) {
							sqlite3_close(db);
							db = Open(path);
						}
					}
					sqlite3_close(db);
					db = nullptr;
				} catch (const std::exception &exception) {
					sqlite3_close(db);
					failure.store(true, std::memory_order_relaxed);
					const auto lock = std::lock_guard(failureMutex);
					if (failureMessage.empty()) {
						failureMessage = exception.what();
					}
					if (awaitingStart) {
						start.arrive_and_drop();
					}
				}
			});
		}
		start.arrive_and_wait();
		for (auto &worker : workers) {
			worker.join();
		}
		Require(!failure.load(std::memory_order_relaxed), failureMessage);

		auto db = Open(path);
		Require(
			Count(db) == kWorkers * kWritesPerWorker,
			"concurrent encrypted VFS stress lost rows");
		sqlite3_close(db);
		std::cout
			<< "PASS encrypted VFS concurrent readers, writers, and reopen lifecycle ("
			<< kWorkers * kWritesPerWorker << " commits)\n";
		return 0;
	} catch (const std::exception &exception) {
		std::cerr << "FAIL encrypted VFS concurrency: "
			<< exception.what() << '\n';
		return 1;
	}
}
