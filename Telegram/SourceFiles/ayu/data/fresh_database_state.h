// This file is part of freshGram.
#pragma once

namespace FreshDatabaseState {

enum class RecoveryAction {
	DeferUntilRestart,
	RetryFromBackup,
	FailClosed,
};

[[nodiscard]] constexpr bool ShouldInspectDatabaseSnapshots(
		bool liveDatabaseExists) {
	return !liveDatabaseExists;
}

[[nodiscard]] constexpr RecoveryAction AfterCorruption(
		bool databaseOpen,
		bool currentFilesPreserved,
		bool verifiedBackupAvailable) {
	if (databaseOpen) {
		return RecoveryAction::DeferUntilRestart;
	} else if (currentFilesPreserved && verifiedBackupAvailable) {
		return RecoveryAction::RetryFromBackup;
	}
	return RecoveryAction::FailClosed;
}

[[nodiscard]] constexpr bool MayCreateEmptyDatabase(
		bool recoveryRequired,
		bool hasImportSource) {
	return !recoveryRequired && !hasImportSource;
}

[[nodiscard]] constexpr bool MayPublishReady(
		int schemaVersion,
		int latestVersion,
		bool recoveryRequired) {
	return schemaVersion == latestVersion && !recoveryRequired;
}

} // namespace FreshDatabaseState
