cmake_minimum_required(VERSION 3.20)

project(Sonilink
    VERSION 1.1.0
    DESCRIPTION "Sonilink - Accessible Real-Time Audio Streaming VST3 Plugin for REAPER by Troy Torres"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(WIN32)
    add_definitions(-DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_WIN32_WINNT=0x0A00)
endif()

# Options
option(SONILINK_BUILD_TESTS "Build standalone unit/integration tests" ON)
option(SONILINK_SKIP_VST3_VALIDATOR "Skip running VST3 validator automatically post-build" OFF)

# Shared common + networking static library (can be tested independently of VST3 SDK)
add_library(sonilink_core STATIC
    src/net/StreamingServer.cpp
    src/net/StreamingServer.h
    src/net/UpdateChecker.cpp
    src/net/UpdateChecker.h
    src/common/SonilinkIds.h
    src/common/SonilinkProtocol.h
    src/common/LockFreeRingBuffer.h
)

target_include_directories(sonilink_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(WIN32)
    target_link_libraries(sonilink_core PUBLIC
        ws2_32
        bcrypt
        iphlpapi
        winhttp
    )
endif()

# Standalone tests
if(SONILINK_BUILD_TESTS)
    enable_testing()
    add_executable(sonilink_tests
        tests/protocol_test.cpp
    )
    target_link_libraries(sonilink_tests PRIVATE sonilink_core)
    add_test(NAME sonilink_protocol_tests COMMAND sonilink_tests)
endif()

# Steinberg VST3 SDK integration
set(VST3_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/vst3sdk" CACHE PATH "Path to Steinberg VST3 SDK")

if(EXISTS "${VST3_SDK_DIR}/CMakeLists.txt")
    set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
    set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
    set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)

    add_subdirectory("${VST3_SDK_DIR}" "${CMAKE_BINARY_DIR}/vst3sdk" EXCLUDE_FROM_ALL)

    smtg_add_vst3plugin(Sonilink
        src/plugin/SonilinkEntry.cpp
        src/plugin/SonilinkEffect.h
        src/plugin/SonilinkEffect.cpp
        src/plugin/SonilinkView.h
        src/plugin/SonilinkView.cpp
        src/plugin/resource.h
        src/plugin/version.rc
        "${VST3_SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
    )

    smtg_target_configure_version_file(Sonilink)

    target_include_directories(Sonilink PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    target_link_libraries(Sonilink PRIVATE
        sdk
        sonilink_core
        comctl32
        oleacc
        uiautomationcore
        ole32
        oleaut32
        uuid
        user32
        gdi32
        advapi32
        shell32
    )

    smtg_target_set_bundle(Sonilink
        BUNDLE_IDENTIFIER com.sonilink.vst3
        COMPANY_NAME "Sonilink Audio"
    )
else()
    message(WARNING "VST3 SDK not found at ${VST3_SDK_DIR}. Building sonilink_core and tests only.")
endif()
