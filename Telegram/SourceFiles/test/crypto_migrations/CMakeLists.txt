cmake_minimum_required(VERSION 3.25)
project(freshgram_crypto_migrations LANGUAGES CXX)

enable_testing()
find_package(Qt6 REQUIRED COMPONENTS Core)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(SQLite3 REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
get_filename_component(src_loc "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(ayv1_decoder "${CMAKE_CURRENT_BINARY_DIR}/tdesktop_ayv1_decoder.inc")

execute_process(
    COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/extract_ayv1_decoder.py"
        "${src_loc}"
        "${ayv1_decoder}"
    COMMAND_ERROR_IS_FATAL ANY
)

add_executable(crypto_migration_tests
    migration_tests.cpp
    database_migration_tests.cpp
    "${src_loc}/ayu/secret/secret_crypto.cpp"
    "${src_loc}/ayu/secret/secret_vault.cpp"
    "${src_loc}/ayu/data/fresh_vault.cpp"
    "${src_loc}/ayu/data/fresh_migration_v4.cpp"
    "${src_loc}/ayu/data/fresh_legacy_copy.cpp"
    "${src_loc}/ayu/data/message_rows.cpp"
    "${src_loc}/ayu/features/recognition/transcription_secrets.cpp"
    stubs/storage_file_utilities.cpp
    "${ayv1_decoder}"
)
target_include_directories(crypto_migration_tests PRIVATE
    stubs
    "${src_loc}"
    "${CMAKE_CURRENT_BINARY_DIR}"
)
target_precompile_headers(crypto_migration_tests PRIVATE
    <QtCore/QByteArray>
    <QtCore/QString>
)
target_link_libraries(
    crypto_migration_tests
    PRIVATE
        Qt6::Core
        OpenSSL::Crypto
        SQLite3::SQLite3
)

add_test(NAME crypto_migration_formats COMMAND crypto_migration_tests)
