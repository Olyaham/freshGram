// This file is part of Telegram Desktop.
#pragma once

namespace HistoryBlockIndices {

template <typename Messages, typename SetIndex>
void SetIndicesFrom(Messages &messages, int first, SetIndex setIndex) {
	const auto size = int(messages.size());
	for (auto index = first; index < size; ++index) {
		setIndex(messages[index], index);
	}
}

} // namespace HistoryBlockIndices
