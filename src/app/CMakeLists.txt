qt_add_executable(rill main.cpp)
qt_add_qml_module(rill
    URI Rill
    VERSION 1.0
    QML_FILES qml/Main.qml
)
target_link_libraries(rill PRIVATE rillcore Qt6::Gui Qt6::Quick)
