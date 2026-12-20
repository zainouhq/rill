function(rill_add_test name)
    qt_add_executable(${name} ${name}.cpp ${ARGN})
    target_link_libraries(${name} PRIVATE rillcore Qt6::Test)
    target_compile_definitions(${name} PRIVATE
        RILL_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")
    add_test(NAME ${name} COMMAND ${name})
endfunction()

rill_add_test(tst_version)
rill_add_test(tst_htmltext)
rill_add_test(tst_feedparser)
rill_add_test(tst_opml)
rill_add_test(tst_contentfilter)
rill_add_test(tst_store)
rill_add_test(tst_readlatermerge)
rill_add_test(tst_actionqueue FakeSource.h)
rill_add_test(tst_localsource FakeHttpServer.h FakeHttpServer.cpp)
rill_add_test(tst_feeddiscovery FakeHttpServer.h FakeHttpServer.cpp)
rill_add_test(tst_syncengine FakeHttpServer.h FakeHttpServer.cpp FakeSource.h)
rill_add_test(tst_themeprovider)
target_link_libraries(tst_themeprovider PRIVATE rilltheme)
rill_add_test(tst_models)
rill_add_test(tst_freshrssclient FakeHttpServer.h FakeHttpServer.cpp FakeGReaderServer.h FakeGReaderServer.cpp)
rill_add_test(tst_freshrsssource FakeHttpServer.h FakeHttpServer.cpp FakeGReaderServer.h FakeGReaderServer.cpp)
rill_add_test(tst_minifluxsource FakeHttpServer.cpp FakeMinifluxServer.cpp)

# Not a test: times article paging on a synthetic library with and without the publication-time
# index (RILL-61). Built with the tests so it keeps compiling; run it by hand.
qt_add_executable(bench_articlepaging bench_articlepaging.cpp)
target_link_libraries(bench_articlepaging PRIVATE rillcore)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    qt_add_executable(tst_minifluxkeyring tst_minifluxkeyring.cpp)
    target_link_libraries(tst_minifluxkeyring PRIVATE rillcore)
    add_test(NAME tst_minifluxkeyring COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tst_minifluxkeyring.sh"
             "$<TARGET_FILE:tst_minifluxkeyring>")
    set_tests_properties(tst_minifluxkeyring PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
endif()
