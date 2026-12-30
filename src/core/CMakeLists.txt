qt_add_library(rillcore STATIC
    Version.h Version.cpp
    Log.h Log.cpp
    FilePermissions.h FilePermissions.cpp
    Types.h
    Url.h Url.cpp
    YouTube.h YouTube.cpp
    parse/HtmlText.h parse/HtmlText.cpp
    parse/FeedParser.h parse/FeedParser.cpp
    parse/Opml.h parse/Opml.cpp
    parse/ContentFilter.h parse/ContentFilter.cpp
    store/SearchQuery.h store/SearchQuery.cpp
    store/Schema.h store/Store.h store/Store.cpp store/OpmlImport.cpp store/ReadLaterJournal.cpp
    sources/Source.h sources/LocalSource.h sources/LocalSource.cpp
    sources/SubscriptionBatch.h sources/SubscriptionBatch.cpp
    sources/FeedRequest.h sources/FeedRequest.cpp
    sources/FeedDiscovery.h sources/FeedDiscovery.cpp
    sources/MinifluxClient.h sources/MinifluxClient.cpp
    sources/Keyring.h sources/MinifluxKeyring.h sources/MinifluxKeyring.cpp
    sources/MinifluxSource.h sources/MinifluxSource.cpp
    sources/FreshRssClient.h sources/FreshRssClient.cpp
    sources/FreshRssSource.h sources/FreshRssSource.cpp
    sync/ActionQueue.h sync/ActionQueue.cpp
    sync/SyncEngine.h sync/SyncEngine.cpp
    sync/ReadLaterMerge.h sync/ReadLaterMerge.cpp
    sync/ReadLaterTransport.h sync/WebDavClient.h sync/WebDavClient.cpp
    sync/ReadLaterDevice.h sync/ReadLaterDevice.cpp
    sync/ReadLaterSync.h sync/ReadLaterSync.cpp
    models/FeedTitle.h models/ItemKey.h
    models/SidebarModel.h models/SidebarModel.cpp models/ArticleListModel.h models/ArticleListModel.cpp
    models/AccountsModel.h models/AccountsModel.cpp
)
target_include_directories(rillcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(rillcore PRIVATE RILL_VERSION="${PROJECT_VERSION}")
target_link_libraries(rillcore PUBLIC Qt6::Core Qt6::Network Qt6::Sql Qt6::Concurrent)
if(WIN32)
    target_sources(rillcore PRIVATE WindowsFile.h WindowsUser.h sources/KeyringWindows.cpp)
    target_link_libraries(rillcore PRIVATE advapi32)
else()
    target_sources(rillcore PRIVATE sources/Keyring.cpp)
endif()
if(APPLE)
    target_link_libraries(rillcore PRIVATE "-framework Security" "-framework CoreFoundation" iconv)
elseif(NOT WIN32)
    find_package(Qt6 6.9 REQUIRED COMPONENTS DBus)
    target_link_libraries(rillcore PRIVATE Qt6::DBus)
endif()

qt_add_library(rilltheme STATIC theme/ThemeProvider.h theme/ThemeProvider.cpp)
target_include_directories(rilltheme PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rilltheme PUBLIC rillcore Qt6::Gui)
