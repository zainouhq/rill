# The Omarchy bar plugin (integrations/omarchy-bar). Its model is plain JavaScript, tested here on every
# platform. The plugin itself runs inside Omarchy's Quickshell: tst_bar_plugin drives its client against
# fixture commands where quickshell is installed, and skips elsewhere.
add_subdirectory(model)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME tst_bar_plugin COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tst_bar_plugin.sh"
             "${CMAKE_SOURCE_DIR}/integrations/omarchy-bar")
    set_tests_properties(tst_bar_plugin PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
    add_test(NAME tst_bar_window COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tst_bar_window.sh"
             "$<TARGET_FILE:rill>" "${CMAKE_SOURCE_DIR}/integrations/omarchy-bar")
    set_tests_properties(tst_bar_window PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 180)
endif()
