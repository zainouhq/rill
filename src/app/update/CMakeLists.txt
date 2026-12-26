# The signature check, patches and the replacement itself, for the systems whose download updates itself.
set(RILL_UPDATE_URL "https://downloads.zainou.com/rill" CACHE STRING "Where the releases are")
set(RILL_UPDATE_KEY_FILE "${CMAKE_SOURCE_DIR}/data/update-key.pem" CACHE FILEPATH "The public key that signs them")
file(STRINGS "${RILL_UPDATE_KEY_FILE}" key REGEX "^[A-Za-z0-9+/=]+$")

include(FetchContent)
# SOURCE_SUBDIR names no folder, so that neither project's own build file runs.
FetchContent_Declare(zstd URL https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
    URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3 SOURCE_SUBDIR none)
FetchContent_Declare(monocypher URL https://monocypher.org/download/monocypher-4.0.2.tar.gz
    URL_HASH SHA256=38d07179738c0c90677dba3ceb7a7b8496bcfea758ba1a53e803fed30ae0879c SOURCE_SUBDIR none)
FetchContent_MakeAvailable(zstd monocypher)
if(NOT WIN32)   # which has no patches
    file(GLOB zstd_sources ${zstd_SOURCE_DIR}/lib/common/*.c ${zstd_SOURCE_DIR}/lib/compress/*.c ${zstd_SOURCE_DIR}/lib/decompress/*.c)
endif()
add_library(rillupdatedeps STATIC ${zstd_sources}
    ${monocypher_SOURCE_DIR}/src/monocypher.c ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c)
target_compile_definitions(rillupdatedeps PRIVATE ZSTD_DISABLE_ASM)   # one build for both Mac processors
if(MSVC)
    target_compile_options(rillupdatedeps PRIVATE /w)
else()
    target_compile_options(rillupdatedeps PRIVATE -w -O2)
endif()
target_include_directories(rillupdatedeps SYSTEM PUBLIC ${zstd_SOURCE_DIR}/lib
    ${monocypher_SOURCE_DIR}/src ${monocypher_SOURCE_DIR}/src/optional)

qt_add_library(rillupdate STATIC Installer.h Run.h Signature.h Signature.cpp)
if(WIN32)
    target_sources(rillupdate PRIVATE WindowsInstaller.h WindowsInstaller.cpp OpenMark.h)
    add_executable(rill-swap WIN32 swap.cpp OpenMark.h)
    set_target_properties(rill-swap PROPERTIES AUTOMOC OFF MSVC_RUNTIME_LIBRARY MultiThreaded)
    target_link_options(rill-swap PRIVATE /ENTRY:wmainCRTStartup)
    include(GNUInstallDirs)
    install(TARGETS rill-swap DESTINATION ${CMAKE_INSTALL_BINDIR})
elseif(APPLE)
    enable_language(OBJCXX)
    target_sources(rillupdate PRIVATE MacInstaller.cpp MacRunning.h MacRunning.mm Patch.h Patch.cpp)
    target_link_libraries(rillupdate PRIVATE "-framework AppKit")
else()
    target_sources(rillupdate PRIVATE AppImageInstaller.cpp Patch.h Patch.cpp)
endif()
target_link_libraries(rillupdate PUBLIC rillapp PRIVATE rillupdatedeps)
target_include_directories(rillupdate PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(rillupdate INTERFACE RILL_UPDATES RILL_UPDATE_KEY="${key}" RILL_UPDATE_URL="${RILL_UPDATE_URL}")

if(NOT WIN32)
    qt_add_executable(rill-patch patchtool.cpp)
    target_link_libraries(rill-patch PRIVATE rillupdate)
endif()
