set_source_files_properties(Style.qml Icons.qml KeyMap.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(rillqml
    URI Rill
    VERSION 1.0
    STATIC
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Rill
    DEPENDENCIES QtWebEngine
    SOURCES ArticleImagePolicy.h
    QML_FILES
        Main.qml Style.qml DesktopStyle.qml Icons.qml KeyMap.qml ViewSwitch.qml ShortcutsDialog.qml
        FocusInset.qml PaneSplitter.qml Scrim.qml Badge.qml Toast.qml
        AccountsPane.qml Sidebar.qml SidebarRow.qml ArticleList.qml ArticleView.qml
        ArticleRow.qml MenuEntry.qml SearchField.qml PullIndicator.qml ArticleToolbar.qml ToolButton.qml
        Dialog.qml AddFeedDialog.qml AddUrlDialog.qml ConfirmDialog.qml TextField.qml EditSubscriptionDialog.qml
        Toggle.qml SettingRow.qml SettingsPage.qml Banner.qml OpmlImportDialog.qml FreshRssDialog.qml MinifluxDialog.qml HideRuleDialog.qml TagsDialog.qml TagDialog.qml HighlightsDialog.qml
)
target_link_libraries(rillqml PUBLIC rillreader Qt6::Quick Qt6::QuickControls2 Qt6::WebEngineQuick)
