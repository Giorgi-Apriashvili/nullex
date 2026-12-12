include(FetchContent)

FetchContent_Declare(doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.4.11.tar.gz
    URL_HASH SHA256=632ed2c05a7f53fa961381497bf8069093f0d6628c5f26286161fbd32a560186
    SOURCE_SUBDIR header-only-no-cmake)
FetchContent_MakeAvailable(doctest)

add_library(doctest INTERFACE)
add_library(doctest::doctest ALIAS doctest)
target_include_directories(doctest SYSTEM INTERFACE ${doctest_SOURCE_DIR})

add_executable(nullex_tests
    test_main.cpp
    test_core.cpp
    test_crypto_json.cpp
    test_config.cpp
    test_tls.cpp
    test_net.cpp
    test_irc_message.cpp
    test_irc_commands.cpp
    test_log_store.cpp
    test_irc_session.cpp
    test_updater.cpp)

target_link_libraries(nullex_tests PRIVATE nullex_core doctest::doctest)

add_test(NAME nullex_tests COMMAND nullex_tests)
