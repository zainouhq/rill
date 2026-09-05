cmake_minimum_required(VERSION 3.25)
project(rill VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(RILL_BUILD_TESTS "Build tests" ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Network Sql Gui Quick QuickControls2 WebEngineCore WebEngineQuick)
if(RILL_BUILD_TESTS)
    find_package(Qt6 6.8 REQUIRED COMPONENTS QuickTest Test)
endif()
qt_standard_project_setup(REQUIRES 6.8)

add_subdirectory(src/core)
add_subdirectory(src/app)
add_subdirectory(data/icons)

if(RILL_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
