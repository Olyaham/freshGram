#include "fgpl/event_queue.h"

#include <cstdio>
#include <limits>

namespace {

using namespace fgpl;

auto failures = 0;

void Check(bool condition, const char *name) {
	if (condition) {
		std::printf("ok: %s\n", name);
	} else {
		std::fprintf(stderr, "failed: %s\n", name);
		++failures;
	}
}

[[nodiscard]] cbor::Value Event(int64_t value) {
	return cbor::Value::FromInt(value);
}

void TestOversizedEventIsRejectedWithoutEviction() {
	auto queue = std::deque<std::pair<cbor::Value, size_t>>();
	auto bytes = size_t(4);
	queue.emplace_back(Event(1), 4);
	const auto result = TryEnqueueEvent(queue, bytes, Event(2), 11, 4, 10);
	Check(!result.accepted && result.rejected && !result.evicted
		&& queue.size() == 1 && bytes == 4,
		"oversized event is rejected without dropping queued work");
}

void TestZeroLimitsRejectEvents() {
	auto queue = std::deque<std::pair<cbor::Value, size_t>>();
	auto bytes = size_t(0);
	const auto noEvents = TryEnqueueEvent(queue, bytes, Event(1), 1, 0, 10);
	const auto noBytes = TryEnqueueEvent(queue, bytes, Event(2), 1, 10, 0);
	Check(noEvents.rejected && noBytes.rejected && queue.empty() && bytes == 0,
		"zero event and byte limits reject queue entries");
}

void TestEvictionKeepsBothBudgets() {
	auto queue = std::deque<std::pair<cbor::Value, size_t>>();
	auto bytes = size_t(0);
	const auto first = TryEnqueueEvent(queue, bytes, Event(1), 4, 2, 8);
	const auto second = TryEnqueueEvent(queue, bytes, Event(2), 4, 2, 8);
	const auto third = TryEnqueueEvent(queue, bytes, Event(3), 5, 2, 8);
	Check(first.accepted && second.accepted && third.accepted
		&& third.evicted == 2 && queue.size() == 1 && bytes == 5
		&& queue.front().first.asInt() == 3,
		"eviction preserves event-count and byte-budget invariants");
}

void TestByteComparisonCannotOverflow() {
	auto queue = std::deque<std::pair<cbor::Value, size_t>>();
	auto bytes = size_t(900);
	queue.emplace_back(Event(1), 900);
	const auto size = std::numeric_limits<size_t>::max() - 500;
	const auto result = TryEnqueueEvent(
		queue,
		bytes,
		Event(2),
		size,
		2,
		std::numeric_limits<size_t>::max());
	Check(result.accepted && result.evicted == 1
		&& queue.size() == 1 && bytes == size,
		"byte budget uses subtraction-safe overflow checks");
}

} // namespace

int main() {
	TestOversizedEventIsRejectedWithoutEviction();
	TestZeroLimitsRejectEvents();
	TestEvictionKeepsBothBudgets();
	TestByteComparisonCannotOverflow();
	std::printf("QUEUE RESULT: %d\n", failures);
	return failures ? 1 : 0;
}
