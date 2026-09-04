qt_add_executable(tst_appcontroller tst_appcontroller.cpp)
target_link_libraries(tst_appcontroller PRIVATE rillapp Qt6::Test)
target_compile_definitions(tst_appcontroller PRIVATE RILL_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")
add_test(NAME tst_appcontroller COMMAND tst_appcontroller)
