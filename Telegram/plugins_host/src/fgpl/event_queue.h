#pragma once

#include "fgpl/cbor.h"

#include <cstddef>
#include <deque>
#include <utility>

namespace fgpl {

struct QueueInsertResult {
	bool accepted = false;
	bool rejected = false;
	size_t evicted = 0;
};

[[nodiscard]] inline QueueInsertResult TryEnqueueEvent(
		std::deque<std::pair<cbor::Value, size_t>> &queue,
		size_t &queuedBytes,
		cbor::Value event,
		size_t size,
		size_t maxEvents,
		size_t maxBytes) {
	if (!maxEvents || !maxBytes || size > maxBytes) {
		return { false, true, 0 };
	}
	auto result = QueueInsertResult();
	const auto overBytes = [&] {
		return (queuedBytes > maxBytes)
			|| (size > maxBytes - queuedBytes);
	};
	while (!queue.empty() && (queue.size() >= maxEvents || overBytes())) {
		const auto oldSize = queue.front().second;
		queuedBytes -= oldSize;
		queue.pop_front();
		++result.evicted;
	}
	if (queue.size() >= maxEvents || overBytes()) {
		result.rejected = true;
		return result;
	}
	queue.emplace_back(std::move(event), size);
	queuedBytes += size;
	result.accepted = true;
	return result;
}

} // namespace fgpl
