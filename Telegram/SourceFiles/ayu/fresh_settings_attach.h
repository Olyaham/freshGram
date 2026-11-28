// This file is part of freshGram.
#pragma once

#include <optional>
#include <type_traits>
#include <utility>

namespace FreshSettingsAttach {

// Build replacement state off to the side. The caller commits it only after
// every value has been deserialized successfully.
template <typename Prepare>
[[nodiscard]] auto TryPrepare(Prepare &&prepare)
		-> std::optional<std::invoke_result_t<Prepare>> {
	using Result = std::invoke_result_t<Prepare>;
	static_assert(!std::is_void_v<Result>);
	static_assert(!std::is_reference_v<Result>);
	try {
		return std::optional<Result>(std::forward<Prepare>(prepare)());
	} catch (...) {
		return std::nullopt;
	}
}

} // namespace FreshSettingsAttach
