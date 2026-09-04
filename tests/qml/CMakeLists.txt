qt_add_executable(tst_qml main.cpp)
target_link_libraries(tst_qml PRIVATE rillqmlplugin rilltheme Qt6::QuickTest Qt6::Qml Qt6::Quick)
target_compile_definitions(tst_qml PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME tst_qml COMMAND tst_qml -platform offscreen)
