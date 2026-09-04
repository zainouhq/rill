add_subdirectory(reader)

qt_add_library(rillapp STATIC AppController.h AppController.cpp Settings.h Settings.cpp SingleInstance.h SingleInstance.cpp)
target_include_directories(rillapp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rillapp PUBLIC rillcore rilltheme rillreader Qt6::Gui Qt6::Network)

qt_add_executable(rill main.cpp)
qt_add_qml_module(rill
    URI Rill
    VERSION 1.0
    QML_FILES qml/Main.qml
)
target_link_libraries(rill PRIVATE rillapp rilltheme Qt6::Gui Qt6::Quick Qt6::WebEngineQuick)
rill_add_reader_resources(rill)
