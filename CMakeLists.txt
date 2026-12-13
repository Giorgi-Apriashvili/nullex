cmake_minimum_required(VERSION 3.28)

project(nullex
    VERSION 0.5.0
    DESCRIPTION "Modern, high-performance, parallelized IRC client for Windows 11"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    if(WIN32)
        set(CMAKE_INSTALL_PREFIX "$ENV{USERPROFILE}/programs/nullex" CACHE PATH "Install prefix" FORCE)
    else()
        set(CMAKE_INSTALL_PREFIX "$ENV{HOME}/.local" CACHE PATH "Install prefix" FORCE)
    endif()
endif()
file(TO_CMAKE_PATH "${CMAKE_INSTALL_PREFIX}" CMAKE_INSTALL_PREFIX)

if(PROJECT_IS_TOP_LEVEL)
    option(NULLEX_BUILD_TESTS "Build the Nullex unit and integration tests" ON)
else()
    option(NULLEX_BUILD_TESTS "Build the Nullex unit and integration tests" OFF)
endif()

add_library(nullex_core STATIC
    src/core/util.cpp
    src/core/thread_pool.cpp
    src/core/json.cpp
    src/core/crypto.cpp
    src/core/secrets.cpp
    src/core/config.cpp
    src/core/fonts.cpp
    src/net/tls_session.cpp
    src/net/iocp_transport.cpp
    src/irc/message.cpp
    src/irc/format.cpp
    src/irc/isupport.cpp
    src/irc/commands.cpp
    src/irc/log_store.cpp
    src/irc/session.cpp
    src/irc/manager.cpp
    src/update/updater.cpp)
target_include_directories(nullex_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(nullex_core PUBLIC cxx_std_23)
target_compile_definitions(nullex_core PUBLIC
    NULLEX_VERSION="${PROJECT_VERSION}"
    $<$<PLATFORM_ID:Windows>:UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00>)
target_link_libraries(nullex_core PUBLIC
    $<$<PLATFORM_ID:Windows>:advapi32>
    $<$<PLATFORM_ID:Windows>:bcrypt>
    $<$<PLATFORM_ID:Windows>:crypt32>
    $<$<PLATFORM_ID:Windows>:dwrite>
    $<$<PLATFORM_ID:Windows>:secur32>
    $<$<PLATFORM_ID:Windows>:winhttp>
    $<$<PLATFORM_ID:Windows>:ws2_32>
    $<$<PLATFORM_ID:Windows>:shell32>
    $<$<PLATFORM_ID:Windows>:ole32>)

if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(nullex_core PUBLIC /W4 /permissive- /utf-8 /EHsc)
else()
    target_compile_options(nullex_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

if(WIN32)
    include(FetchContent)
    set(NULLEX_WEBVIEW2_VERSION 1.0.4191.47)
    FetchContent_Declare(webview2
        URL https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${NULLEX_WEBVIEW2_VERSION}/microsoft.web.webview2.${NULLEX_WEBVIEW2_VERSION}.nupkg
        URL_HASH SHA256=F492BBF547D0DA329553B6727435B677579B1E9F91CC9E4A1AD029366D5F23D0
        DOWNLOAD_NAME webview2-${NULLEX_WEBVIEW2_VERSION}.zip
        SOURCE_SUBDIR no-cmake-here)
    FetchContent_MakeAvailable(webview2)

    add_library(nullex_gui STATIC
        src/gui/resources.cpp
        src/gui/tray.cpp
        src/gui/webview.cpp
        src/gui/app_host.cpp)
    target_include_directories(nullex_gui SYSTEM PRIVATE "${webview2_SOURCE_DIR}/build/native/include")
    target_link_libraries(nullex_gui PUBLIC nullex_core
        "${webview2_SOURCE_DIR}/build/native/x64/WebView2LoaderStatic.lib"
        dwmapi shlwapi user32 gdi32 ole32 oleaut32 advapi32 version)

    configure_file(cmake/version.rc.in "${CMAKE_BINARY_DIR}/version.rc" @ONLY)

    set(NULLEX_UI_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/index.html"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/app.css"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/app.js"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/logo.svg"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/fonts/GeistMono.woff2"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/fonts/GeistMono-Italic.woff2"
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/geist-mono.txt")

    add_executable(nullex WIN32
        src/gui/main.cpp
        src/gui/nullex.rc)
    target_link_libraries(nullex PRIVATE nullex_gui)
    target_include_directories(nullex PRIVATE "${CMAKE_BINARY_DIR}")
    set_source_files_properties(src/gui/nullex.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/version.rc;${CMAKE_CURRENT_SOURCE_DIR}/src/gui/nullex.ico;${CMAKE_CURRENT_SOURCE_DIR}/src/nullex.manifest;${CMAKE_CURRENT_SOURCE_DIR}/LICENSE;${NULLEX_UI_FILES}")
    target_link_options(nullex PRIVATE /MANIFEST:NO)

    install(TARGETS nullex RUNTIME DESTINATION bin)
    install(FILES LICENSE README.md DESTINATION .)
    install(FILES licenses/geist-mono.txt DESTINATION licenses)

    set(NULLEX_STAGE_DIR "${CMAKE_BINARY_DIR}/stage")
    set(NULLEX_DIST_DIR "${CMAKE_BINARY_DIR}/dist")
    set(NULLEX_ZIP "${NULLEX_DIST_DIR}/nullex-${PROJECT_VERSION}-windows-x64.zip")

    file(TO_NATIVE_PATH "${NULLEX_DIST_DIR}" NULLEX_DIST_DIR_NATIVE)
    file(TO_NATIVE_PATH "${NULLEX_STAGE_DIR}" NULLEX_STAGE_DIR_NATIVE)
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/nullex.ico" NULLEX_ICON_NATIVE)
    configure_file(installer/nullex.iss.in "${CMAKE_BINARY_DIR}/installer/nullex.iss" @ONLY)

    find_program(NULLEX_ISCC NAMES iscc ISCC
        PATHS "C:/Program Files (x86)/Inno Setup 6"
              "$ENV{ProgramFiles}/Inno Setup 6"
              "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
        DOC "Inno Setup compiler (ISCC.exe)")

    set(NULLEX_STAGED
        "${NULLEX_STAGE_DIR}/nullex.exe"
        "${NULLEX_STAGE_DIR}/README.md"
        "${NULLEX_STAGE_DIR}/LICENSE"
        "${NULLEX_STAGE_DIR}/licenses/geist-mono.txt")

    add_custom_command(OUTPUT ${NULLEX_STAGED}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NULLEX_STAGE_DIR}/licenses"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${NULLEX_DIST_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy
            "$<TARGET_FILE:nullex>"
            "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
            "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
            "${NULLEX_STAGE_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_CURRENT_SOURCE_DIR}/licenses/geist-mono.txt"
            "${NULLEX_STAGE_DIR}/licenses"
        DEPENDS nullex "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
                "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
                "${CMAKE_CURRENT_SOURCE_DIR}/licenses/geist-mono.txt"
        COMMENT "Staging Nullex release files"
        VERBATIM)

    add_custom_command(OUTPUT "${NULLEX_ZIP}"
        COMMAND ${CMAKE_COMMAND} -E tar cf "${NULLEX_ZIP}" --format=zip --
            nullex.exe README.md LICENSE licenses/geist-mono.txt
        WORKING_DIRECTORY "${NULLEX_STAGE_DIR}"
        DEPENDS ${NULLEX_STAGED}
        COMMENT "Packing ${NULLEX_ZIP}"
        VERBATIM)

    add_custom_target(dist DEPENDS "${NULLEX_ZIP}")

    if(NULLEX_ISCC)
        add_custom_command(TARGET dist POST_BUILD
            COMMAND "${NULLEX_ISCC}" /Q "${CMAKE_BINARY_DIR}/installer/nullex.iss"
            COMMENT "Building Inno Setup installer into ${NULLEX_DIST_DIR}"
            VERBATIM)
    else()
        add_custom_command(TARGET dist POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E echo
                "dist: Inno Setup (ISCC.exe) not found; portable zip written to ${NULLEX_DIST_DIR}"
            VERBATIM)
    endif()
endif()

if(NULLEX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
