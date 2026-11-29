// This file is part of freshGram.
#pragma once

#include <charconv>
#include <optional>
#include <string>
#include <string_view>

namespace FreshDatabaseState {

enum class RecoveryAction {
	DeferUntilRestart,
	RetryFromBackup,
	FailClosed,
};

struct RecoveryState {
	int nextBackupIndex = 0;
	bool pendingRestore = false;
	int pendingBackupIndex = -1;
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

[[nodiscard]] constexpr bool MayResumePendingRestore(
	bool pendingRestore,
	bool restoreVerified) {
	return pendingRestore && restoreVerified;
}

[[nodiscard]] constexpr int RecoveryIndexForRetry(
	const RecoveryState &state,
	bool restoreVerified) {
	return state.pendingRestore && !restoreVerified
		? state.pendingBackupIndex
		: state.nextBackupIndex;
}

[[nodiscard]] constexpr bool MayPublishReady(
		int schemaVersion,
		int latestVersion,
		bool recoveryRequired) {
	return schemaVersion == latestVersion && !recoveryRequired;
}

[[nodiscard]] inline std::optional<RecoveryState> ParseRecoveryState(
		std::string_view contents) {
	constexpr auto kLegacyMarker = std::string_view("recovery required\n");
	constexpr auto kPrefix = std::string_view(
		"recovery required\nnext_backup_index=");
	if (contents == kLegacyMarker) {
		return RecoveryState();
	} else if (!contents.starts_with(kPrefix)) {
		return std::nullopt;
	}
	contents.remove_prefix(kPrefix.size());
	const auto separator = contents.find('\n');
	const auto number = contents.substr(0, separator);
	if (number.empty()) {
		return std::nullopt;
	}
	auto index = 0;
	const auto parsed = std::from_chars(
		number.data(),
		number.data() + number.size(),
		index);
	return parsed.ec == std::errc()
			&& parsed.ptr == number.data() + number.size()
			&& index >= 0
		? [&]() -> std::optional<RecoveryState> {
			auto result = RecoveryState{ .nextBackupIndex = index };
			if (separator == std::string_view::npos) {
				return result;
			}
			contents.remove_prefix(separator + 1);
			if (contents.empty()) {
				return result;
			}
			constexpr auto kPendingPrefix = std::string_view(
				"pending_restore=1\npending_backup_index=");
			constexpr auto kNewline = std::string_view("\n");
			if (!contents.starts_with(kPendingPrefix)
				|| !contents.ends_with(kNewline)) {
				return std::nullopt;
			}
			contents.remove_prefix(kPendingPrefix.size());
			contents.remove_suffix(kNewline.size());
			if (contents.empty()) {
				return std::nullopt;
			}
			auto pendingIndex = 0;
			const auto pendingParsed = std::from_chars(
				contents.data(),
				contents.data() + contents.size(),
				pendingIndex);
			if (pendingParsed.ec != std::errc()
				|| pendingParsed.ptr != contents.data() + contents.size()
				|| pendingIndex < 0
				|| pendingIndex >= index) {
				return std::nullopt;
			}
			result.pendingRestore = true;
			result.pendingBackupIndex = pendingIndex;
			return result;
		}()
		: std::nullopt;
}

[[nodiscard]] inline std::optional<int> ParseRecoveryIndex(
		std::string_view contents) {
	const auto state = ParseRecoveryState(contents);
	return state
		? std::optional<int>(state->nextBackupIndex)
		: std::nullopt;
}

[[nodiscard]] inline std::string FormatRecoveryState(
		int index,
		bool pendingRestore,
		int pendingBackupIndex = -1) {
	return (index < 0
			|| (pendingRestore
				? (pendingBackupIndex < 0 || pendingBackupIndex >= index)
				: pendingBackupIndex != -1))
		? std::string()
		: "recovery required\nnext_backup_index="
			+ std::to_string(index) + "\n"
			+ (pendingRestore
				? "pending_restore=1\npending_backup_index="
					+ std::to_string(pendingBackupIndex) + "\n"
				: "");
}

[[nodiscard]] inline std::string FormatRecoveryIndex(int index) {
	return FormatRecoveryState(index, false);
}

} // namespace FreshDatabaseState
