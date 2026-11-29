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

set(crypto_migration_sources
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
add_executable(crypto_migration_tests
    migration_tests.cpp
    database_migration_tests.cpp
    ${crypto_migration_sources}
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
        SQLite::SQLite3
)

add_test(NAME crypto_migration_formats COMMAND crypto_migration_tests)

add_executable(freshgram_backup_restore_test
    backup_restore_test.cpp
    "${src_loc}/ayu/data/fresh_database_backup.cpp"
    "${src_loc}/ayu/data/fresh_vault.cpp"
    "${src_loc}/ayu/secret/secret_crypto.cpp"
    "${src_loc}/ayu/secret/secret_vault.cpp"
    stubs/storage_file_utilities.cpp
)
target_include_directories(freshgram_backup_restore_test PRIVATE
    stubs
    "${src_loc}"
    "${CMAKE_CURRENT_BINARY_DIR}"
)
target_precompile_headers(freshgram_backup_restore_test PRIVATE
    <QtCore/QByteArray>
    <QtCore/QString>
    <gsl/gsl>
    <base/basic_types.h>
)
target_compile_options(freshgram_backup_restore_test PRIVATE
    -ffunction-sections
    -fdata-sections
)
target_link_options(freshgram_backup_restore_test PRIVATE
    -Wl,--gc-sections
)
target_link_libraries(
    freshgram_backup_restore_test
    PRIVATE
        Qt6::Core
        OpenSSL::Crypto
        SQLite::SQLite3
)
add_test(
    NAME freshgram_backup_restore_progress
    COMMAND freshgram_backup_restore_test
)

add_executable(freshgram_vfs_concurrency_test
    vfs_concurrency_test.cpp
    "${src_loc}/ayu/data/fresh_encrypted_vfs.cpp"
)
target_include_directories(freshgram_vfs_concurrency_test PRIVATE
    stubs
    "${src_loc}"
)
target_compile_features(freshgram_vfs_concurrency_test PRIVATE cxx_std_20)
target_link_libraries(
    freshgram_vfs_concurrency_test
    PRIVATE
        Qt6::Core
        OpenSSL::Crypto
        SQLite::SQLite3
)
add_test(
    NAME freshgram_encrypted_vfs_concurrency
    COMMAND freshgram_vfs_concurrency_test
)

option(FG_BUILD_FUZZER "Build the production-linked migration libFuzzer target" OFF)
if(FG_BUILD_FUZZER)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "FG_BUILD_FUZZER requires Clang/libFuzzer")
    endif()
    add_executable(freshgram_migration_fuzz
        migration_fuzz.cpp
        ${crypto_migration_sources}
    )
    target_include_directories(freshgram_migration_fuzz PRIVATE
        stubs
        "${src_loc}"
        "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_link_libraries(
        freshgram_migration_fuzz
        PRIVATE
            Qt6::Core
            OpenSSL::Crypto
            SQLite::SQLite3
    )
    target_compile_options(freshgram_migration_fuzz PRIVATE
        -fsanitize=fuzzer-no-link,address,undefined
        -fno-sanitize-recover=all
    )
    target_link_options(freshgram_migration_fuzz PRIVATE
        -fsanitize=fuzzer,address,undefined
        -fno-sanitize-recover=all
    )
endif()
