#pragma once

#include <filesystem>
#include <string_view>
#include <system_error>

namespace fgpl::database_internal {

[[nodiscard]] inline bool HasOrphanRecoveryFiles(
		const std::filesystem::path &file,
		std::error_code &error) {
	error.clear();
	if (std::filesystem::exists(file, error) || error) {
		return false;
	}
	auto wal = file;
	wal += "-wal";
	const auto hasWal = std::filesystem::exists(wal, error);
	if (error || hasWal) {
		return hasWal;
	}
	auto shm = file;
	shm += "-shm";
	return std::filesystem::exists(shm, error);
}

template <typename Rename>
[[nodiscard]] bool QuarantineDamagedDatabase(
		const std::filesystem::path &file,
		Rename &&rename,
		std::error_code &error) {
	error.clear();
	auto corrupt = file;
	corrupt += ".corrupt";
	const auto renameNoReplace = [&](
			const std::filesystem::path &from,
			const std::filesystem::path &to) {
		error.clear();
		if (std::filesystem::exists(to, error)) {
			if (!error) {
				error = std::make_error_code(std::errc::file_exists);
			}
			return false;
		} else if (error) {
			return false;
		}
		error.clear();
		rename(from, to, error);
		return !error;
	};
	if (!renameNoReplace(file, corrupt)) {
		return false;
	}
	const auto moveSidecar = [&](std::string_view suffix) {
		auto from = file;
		from += suffix;
		error.clear();
		const auto exists = std::filesystem::exists(from, error);
		if (error || !exists) {
			return !error;
		}
		auto to = corrupt;
		to += suffix;
		return renameNoReplace(from, to);
	};
	return moveSidecar("-wal") && moveSidecar("-shm");
}

} // namespace fgpl::database_internal
