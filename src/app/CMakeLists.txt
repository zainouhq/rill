add_subdirectory(reader)

qt_add_library(rillapp STATIC
    AppController.h AppController.cpp
    FaviconFetcher.h FaviconFetcher.cpp
    LaunchArgument.h LaunchArgument.cpp
    Settings.h Settings.cpp
    SingleInstance.h SingleInstance.cpp
)
target_include_directories(rillapp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rillapp PUBLIC rillcore rilltheme rillreader Qt6::Gui Qt6::Network)

add_subdirectory(qml)

qt_add_executable(rill main.cpp)
target_link_libraries(rill PRIVATE rillapp rillqmlplugin Qt6::Gui Qt6::Quick Qt6::WebEngineQuick)
rill_add_reader_resources(rill)

include(GNUInstallDirs)
install(TARGETS rill RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
