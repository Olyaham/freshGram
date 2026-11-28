cmake_minimum_required(VERSION 3.25)
project(freshgram_bot_webview_shell NONE)

enable_testing()

# The shell page is plain JavaScript served into WebKitGTK, so the tests run
# on the host Node instead of linking a C++ test binary.
find_program(NODE_EXECUTABLE NAMES node nodejs REQUIRED)

get_filename_component(
    shell_loc
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../Resources/bot_webview_shell_html"
    ABSOLUTE
)

foreach(test_name contract page_behavior page_sequence)
    add_test(
        NAME bot_webview_shell_${test_name}
        COMMAND "${NODE_EXECUTABLE}" --test
            "${CMAKE_CURRENT_SOURCE_DIR}/${test_name}.test.mjs"
    )
    set_tests_properties(
        bot_webview_shell_${test_name}
        PROPERTIES
            ENVIRONMENT "FG_SHELL_DIR=${shell_loc}"
            LABELS "js;bot_webview_shell"
    )
endforeach()
