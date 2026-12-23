qt_add_executable(tst_qml main.cpp ../core/FakeHttpServer.cpp ../core/FakeHttpServer.h ../core/FakeWebDav.cpp ../core/FakeWebDav.h ../core/ReadLaterPeer.h)
rill_add_reader_resources(tst_qml)
target_link_libraries(tst_qml PRIVATE rillqmlplugin rillapp rillreader rilltheme rillcore Qt6::QuickTest Qt6::Qml Qt6::Quick Qt6::WebEngineQuick Qt6::Network)
target_include_directories(tst_qml PRIVATE ${CMAKE_SOURCE_DIR}/src/app ${CMAKE_SOURCE_DIR}/src/core)
target_compile_definitions(tst_qml PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
# Only headless Linux needs offscreen. Let WebEngine use the native desktop on macOS and Windows.
if(APPLE OR WIN32)
    add_test(NAME tst_qml COMMAND tst_qml)
else()
    add_test(NAME tst_qml COMMAND tst_qml -platform offscreen)
endif()
set(webengine_env "QTWEBENGINE_CHROMIUM_FLAGS=--no-sandbox --disable-gpu")
set_tests_properties(tst_qml PROPERTIES LABELS "qml;webengine" ENVIRONMENT "${webengine_env}")

# Run on the caller's isolated desktop, using the same two tests as CTest.
# RILL_CAPTURE_DIR opts into screenshots and the host's actual font resolver.
add_custom_target(check_desktop
    COMMAND "${CMAKE_COMMAND}" -E env "${webengine_env}" "$<TARGET_FILE:tst_qml>"
            DesktopCapture::test_desktopCapture Main::test_desktopReadingRoundTrip
    DEPENDS tst_qml
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    USES_TERMINAL VERBATIM)
