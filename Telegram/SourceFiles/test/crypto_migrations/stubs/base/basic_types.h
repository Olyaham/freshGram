#pragma once

#include <QtCore/QString>

#include <cstddef>

[[nodiscard]] inline QString operator""_q(
		const char16_t *data,
		std::size_t size) {
	return QString::fromUtf16(data, qsizetype(size));
}
