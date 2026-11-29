// This file is part of freshGram.
#pragma once

#include <exception>

namespace FreshMigrationStep {

template <
	typename Begin,
	typename Apply,
	typename SaveVersion,
	typename Commit,
	typename Rollback,
	typename Preserve>
void Run(
		Begin &&begin,
		Apply &&apply,
		SaveVersion &&saveVersion,
		Commit &&commit,
		Rollback &&rollback,
		Preserve &&preserve) {
	try {
		begin();
		apply();
		saveVersion();
		commit();
	} catch (...) {
		const auto failure = std::current_exception();
		try {
			rollback();
		} catch (...) {
		}
		try {
			preserve();
		} catch (...) {
		}
		std::rethrow_exception(failure);
	}
}

} // namespace FreshMigrationStep
