#include "ayu/data/fresh_database_state.h"
#include "ayu/data/fresh_restore_content.h"
#include "ayu/fresh_settings_attach.h"
#include "history/history_block_indices.h"

#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

void Require(bool condition, const char *message) {
	if (!condition) {
		throw std::runtime_error(message);
	}
}

struct Settings {
	int ghostMode = 1;
	int shadowBanCount = 2;
	std::string proxy = "old-proxy";
	std::vector<int> proxyList = { 1, 2 };
};

void TestSettingsAttach() {
	auto live = Settings();
	auto authorization = FreshSettingsAttach::Authorization();
	auto prepare = [&](bool injectFailure) {
		auto staged = Settings();
		staged.ghostMode = 9;
		staged.shadowBanCount = 8;
		if (injectFailure) {
			throw std::runtime_error("injected malformed second field");
		}
		staged.proxy = "new-proxy";
		staged.proxyList = { 7, 8 };
		return staged;
	};

	const auto attach = [&](bool injectFailure) {
		return FreshSettingsAttach::TryAttach(
			authorization,
			[&] { return prepare(injectFailure); },
			[&](Settings &&staged) { live = std::move(staged); });
	};
	Require(attach(false), "CFG-02 valid account data should attach");
	Require(authorization.mayWrite(), "CFG-02 successful attach must authorize writes");
	Require(
		live.ghostMode == 9
			&& live.shadowBanCount == 8
			&& live.proxy == "new-proxy"
			&& live.proxyList == std::vector<int>({ 7, 8 }),
		"CFG-02 staged account data was not committed as one update");
	Require(!attach(true), "CFG-01 fault injection should reject re-attach");
	Require(
		!authorization.mayWrite(),
		"CFG-01 failed re-attach retained stale write authorization");
	Require(
		live.ghostMode == 9
			&& live.shadowBanCount == 8
			&& live.proxy == "new-proxy"
			&& live.proxyList == std::vector<int>({ 7, 8 }),
		"CFG-01 failed re-attach partially changed live settings");
	std::cout << "PASS CFG-01/02 attach authorization lifecycle\n";
}

struct FakeRestoredItem {
	bool contentEmpty = false;
	bool hidden = false;

	bool isEmptyContent() const {
		return contentEmpty;
	}

	bool isEmpty() const {
		return hidden || contentEmpty;
	}
};

void TestHistoryRestore() {
	const auto hiddenWithContent = FakeRestoredItem{
		.contentEmpty = false,
		.hidden = true,
	};
	const auto trulyEmpty = FakeRestoredItem{
		.contentEmpty = true,
		.hidden = false,
	};
	Require(
		FreshRestore::HasRestorableContent(hiddenWithContent),
		"HIST-01 hidden message content must remain restorable");
	Require(
		!FreshRestore::NeedsEntityRetry(hiddenWithContent, true),
		"HIST-01 filtering alone must not trigger the empty-content retry");
	Require(
		!FreshRestore::HasRestorableContent(trulyEmpty)
			&& FreshRestore::NeedsEntityRetry(trulyEmpty, true)
			&& !FreshRestore::NeedsEntityRetry(trulyEmpty, false),
		"HIST-01 empty-content retry policy changed");

	// Exercise the exact reindexing helper used after History block insertions
	// and removals, including a middle insertion and a middle removal.
	auto indices = std::vector<int>{ 0, 1, 2, 3 };
	indices.insert(indices.begin() + 1, -1);
	indices[1] = 1;
	HistoryBlockIndices::SetIndicesFrom(
		indices,
		2,
		[](int &value, int index) { value = index; });
	Require(
		indices == std::vector<int>({ 0, 1, 2, 3, 4 }),
		"HIST-02 insertion left stale block indices");
	indices.erase(indices.begin() + 2);
	HistoryBlockIndices::SetIndicesFrom(
		indices,
		2,
		[](int &value, int index) { value = index; });
	Require(
		indices == std::vector<int>({ 0, 1, 2, 3 }),
		"HIST-02 removal left stale block indices");
	std::cout << "PASS HIST-01/02 restore and block-index invariants\n";
}

void TestMigrationGates() {
	Require(
		FreshDatabaseState::ShouldInspectDatabaseSnapshots(false)
			&& !FreshDatabaseState::ShouldInspectDatabaseSnapshots(true),
		"MIG-05 a backup must not block an existing live database");
	Require(
		FreshDatabaseState::AfterCorruption(true, false, false)
			== FreshDatabaseState::RecoveryAction::DeferUntilRestart,
		"MIG-05 an open damaged database must be handled after restart");
	Require(
		FreshDatabaseState::AfterCorruption(false, true, true)
			== FreshDatabaseState::RecoveryAction::RetryFromBackup,
		"MIG-05 a preserved source and verified backup may be retried");
	Require(
		FreshDatabaseState::AfterCorruption(false, true, false)
				== FreshDatabaseState::RecoveryAction::FailClosed
			&& FreshDatabaseState::AfterCorruption(false, false, true)
				== FreshDatabaseState::RecoveryAction::FailClosed,
		"MIG-05 missing backup or failed preservation must stay closed");
	Require(
		!FreshDatabaseState::MayCreateEmptyDatabase(true, false),
		"MIG-05 recovery-required state must not create a blank database");
	Require(
		!FreshDatabaseState::MayCreateEmptyDatabase(false, true),
		"MIG-05 a pending import source must not be replaced by an empty database");
	Require(
		FreshDatabaseState::MayCreateEmptyDatabase(false, false),
		"MIG-05 a genuinely new profile may create its initial database");
	Require(
		FreshDatabaseState::MayResumePendingRestore(true, true)
			&& !FreshDatabaseState::MayResumePendingRestore(true, false)
			&& !FreshDatabaseState::MayResumePendingRestore(false, true),
		"MIG-06 only a durably pending, verified restore may be resumed");
	Require(
		FreshDatabaseState::MayPublishReady(4, 4, false)
			&& !FreshDatabaseState::MayPublishReady(3, 4, false)
			&& !FreshDatabaseState::MayPublishReady(5, 4, false)
			&& !FreshDatabaseState::MayPublishReady(4, 4, true),
		"MIG-05 Ready requires the exact supported version and no recovery marker");
	std::cout << "PASS MIG-05 schema readiness and fail-closed recovery gates\n";
}

void TestRecoveryAttemptProgressFormat() {
	const auto prefix = std::string(
		"recovery required\nnext_backup_index=");
	Require(
		FreshDatabaseState::ParseRecoveryIndex("recovery required\n") == 0,
		"MIG-06 legacy recovery marker did not start at the newest backup");
	Require(
		FreshDatabaseState::ParseRecoveryIndex(prefix + "3\n") == 3
			&& FreshDatabaseState::ParseRecoveryIndex(prefix + "4") == 4,
		"MIG-06 recovery candidate progress did not parse");
	Require(
		!FreshDatabaseState::ParseRecoveryIndex("malformed marker")
			&& !FreshDatabaseState::ParseRecoveryIndex(prefix)
			&& !FreshDatabaseState::ParseRecoveryIndex(prefix + "x")
			&& !FreshDatabaseState::ParseRecoveryIndex(prefix + "-1\n")
			&& !FreshDatabaseState::ParseRecoveryIndex(
				prefix + "999999999999999999999999\n"),
		"MIG-06 malformed or out-of-range recovery progress was accepted");
	Require(
		FreshDatabaseState::FormatRecoveryIndex(7)
			== prefix + "7\n"
			&& FreshDatabaseState::FormatRecoveryIndex(-1).empty(),
		"MIG-06 recovery progress was not written canonically");
	const auto pending = FreshDatabaseState::FormatRecoveryState(7, true, 6);
	const auto parsedPending = FreshDatabaseState::ParseRecoveryState(pending);
	Require(
		pending == prefix + "7\npending_restore=1\npending_backup_index=6\n"
			&& parsedPending
			&& parsedPending->nextBackupIndex == 7
			&& parsedPending->pendingRestore
			&& parsedPending->pendingBackupIndex == 6
			&& FreshDatabaseState::RecoveryIndexForRetry(
				*parsedPending,
				false) == 6
			&& FreshDatabaseState::RecoveryIndexForRetry(
				*parsedPending,
				true) == 7
			&& FreshDatabaseState::FormatRecoveryState(7, false)
				== FreshDatabaseState::FormatRecoveryIndex(7)
			&& !FreshDatabaseState::ParseRecoveryState(
				prefix + "7\npending_restore=0\n")
			&& !FreshDatabaseState::ParseRecoveryState(
				prefix + "7\npending_restore=1\n")
			&& FreshDatabaseState::FormatRecoveryState(7, true, 7).empty(),
		"MIG-06 pending restore state did not round-trip strictly");
	std::cout << "PASS MIG-06 recovery candidate progress is strict and restartable\n";
}

} // namespace

int main() {
	try {
		TestSettingsAttach();
		TestHistoryRestore();
		TestMigrationGates();
		TestRecoveryAttemptProgressFormat();
	} catch (const std::exception &error) {
		std::cerr << "FAIL " << error.what() << '\n';
		return 1;
	}
	return 0;
}
