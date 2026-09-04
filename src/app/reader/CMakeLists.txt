qt_add_library(rillreader STATIC
    ArticleDocument.h ArticleDocument.cpp
    ReaderExtractor.h ReaderExtractor.cpp
)
target_include_directories(rillreader PUBLIC ${CMAKE_SOURCE_DIR}/src/app)
target_link_libraries(rillreader PUBLIC rillcore rilltheme Qt6::Gui Qt6::WebEngineCore)

# Attach the reader scripts to a target as Qt resources under :/rill/reader/.
function(rill_add_reader_resources target)
    qt_add_resources(${target} "rill_readability"
        PREFIX "/rill/reader"
        BASE "${CMAKE_SOURCE_DIR}/third_party/readability"
        FILES "${CMAKE_SOURCE_DIR}/third_party/readability/Readability.js")
    qt_add_resources(${target} "rill_reader_ctl"
        PREFIX "/rill/reader"
        BASE "${CMAKE_SOURCE_DIR}/src/app/reader"
        FILES "${CMAKE_SOURCE_DIR}/src/app/reader/rill-reader.js")
endfunction()
