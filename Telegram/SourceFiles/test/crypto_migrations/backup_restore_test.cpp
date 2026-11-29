#include "core/application.h"

#include "ayu/data/fresh_database_backup.h"
#include "ayu/data/fresh_database_state.h"
#include "ayu/data/fresh_vault.h"
#include "ayu/libs/sqlite/sqlite3.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QProcess>
#include <QtCore/QSaveFile>
#include <QtCore/QTemporaryDir>

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

void Require(bool condition, const char *message) {
	if (!condition) {
		throw std::runtime_error(message);
	}
}

void Exec(sqlite3 *db, const char *sql) {
	char *error = nullptr;
	const auto code = sqlite3_exec(db, sql, nullptr, nullptr, &error);
	const auto message = error ? std::string(error) : std::string();
	sqlite3_free(error);
	if (code != SQLITE_OK) {
		throw std::runtime_error(message.empty()
			? sqlite3_errmsg(db)
			: message);
	}
}

[[nodiscard]] QByteArray DatabaseImage(
		int version,
		const char *marker) {
	auto db = static_cast<sqlite3 *>(nullptr);
	Require(sqlite3_open(":memory:", &db) == SQLITE_OK,
		"could not create a synthetic recovery database");
	try {
		Exec(
			db,
			"CREATE TABLE SchemaVersion (id INTEGER PRIMARY KEY, version INTEGER);"
			"CREATE TABLE DeletedMessageV2 (id INTEGER PRIMARY KEY);"
			"CREATE TABLE EditedMessageV2 (id INTEGER PRIMARY KEY);"
			"CREATE TABLE Marker (value TEXT);");
		auto statement = static_cast<sqlite3_stmt *>(nullptr);
		Require(sqlite3_prepare_v2(
			db,
			"INSERT INTO SchemaVersion VALUES (1, ?1)",
			-1,
			&statement,
			nullptr) == SQLITE_OK,
			"could not prepare synthetic recovery metadata");
		Require(sqlite3_bind_int(statement, 1, version) == SQLITE_OK,
			"could not bind synthetic schema version");
		Require(sqlite3_step(statement) == SQLITE_DONE,
			"could not insert synthetic recovery metadata");
		Require(sqlite3_finalize(statement) == SQLITE_OK,
			"could not finalize synthetic recovery metadata");
		Require(sqlite3_prepare_v2(
			db,
			"INSERT INTO Marker VALUES (?1)",
			-1,
			&statement,
			nullptr) == SQLITE_OK,
			"could not prepare synthetic recovery marker");
		Require(sqlite3_bind_text(
			statement,
			1,
			marker,
			-1,
			SQLITE_TRANSIENT) == SQLITE_OK,
			"could not bind synthetic recovery marker");
		Require(sqlite3_step(statement) == SQLITE_DONE,
			"could not insert synthetic recovery marker");
		Require(sqlite3_finalize(statement) == SQLITE_OK,
			"could not finalize synthetic recovery marker");

		auto size = sqlite3_int64();
		const auto data = sqlite3_serialize(db, "main", &size, 0);
		Require(data && size > 0,
			"could not serialize synthetic recovery database");
		const auto result = QByteArray(
			reinterpret_cast<const char*>(data),
			qsizetype(size));
		sqlite3_free(data);
		Require(sqlite3_close(db) == SQLITE_OK,
			"could not close synthetic recovery database");
		return result;
	} catch (...) {
		sqlite3_close(db);
		throw;
	}
}

[[nodiscard]] QByteArray ReadFile(const QString &path) {
	auto file = QFile(path);
	Require(file.open(QIODevice::ReadOnly), "could not read recovery fixture");
	return file.readAll();
}

void WriteSealed(const QString &path, const QByteArray &plain) {
	Require(
		FreshVault::WriteSealedFile(path, plain),
		"could not write synthetic sealed recovery fixture");
}

void SetupVault() {
	TestRuntime::ResetKey();
	FreshVault::SetKey(Core::App().domain().local().localKey());
	Require(FreshVault::HasKey(), "synthetic recovery key was unavailable");
}

struct CurrentDirectory {
	QString previous = QDir::currentPath();

	~CurrentDirectory() {
		QDir::setCurrent(previous);
	}
};

struct Progress {
	QString path;
	struct Record {
		int nextIndex = 0;
		bool pendingRestore = false;
		int pendingBackupIndex = -1;
	};
	std::vector<Record> records;
	int stopAfterWrite = 0;
	int exitAfterWrite = 0;
};

bool RecordProgress(
		int nextIndex,
		bool pendingRestore,
		int pendingBackupIndex,
		void *context) {
	auto &progress = *static_cast<Progress*>(context);
	const auto contents = QByteArray::fromStdString(
		FreshDatabaseState::FormatRecoveryState(
			nextIndex,
			pendingRestore,
			pendingBackupIndex));
	auto file = QSaveFile(progress.path);
	if (contents.isEmpty()
		|| !file.open(QIODevice::WriteOnly)
		|| file.write(contents) != contents.size()
		|| !file.commit()) {
		return false;
	}
	progress.records.push_back({
		.nextIndex = nextIndex,
		.pendingRestore = pendingRestore,
		.pendingBackupIndex = pendingBackupIndex,
	});
	if (progress.exitAfterWrite
		&& int(progress.records.size()) == progress.stopAfterWrite) {
		std::_Exit(progress.exitAfterWrite);
	}
	return int(progress.records.size()) != progress.stopAfterWrite;
}

[[nodiscard]] FreshDatabaseState::RecoveryState ReadProgress(
		const QString &path) {
	const auto contents = ReadFile(path);
	const auto parsed = FreshDatabaseState::ParseRecoveryState(
		std::string_view(contents.constData(), std::size_t(contents.size())));
	Require(bool(parsed), "persisted recovery progress did not parse");
	return *parsed;
}

void RunChild(
		const QString &mode,
		const QString &workingDirectory,
		int expectedExitCode = 0) {
	auto process = QProcess();
	process.setProgram(QCoreApplication::applicationFilePath());
	process.setArguments({ mode });
	process.setWorkingDirectory(workingDirectory);
	process.start();
	Require(process.waitForStarted(5000),
		"recovery subprocess did not start");
	if (!process.waitForFinished(10000)) {
		process.kill();
		process.waitForFinished(5000);
		throw std::runtime_error("recovery subprocess exceeded its timeout");
	}
	const auto output = process.readAllStandardOutput()
		+ process.readAllStandardError();
	if (process.exitStatus() != QProcess::NormalExit
		|| process.exitCode() != expectedExitCode) {
		throw std::runtime_error(
			"recovery subprocess failed: "
			+ output.toStdString());
	}
}

int RunChildMode(const QString &mode) {
	try {
		SetupVault();
		const auto progressPath = QString(
			"./tdata/freshdata.sqlite.recovery_required");
		if (mode == "--reject-newest") {
			auto index = 0;
			auto progress = Progress{
				.path = progressPath,
				.stopAfterWrite = 2,
				.exitAfterWrite = 86,
			};
			static_cast<void>(FreshDatabaseBackup::restore(
				index,
				RecordProgress,
				&progress));
			throw std::runtime_error(
				"crash failpoint after rejected candidate was not reached");
		} else if (mode == "--select-next-and-crash") {
			const auto saved = ReadProgress(progressPath);
			Require(saved.nextBackupIndex == 1 && !saved.pendingRestore,
				"restart did not load durable rejected-backup progress");
			auto index = saved.nextBackupIndex;
			auto progress = Progress{
				.path = progressPath,
				.stopAfterWrite = 2,
				.exitAfterWrite = 87,
			};
			static_cast<void>(FreshDatabaseBackup::restore(
				index,
				RecordProgress,
				&progress));
			throw std::runtime_error(
				"crash failpoint after pending restore marker was not reached");
		} else if (mode == "--retry-invalid-pending") {
			const auto saved = ReadProgress(progressPath);
			const auto verified = FreshDatabaseBackup::verifyRestored();
			Require(
				!FreshDatabaseState::MayResumePendingRestore(
					saved.pendingRestore,
					verified),
				"invalid pending restore was allowed to resume");
			auto index = FreshDatabaseState::RecoveryIndexForRetry(
				saved,
				verified);
			Require(index == 1,
				"invalid pending restore did not select its source candidate");
			auto progress = Progress{ .path = progressPath };
			Require(
				RecordProgress(index, false, -1, &progress),
				"could not durably clear the rejected pending restore");
			Require(
				FreshDatabaseBackup::restore(
					index,
					RecordProgress,
					&progress),
				"restart did not retry the source of an invalid pending restore");
		} else {
			throw std::runtime_error("unknown recovery subprocess mode");
		}
	} catch (const std::exception &error) {
		std::cerr << "FAIL subprocess: " << error.what() << '\n';
		return 1;
	}
	return 0;
}

void TestRejectedBackupProgressAndPendingRestore() {
	auto temporary = QTemporaryDir();
	Require(temporary.isValid(), "could not create recovery fixture directory");
	auto currentDirectory = CurrentDirectory();
	Require(QDir::setCurrent(temporary.path()),
		"could not enter recovery fixture directory");
	SetupVault();
	Require(QDir().mkpath("./tdata/fresh_backups"),
		"could not create synthetic backup directory");

	const auto badBackup = QString(
		"./tdata/fresh_backups/freshdata_20261129_120000_0.enc");
	const auto goodBackup = QString(
		"./tdata/fresh_backups/freshdata_20261129_110000_0.enc");
	const auto restorePath = QString("./tdata/freshdata.enc");
	const auto progressPath = QString(
		"./tdata/freshdata.sqlite.recovery_required");
	const auto badImage = DatabaseImage(99, "newest unsupported schema");
	const auto goodImage = DatabaseImage(4, "known-good backup");
	const auto previousRestore = DatabaseImage(4, "pre-existing restore");
	WriteSealed(badBackup, badImage);
	WriteSealed(goodBackup, goodImage);
	WriteSealed(restorePath, previousRestore);
	const auto badBackupBytes = ReadFile(badBackup);
	const auto goodBackupBytes = ReadFile(goodBackup);

	RunChild("--reject-newest", temporary.path(), 86);
	const auto afterReject = ReadProgress(progressPath);
	Require(
		afterReject.nextBackupIndex == 1 && !afterReject.pendingRestore,
		"rejected backup progress was not durable before child exit");
	Require(ReadFile(badBackup) == badBackupBytes,
		"restore modified the rejected backup source");
	Require(ReadFile(goodBackup) == goodBackupBytes,
		"restore modified the next backup source");
	const auto interruptedRestore = FreshVault::ReadFile(restorePath, true);
	Require(interruptedRestore && *interruptedRestore == previousRestore,
		"interrupted restore replaced the pre-existing restore source");

	RunChild("--select-next-and-crash", temporary.path(), 87);
	const auto pending = ReadProgress(progressPath);
	Require(
		pending.nextBackupIndex == 2
			&& pending.pendingRestore
			&& pending.pendingBackupIndex == 1,
		"selected restore was not durably pending after child exit");
	Require(
		FreshDatabaseState::MayResumePendingRestore(
			pending.pendingRestore,
			FreshDatabaseBackup::verifyRestored()),
		"verified pending restore was not resumable after process restart");
	Require(ReadFile(badBackup) == badBackupBytes,
		"restart modified the rejected backup source");
	Require(ReadFile(goodBackup) == goodBackupBytes,
		"restart modified the selected backup source");

	const auto replaced = QDir("./tdata").entryList(
		QStringList() << "freshdata_replaced_*.enc",
		QDir::Files);
	Require(replaced.size() == 1,
		"previous restore source was not preserved before replacement");
	const auto replacedPlain = FreshVault::ReadFile(
		"./tdata/" + replaced.front(),
		true);
	Require(replacedPlain && *replacedPlain == previousRestore,
		"preserved restore source did not round-trip");
	const auto restoredPlain = FreshVault::ReadFile(restorePath, true);
	Require(restoredPlain && *restoredPlain == goodImage,
		"selected recovery candidate did not round-trip");

	const auto invalidPendingRestore = QByteArray(
		"synthetic invalid pending restore");
	WriteSealed(restorePath, invalidPendingRestore);
	RunChild("--retry-invalid-pending", temporary.path());
	const auto retried = ReadProgress(progressPath);
	Require(
		retried.nextBackupIndex == 2
			&& retried.pendingRestore
			&& retried.pendingBackupIndex == 1,
		"retried source was not marked pending with its own candidate index");
	const auto retriedPlain = FreshVault::ReadFile(restorePath, true);
	Require(retriedPlain && *retriedPlain == goodImage,
		"retry did not recover the original backup bytes");
	const auto replacedAgain = QDir("./tdata").entryList(
		QStringList() << "freshdata_replaced_*.enc",
		QDir::Files);
	Require(replacedAgain.size() == 2,
		"invalid pending restore was not preserved before retry");
	auto foundInvalid = false;
	for (const auto &name : replacedAgain) {
		const auto plain = FreshVault::ReadFile("./tdata/" + name, true);
		foundInvalid |= plain && *plain == invalidPendingRestore;
	}
	Require(foundInvalid,
		"invalid pending restore source was not retained before retry");
}

} // namespace

int main(int argc, char **argv) {
	auto application = QCoreApplication(argc, argv);
	if (argc == 2) {
		return RunChildMode(QString::fromLocal8Bit(argv[1]));
	}
	try {
		TestRejectedBackupProgressAndPendingRestore();
		std::cout << "PASS production backup restore progress survives restart\n";
	} catch (const std::exception &error) {
		std::cerr << "FAIL " << error.what() << '\n';
		return 1;
	}
	return 0;
}
