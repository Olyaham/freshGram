#pragma once

#include <QtCore/QString>

namespace TestRuntime {

template<typename Message>
void Log(const Message &) {
}

} // namespace TestRuntime

#define LOG(message) TestRuntime::Log(QString message)
