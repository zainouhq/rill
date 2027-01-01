add_subdirectory(reader)

qt_add_library(rillapp STATIC
    AppController.h AppController.cpp AppControllerCommands.cpp AppControllerMiniflux.cpp AppControllerTags.cpp AppControllerHighlights.cpp
    ReadLaterController.h ReadLaterController.cpp ArrivedPages.h ArrivedPages.cpp
    cli/Service.h cli/Service.cpp
    FaviconFetcher.h FaviconFetcher.cpp
    LaunchArgument.h LaunchArgument.cpp
    Providers.h
    Settings.h Settings.cpp
    LibraryPath.h SingleInstance.h SingleInstance.cpp
    WhatsNew.h WhatsNew.cpp
    Notifier.h Announcements.h Announcements.cpp
    update/Installer.h update/Updater.h update/Updater.cpp
)
qt_add_resources(rillapp changelog PREFIX /rill BASE ${CMAKE_SOURCE_DIR} FILES ${CMAKE_SOURCE_DIR}/CHANGELOG.md)
if(WIN32)
    target_sources(rillapp PRIVATE SingleInstanceWindows.cpp)
    target_link_libraries(rillapp PRIVATE advapi32)
else()
    target_sources(rillapp PRIVATE SingleInstanceUnix.cpp)
endif()
target_include_directories(rillapp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rillapp PUBLIC rillcore rilltheme rillreader Qt6::Gui Qt6::Network Qt6::Concurrent)

if(APPLE)
    enable_language(OBJCXX)
endif()
if(UNIX AND NOT APPLE)
    find_package(Qt6 6.9 REQUIRED COMPONENTS DBus)
    target_sources(rillapp PRIVATE DBusNotifier.h DBusNotifier.cpp)
    target_link_libraries(rillapp PUBLIC Qt6::DBus)
elseif(APPLE)
    target_sources(rillapp PRIVATE MacNotifier.h MacNotifier.mm)
    target_link_libraries(rillapp PUBLIC "-framework UserNotifications" "-framework AppKit")
else()
    target_sources(rillapp PRIVATE NoNotifier.cpp)
endif()
add_subdirectory(qml)

qt_add_executable(rill main.cpp cli/Commands.cpp cli/Commands.h)
target_link_libraries(rill PRIVATE rillapp rillqmlplugin Qt6::Gui Qt6::Quick Qt6::WebEngineQuick)
if(WIN32)
    target_link_libraries(rill PRIVATE shell32 dwmapi)
    string(REPLACE "." "," RILL_VERSION_NUMBERS ${PROJECT_VERSION})
    configure_file(${CMAKE_SOURCE_DIR}/data/windows/rill.rc.in rill.rc @ONLY)
    target_sources(rill PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/rill.rc ${CMAKE_SOURCE_DIR}/data/windows/rill.manifest)
elseif(APPLE)
    target_sources(rill PRIVATE cli/MacBackground.mm MacMenu.mm)
    target_link_libraries(rill PRIVATE "-framework AppKit")
endif()
rill_add_reader_resources(rill)

# Only for the AppImage, the DMG and the Windows installer. A package manager updates everything else.
option(RILL_UPDATES "Let the AppImage, Rill.app or the installed Windows copy update itself" OFF)
if(RILL_UPDATES)
    enable_language(C)
    add_subdirectory(update)
    target_link_libraries(rill PRIVATE rillupdate)
    FetchContent_GetProperties(zstd)
    FetchContent_GetProperties(monocypher)
    set(_update_licenses ${zstd_SOURCE_DIR}/LICENSE ${monocypher_SOURCE_DIR}/LICENCE.md)
    if(NOT APPLE)
        include(GNUInstallDirs)
        if(WIN32)
            # Unlike other builds for Windows, the download brings Qt's licenses and the C++ runtime.
            install(DIRECTORY ${CMAKE_SOURCE_DIR}/third_party/qt/ DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/qt)
            set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)
            include(InstallRequiredSystemLibraries)
        else()
            install(FILES ${zstd_SOURCE_DIR}/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/zstd)
        endif()
        install(FILES ${monocypher_SOURCE_DIR}/LICENCE.md DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/monocypher RENAME LICENSE)
    endif()
endif()

if(APPLE)
    # A Rill.app bundle: identity, Retina rendering, the icon, and the licences in Resources (there is no
    # /usr/share/licenses to put them in).
    set(_macos ${CMAKE_SOURCE_DIR}/data/macos)
    set(_qt_licenses ${CMAKE_SOURCE_DIR}/third_party/qt/NOTICE.txt
        ${CMAKE_SOURCE_DIR}/third_party/qt/LICENSE-LGPL-3.txt ${CMAKE_SOURCE_DIR}/third_party/qt/LICENSE-GPL-3.txt)
    set(_bundled ${_macos}/rill.icns ${CMAKE_SOURCE_DIR}/LICENSE ${CMAKE_SOURCE_DIR}/third_party/readability/LICENSE.md
        ${CMAKE_SOURCE_DIR}/third_party/openssl/LICENSE.txt ${_qt_licenses} ${_update_licenses})
    target_sources(rill PRIVATE ${_bundled})
    set_source_files_properties(${_macos}/rill.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/LICENSE PROPERTIES MACOSX_PACKAGE_LOCATION Resources/licenses)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/third_party/readability/LICENSE.md
                                PROPERTIES MACOSX_PACKAGE_LOCATION Resources/licenses/Readability)
    set_source_files_properties(${CMAKE_SOURCE_DIR}/third_party/openssl/LICENSE.txt
                                PROPERTIES MACOSX_PACKAGE_LOCATION Resources/licenses/OpenSSL)
    if(RILL_UPDATES)
        set_source_files_properties(${zstd_SOURCE_DIR}/LICENSE PROPERTIES MACOSX_PACKAGE_LOCATION Resources/licenses/zstd)
        set_source_files_properties(${monocypher_SOURCE_DIR}/LICENCE.md PROPERTIES MACOSX_PACKAGE_LOCATION Resources/licenses/Monocypher)
    endif()
    set_source_files_properties(${_qt_licenses} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/licenses/Qt)
    set_target_properties(rill PROPERTIES
        MACOSX_BUNDLE TRUE
        OUTPUT_NAME Rill
        MACOSX_BUNDLE_INFO_PLIST ${_macos}/Info.plist.in
        MACOSX_BUNDLE_GUI_IDENTIFIER org.rill.Rill
        MACOSX_BUNDLE_BUNDLE_NAME Rill
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_COPYRIGHT "Copyright © 2026 Peter Baricic. MIT License."
        MACOSX_BUNDLE_ICON_FILE rill.icns)
endif()

include(GNUInstallDirs)
install(TARGETS rill BUNDLE DESTINATION . RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# Use Qt's native deployment tool for QML imports, plugins and the WebEngine runtime.
# SQLite and SVG are loaded through plugins and need not appear in the executable's imports.
option(RILL_BUNDLE_QT "Deploy the Linux Qt runtime alongside Rill" OFF)
if(WIN32 AND NOT CMAKE_CROSSCOMPILING)
    if(RILL_UPDATES)
        # The runtime would be an installer that needs an administrator, and its files are there already. Rill does not
        # use Qt's translations, which need a tool that the kit of scripts/windows-tools.ps1 lacks.
        set(_download_options --no-compiler-runtime --no-translations)
    endif()
    qt_generate_deploy_qml_app_script(TARGET rill OUTPUT_SCRIPT deploy_script
        DEPLOY_TOOL_OPTIONS --include-plugins qsqlite,qsvg,qsvgicon ${_download_options})
    install(SCRIPT ${deploy_script})
elseif(RILL_BUNDLE_QT)
    set_target_properties(rill PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
    qt_generate_deploy_qml_app_script(TARGET rill OUTPUT_SCRIPT deploy_script
        EXCLUDE_PLUGIN_TYPES sqldrivers qmltooling
        INCLUDE_PLUGINS qsqlite qwayland qxcb qoffscreen)
    install(SCRIPT ${deploy_script})
endif()
