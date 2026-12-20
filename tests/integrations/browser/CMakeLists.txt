# Saving a browser tab (integrations/browser, docs/browser.md). tst_browserhost runs the host against a fake
# Rill and tst_browser_install runs install.sh and the AppImage's entry point in a throwaway home.
qt_add_executable(tst_browserhost tst_browserhost.cpp)
target_link_libraries(tst_browserhost PRIVATE rillbrowserhost Qt6::Test)
target_compile_definitions(tst_browserhost PRIVATE RILL_BROWSER_HOST="$<TARGET_FILE:rill-browser-host>"
                                                   FAKE_RILL="${CMAKE_CURRENT_SOURCE_DIR}/fake-rill")
add_dependencies(tst_browserhost rill-browser-host)
add_test(NAME tst_browserhost COMMAND tst_browserhost)
set_tests_properties(tst_browserhost PROPERTIES TIMEOUT 120)

add_test(NAME tst_browser_install COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tst_browser_install.sh"
         "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}" "$<TARGET_FILE:rill-browser-host>")
set_tests_properties(tst_browser_install PROPERTIES TIMEOUT 120)

