cmake_minimum_required(VERSION 3.25)
project(rill VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(RILL_BUILD_TESTS "Build tests" ON)

# Release builds (the PKGBUILD's) use LTO where the toolchain supports it.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    include(CheckIPOSupported)
    check_ipo_supported(RESULT RILL_IPO OUTPUT RILL_IPO_ERROR LANGUAGES CXX)
    if(RILL_IPO)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    else()
        message(STATUS "LTO unavailable: ${RILL_IPO_ERROR}")
    endif()
endif()

find_package(Qt6 6.9 REQUIRED COMPONENTS Core Concurrent Network Sql Gui Quick QuickControls2 WebEngineCore WebEngineQuick)
if(WIN32)
    find_package(Qt6 6.9 REQUIRED COMPONENTS Svg)
endif()
if(RILL_BUILD_TESTS)
    find_package(Qt6 6.9 REQUIRED COMPONENTS QuickTest Test)
endif()
qt_standard_project_setup(REQUIRES 6.9)

if(MSVC)
    add_compile_options(/utf-8)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_subdirectory(src/core)
add_subdirectory(src/app)
add_subdirectory(data/icons)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")   # the browser extension's host (docs/browser.md)
    add_subdirectory(integrations/browser)
endif()

# Readability.js is compiled into the binary, so its Apache-2.0 licence ships alongside Rill's (inside
# Rill.app on macOS, see src/app/CMakeLists.txt).
if(NOT APPLE)
    include(GNUInstallDirs)
    install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/rill)
    install(FILES third_party/readability/LICENSE.md DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/rill RENAME Readability-LICENSE.md)
endif()

if(RILL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
