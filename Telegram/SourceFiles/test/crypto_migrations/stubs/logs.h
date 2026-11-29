#pragma once

#include <QtCore/QString>

#include <utility>

namespace TestRuntime {

template<typename Message>
void Log(const Message &) {
}

} // namespace TestRuntime

namespace base {

template<typename Value>
[[nodiscard]] Value take(Value &value) {
	auto result = std::move(value);
	value = Value();
	return result;
}

} // namespace base

#define LOG(message) TestRuntime::Log(QString message)
