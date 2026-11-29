#pragma once

#include <QtCore/QString>

namespace AyuDatabase {

[[nodiscard]] bool exportCompressed(const QString &path, qint64 &rows);

} // namespace AyuDatabase
