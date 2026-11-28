cmake_minimum_required(VERSION 3.25)
project(freshgram_ayu_migration_tests LANGUAGES CXX)

enable_testing()

find_package(Qt6 REQUIRED COMPONENTS Core)
find_package(SQLite3 REQUIRED)

get_filename_component(
	source_root
	"${CMAKE_CURRENT_SOURCE_DIR}/../../"
	ABSOLUTE
)

add_executable(freshgram_ayu_migration_test
	legacy_envelope_test.cpp
	"${source_root}/ayu/data/fresh_migration_v4.cpp"
	"${source_root}/ayu/data/message_rows.cpp"
)
target_include_directories(freshgram_ayu_migration_test PRIVATE "${source_root}")
target_compile_features(freshgram_ayu_migration_test PRIVATE cxx_std_20)
target_link_libraries(
	freshgram_ayu_migration_test
	PRIVATE
		Qt6::Core
		SQLite3::SQLite3
)

add_test(NAME ayu_migration_legacy_envelopes COMMAND freshgram_ayu_migration_test)

add_executable(
	freshgram_ayu_state_contract_test
	state_contract_test.cpp
)
target_include_directories(
	freshgram_ayu_state_contract_test
	PRIVATE
		"${source_root}"
)
target_compile_features(freshgram_ayu_state_contract_test PRIVATE cxx_std_20)
add_test(
	NAME ayu_state_contracts
	COMMAND freshgram_ayu_state_contract_test
)
