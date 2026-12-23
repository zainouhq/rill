qt_add_library(rillreader STATIC
    AddressGuard.h AddressGuard.cpp
    ArticleDocument.h ArticleDocument.cpp
    OfflineImageCache.h OfflineImageCache.cpp
    ReaderExtractor.h ReaderExtractor.cpp
)
target_include_directories(rillreader PUBLIC ${CMAKE_SOURCE_DIR}/src/app)
target_link_libraries(rillreader PUBLIC rillcore rilltheme Qt6::Gui Qt6::Network Qt6::WebEngineCore)

# Attach Readability.js to a target as a Qt resource under :/rill/reader/.
function(rill_add_reader_resources target)
    qt_add_resources(${target} "rill_readability"
        PREFIX "/rill/reader"
        BASE "${CMAKE_SOURCE_DIR}/third_party/readability"
        FILES "${CMAKE_SOURCE_DIR}/third_party/readability/Readability.js")
endfunction()
