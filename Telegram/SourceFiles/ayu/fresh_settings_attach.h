// This file is part of freshGram.
#pragma once

#include <optional>
#include <type_traits>
#include <utility>

namespace FreshSettingsAttach {

class Authorization {
public:
	void invalidate() {
		_mayWrite = false;
	}
	void authorize() {
		_mayWrite = true;
	}
	[[nodiscard]] bool mayWrite() const {
		return _mayWrite;
	}

private:
	bool _mayWrite = false;
};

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

template <typename Prepare, typename Commit>
[[nodiscard]] bool TryAttach(
		Authorization &authorization,
		Prepare &&prepare,
		Commit &&commit) {
	authorization.invalidate();
	auto staged = TryPrepare(std::forward<Prepare>(prepare));
	if (!staged) {
		return false;
	}
	std::forward<Commit>(commit)(std::move(*staged));
	authorization.authorize();
	return true;
}

} // namespace FreshSettingsAttach
