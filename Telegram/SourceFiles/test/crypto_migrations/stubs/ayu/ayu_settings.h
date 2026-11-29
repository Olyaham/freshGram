#pragma once

namespace AyuSettings {

struct BackupSettings {
	[[nodiscard]] int backupKeepCount() const {
		return 5;
	}

	[[nodiscard]] int backupIntervalHours() const {
		return 6;
	}
};

[[nodiscard]] inline const BackupSettings &getInstance() {
	static const auto settings = BackupSettings();
	return settings;
}

} // namespace AyuSettings
