/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "base/basic_types.h"
#include "data/data_msg_id.h"
#include "storage/storage_sparse_ids_list.h"
#include "test/test_log.h"
#include "test/test_runner.h"

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <vector>

namespace Test {
namespace {

struct SparseIdsRegression {
	Storage::SparseIdsList list;
	bool passed = true;
	QString details;

	void check(bool condition, const QString &what) {
		if (!condition && passed) {
			passed = false;
			details = what;
		}
	}
};

[[nodiscard]] bool HasIds(
		const Storage::SparseIdsListResult &result,
		std::initializer_list<MsgId> expected) {
	return result.messageIds.size() == expected.size()
		&& std::ranges::equal(result.messageIds, expected);
}

[[nodiscard]] bool RegisterSparseIdsRegression(not_null<Runner*> runner) {
	if (qEnvironmentVariableIsEmpty(
			"TDESKTOP_TEST_FRESH_SPARSE_IDS")) {
		return false;
	}
	const auto state = std::make_shared<SparseIdsRegression>();
	runner->onFinish([state] {
		state->list.removeAll();
	});
	runner->add({
		.name = u"FreshGram History SparseIdsList: add, remove, restore and recount"_q,
		.run = [state] {
			const auto allServerIds = MsgRange{ 100, ServerMaxMsgId };
			state->list.addSlice(
				std::vector<MsgId>{ 101, 103, 105 },
				allServerIds,
				3);
			auto snapshot = state->list.snapshot(
				Storage::SparseIdsListQuery(103, 8, 8));
			state->check(
				HasIds(snapshot, { 101, 103, 105 })
					&& snapshot.count == 3,
				u"initial slice did not preserve its IDs/count"_q);

			state->list.addExisting(104, allServerIds, true);
			snapshot = state->list.snapshot(
				Storage::SparseIdsListQuery(103, 8, 8));
			state->check(
				HasIds(snapshot, { 101, 103, 104, 105 })
					&& snapshot.count == 4,
				u"insert did not keep the index ordered or recount once"_q);

			state->list.removeOne(999, true);
			snapshot = state->list.snapshot(
				Storage::SparseIdsListQuery(103, 8, 8));
			state->check(
				HasIds(snapshot, { 101, 103, 104, 105 })
					&& snapshot.count == 4,
				u"unmatched fixture removal changed the index/count"_q);

			state->list.removeOne(103);
			snapshot = state->list.snapshot(
				Storage::SparseIdsListQuery(103, 8, 8));
			state->check(
				HasIds(snapshot, { 101, 104, 105 })
					&& snapshot.count == 3,
				u"delete left a stale ID or failed to decrement count"_q);

			state->list.addExisting(103, allServerIds, true);
			state->list.addExisting(103, allServerIds, true);
			snapshot = state->list.snapshot(
				Storage::SparseIdsListQuery(103, 8, 8));
			state->check(
				HasIds(snapshot, { 101, 103, 104, 105 })
					&& snapshot.count == 4,
				u"restore or duplicate replay broke the index/count"_q);

			const auto filtered = state->list.countAfter(
				102,
				4,
				[](MsgId id) { return (id.bare % 2) != 0; });
			state->check(
				filtered == 2,
				u"filtered recount did not count IDs 103 and 105"_q);

			state->list.invalidateBottom();
			snapshot = state->list.snapshot(
				Storage::SparseIdsListQuery(103, 8, 8));
			state->check(
				HasIds(snapshot, { 101, 103, 104, 105 })
					&& !snapshot.count
					&& !snapshot.skippedAfter,
				u"bottom invalidation left a stale server count/range"_q);
			state->check(
				!state->list.countAfter(
					102,
					4,
					[](MsgId) { return true; }),
				u"recount reported a complete total after bottom invalidation"_q);
		},
		.then = [state] {
			Check(
				state->passed,
				u"production SparseIdsList preserves index membership and "
					"count across insert/delete/restore/invalidation"_q,
				state->details);
		},
	});
	return true;
}

[[maybe_unused]] const auto RegisteredSparseIdsRegression = [] {
	RegisterScenarioProvider(&RegisterSparseIdsRegression);
	return true;
}();

} // namespace
} // namespace Test

#endif // _DEBUG || TDESKTOP_REL