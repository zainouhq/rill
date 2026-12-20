# Save the current browser tab to Read Later (docs/browser.md): an extension for Chromium-based browsers
# and Firefox, and the native messaging host it talks to. Linux only for now.
include(GNUInstallDirs)

# The extension's identity, which every host manifest names: Chromium derives the ID from the public key in
# extension/manifest.json, and Firefox reads browser_specific_settings.gecko.id there.
set(RILL_BROWSER_HOST_NAME org.rill.browser_host)
set(RILL_CHROMIUM_EXTENSION_ID defnchfghchileojeakfgljbkcclmgco)
set(RILL_FIREFOX_EXTENSION_ID save-tab@rill.zainouhq)

qt_add_library(rillbrowserhost STATIC host/NativeHost.h host/NativeHost.cpp)
target_include_directories(rillbrowserhost PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/host)
target_link_libraries(rillbrowserhost PUBLIC Qt6::Core)

# The host finds Rill where it is installed beside it, e.g. /usr/lib/rill/../../bin/rill. The install rule
# keeps the relative folder, so that `cmake --install --prefix` (the AppImage) moves it with the rest.
set(RILL_BROWSER_HOST_DIR ${CMAKE_INSTALL_FULL_LIBEXECDIR}/rill)
file(RELATIVE_PATH _rill_from_host "${RILL_BROWSER_HOST_DIR}" "${CMAKE_INSTALL_FULL_BINDIR}/rill")
qt_add_executable(rill-browser-host host/main.cpp)
target_link_libraries(rill-browser-host PRIVATE rillbrowserhost)
target_compile_definitions(rill-browser-host PRIVATE RILL_RELATIVE_PATH="${_rill_from_host}")
if(RILL_BUNDLE_QT)   # the AppImage: Qt is in usr/lib, two folders up from usr/libexec/rill
    set_target_properties(rill-browser-host PROPERTIES INSTALL_RPATH "$ORIGIN/../../lib")
endif()
install(TARGETS rill-browser-host RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/rill)

# The unpacked extension and the per-user installer, for loading and registering from an installed Rill.
install(DIRECTORY extension/ DESTINATION ${CMAKE_INSTALL_DATADIR}/rill/browser/extension)
install(PROGRAMS host/install.sh DESTINATION ${CMAKE_INSTALL_DATADIR}/rill/browser)

# A distribution package registers the host for every user, as plasma-browser-integration does. These
# folders are fixed by the browsers, whatever the prefix. Brave's system folder is undocumented: Brave users
# run install.sh.
option(RILL_BROWSER_MANIFESTS "Install system-wide browser host manifests (for distribution packages)" OFF)
set(RILL_BROWSER_HOST_PATH "${RILL_BROWSER_HOST_DIR}/rill-browser-host")
configure_file(host/chromium.json.in ${CMAKE_CURRENT_BINARY_DIR}/chromium/${RILL_BROWSER_HOST_NAME}.json @ONLY)
configure_file(host/firefox.json.in ${CMAKE_CURRENT_BINARY_DIR}/firefox/${RILL_BROWSER_HOST_NAME}.json @ONLY)
if(RILL_BROWSER_MANIFESTS)
    foreach(dir /etc/chromium/native-messaging-hosts /etc/opt/chrome/native-messaging-hosts)
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/chromium/${RILL_BROWSER_HOST_NAME}.json DESTINATION ${dir})
    endforeach()
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/firefox/${RILL_BROWSER_HOST_NAME}.json
            DESTINATION /usr/lib/mozilla/native-messaging-hosts)
endif()
