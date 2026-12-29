add_subdirectory(core)
add_subdirectory(app)
add_subdirectory(qml)
add_subdirectory(integrations/bar)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_subdirectory(integrations/browser)
    add_test(NAME tst_downloads COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/tst_downloads.sh")
    add_test(NAME tst_mirror_bar COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/tst_mirror_bar.sh")
    if(RILL_UPDATES)
        set(release_tool "$<TARGET_FILE:rill-patch>")
    endif()
    find_program(NODE_PROGRAM node)
    if(NODE_PROGRAM)
        add_test(NAME tst_github_release COMMAND "${NODE_PROGRAM}" --test "${CMAKE_CURRENT_SOURCE_DIR}/scripts/tst_github_release.mjs")
    endif()
    add_test(NAME tst_release COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/tst_release.sh" ${release_tool})
endif()

# The RILL-56 Read Later sync prototype: two simulated devices over a synchronized folder and a
# loopback WebDAV server. Research code in Python, run so its evidence stays reproducible.
find_package(Python3 3.9 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    if(WIN32)
        # The folder transport needs POSIX directory fsync. Keep the loopback WebDAV scenarios.
        set(prototype_options --transport webdav)
    endif()
    add_test(NAME tst_readlatersync_prototype
             COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/readlater-sync/run_scenarios.py" ${prototype_options})
    # Pure computation: half a minute on a desktop, over three on the Forgejo runner.
    set_tests_properties(tst_readlatersync_prototype PROPERTIES TIMEOUT 900)
else()
    message(STATUS "Python 3.9 or later not found: tst_readlatersync_prototype (RILL-56 sync prototype) is not registered")
endif()
