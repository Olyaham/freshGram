#pragma once

#include <QtCore/QDir>
#include <QtCore/QFile>

namespace AyuUtils {

// Best-effort owner-only restriction for at-rest files (0600 on POSIX).
inline bool RestrictFile(const QString &path) {
	return QFile::setPermissions(
		path,
		QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

// Best-effort owner-only restriction for directories (0700 on POSIX).
inline bool RestrictDir(const QString &path) {
	return QFile::setPermissions(
		path,
		QFileDevice::ReadOwner
			| QFileDevice::WriteOwner
			| QFileDevice::ExeOwner);
}

// Create and restrict a dedicated app-data directory.
[[nodiscard]] inline bool EnsurePrivateDir(const QString &path) {
	if (!QDir().mkpath(path)) {
		return false;
	}
	return RestrictDir(path) && QDir(path).exists();
}

} // namespace AyuUtils
