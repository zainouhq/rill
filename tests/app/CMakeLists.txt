qt_add_executable(tst_appcontroller tst_appcontroller.cpp ../core/FakeMinifluxServer.cpp ../core/FakeHttpServer.h ../core/FakeHttpServer.cpp ../core/FakeGReaderServer.h ../core/FakeGReaderServer.cpp ../core/FakeSource.h)
target_link_libraries(tst_appcontroller PRIVATE rillapp Qt6::Test Qt6::Qml)
target_compile_definitions(tst_appcontroller PRIVATE RILL_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures")
add_test(NAME tst_appcontroller COMMAND tst_appcontroller)

qt_add_executable(tst_readlatercontroller tst_readlatercontroller.cpp ../core/ReadLaterPeer.h ../core/FakeKeyring.h ../core/FakeWebDav.h ../core/FakeWebDav.cpp ../core/FakeHttpServer.h ../core/FakeHttpServer.cpp)
target_link_libraries(tst_readlatercontroller PRIVATE rillapp Qt6::Test Qt6::Sql)
add_test(NAME tst_readlatercontroller COMMAND tst_readlatercontroller)

foreach(t tst_settings tst_singleinstance tst_launchargument tst_browserfocus)
    if(WIN32 AND t STREQUAL "tst_singleinstance")
        qt_add_executable(${t} tst_singleinstance_windows.cpp ../OwnerOnlyFile.cpp)
    else()
        qt_add_executable(${t} ${t}.cpp)
    endif()
    target_link_libraries(${t} PRIVATE rillapp Qt6::Test)
    add_test(NAME ${t} COMMAND ${t})
endforeach()
target_sources(tst_settings PRIVATE ../OwnerOnlyFile.cpp)

qt_add_executable(tst_articledocument tst_articledocument.cpp)
target_link_libraries(tst_articledocument PRIVATE rillreader Qt6::Test)
add_test(NAME tst_articledocument COMMAND tst_articledocument)

qt_add_executable(tst_offlineimagecache tst_offlineimagecache.cpp ../core/FakeHttpServer.h ../core/FakeHttpServer.cpp)
target_link_libraries(tst_offlineimagecache PRIVATE rillreader Qt6::Test Qt6::Sql)
add_test(NAME tst_offlineimagecache COMMAND tst_offlineimagecache)

qt_add_executable(tst_readerextractor tst_readerextractor.cpp ../core/FakeHttpServer.h ../core/FakeHttpServer.cpp)
target_link_libraries(tst_readerextractor PRIVATE rillreader Qt6::Test Qt6::WebEngineQuick)
rill_add_reader_resources(tst_readerextractor)
add_test(NAME tst_readerextractor COMMAND tst_readerextractor)
set_tests_properties(tst_readerextractor PROPERTIES LABELS webengine TIMEOUT 120)

qt_add_executable(tst_faviconfetcher tst_faviconfetcher.cpp ../core/FakeHttpServer.h ../core/FakeHttpServer.cpp)
target_link_libraries(tst_faviconfetcher PRIVATE rillapp Qt6::Test)
add_test(NAME tst_faviconfetcher COMMAND tst_faviconfetcher)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_test(NAME tst_cli COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tst_cli.sh"
             "$<TARGET_FILE:rill>" "${CMAKE_SOURCE_DIR}/tests/fixtures/opml/nested.opml")
    set_tests_properties(tst_cli PROPERTIES TIMEOUT 240)
endif()
