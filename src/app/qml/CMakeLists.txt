set_source_files_properties(Style.qml Icons.qml KeyMap.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(rillqml
    URI Rill
    VERSION 1.0
    STATIC
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Rill
    DEPENDENCIES QtWebEngine
    SOURCES StoryThumbnail.cpp StoryThumbnail.h ArticleImagePolicy.h ButtonKeys.h MacTitleBar.h SvgIcon.h WheelRelay.h WindowReturn.h
    RESOURCES
        icons/star.svg icons/star-outline.svg icons/refresh.svg icons/folder.svg
        icons/folder-open.svg icons/chevron-right.svg icons/chevron-down.svg icons/rss.svg
        icons/inbox.svg icons/bookmark.svg icons/list.svg icons/globe.svg
        icons/check.svg icons/check-circle.svg icons/circle.svg icons/warning.svg icons/reader.svg
        icons/bionic.svg icons/link.svg icons/external.svg icons/search.svg
        icons/settings.svg icons/close.svg icons/plus.svg icons/user.svg
        icons/users.svg icons/trash.svg icons/back.svg icons/clock.svg
        icons/pencil.svg icons/eye-slash.svg icons/tag.svg icons/highlight.svg icons/sidebar.svg
    QML_FILES
        Main.qml AppMenu.qml LibraryErrorWindow.qml Welcome.qml MacToolbar.qml Style.qml DesktopStyle.qml Icons.qml Icon.qml FeedIcon.qml KeyMap.qml ViewSwitch.qml ShortcutsDialog.qml
        FocusInset.qml PanePlace.qml PaneSplitter.qml Scrim.qml Badge.qml Toast.qml
        AccountsPane.qml Sidebar.qml SidebarRow.qml ArticleList.qml ArticleView.qml
        ArticleRow.qml MenuEntry.qml SearchField.qml MarkAllQuestion.qml PullIndicator.qml ArticleToolbar.qml ToolButton.qml
        Dialog.qml AddFeedDialog.qml AddUrlDialog.qml ConfirmDialog.qml TextField.qml EditSubscriptionDialog.qml
        Toggle.qml UpdateBanner.qml SettingRow.qml SettingSegments.qml Picker.qml SettingPicker.qml ReadingPreview.qml SettingsPage.qml Banner.qml OpmlImportDialog.qml AccountDialog.qml HideRuleDialog.qml TagsDialog.qml TagDialog.qml HighlightsDialog.qml ReadLaterSyncDialog.qml ReadLaterSyncSettings.qml WhatsNewDialog.qml
)
target_link_libraries(rillqml PUBLIC rillreader Qt6::Quick Qt6::QuickControls2 Qt6::Svg Qt6::WebEngineQuick)
if(APPLE)
    target_sources(rillqml PRIVATE MacTitleBar.mm)
    target_link_libraries(rillqml PRIVATE "-framework AppKit")
endif()
