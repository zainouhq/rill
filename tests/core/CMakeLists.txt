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
rill_add_test(tst_store)
rill_add_test(tst_actionqueue FakeSource.h)
