// This file is part of freshGram.
#pragma once

namespace FreshRestore {

template <typename Item>
[[nodiscard]] bool HasRestorableContent(const Item &item) {
	return !item.isEmptyContent();
}

template <typename Item>
[[nodiscard]] bool NeedsEntityRetry(const Item &item, bool hasEntities) {
	return !HasRestorableContent(item) && hasEntities;
}

} // namespace FreshRestore
