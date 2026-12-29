cmake_minimum_required(VERSION 3.24)
project(taw VERSION 0.3.0 LANGUAGES C CXX)

# "beta.1" while betas of this version go out, "" for the release itself (docs/releasing.md).
set(TAW_PRERELEASE "beta.1")
set(TAW_FULL_VERSION ${PROJECT_VERSION})

if (TAW_PRERELEASE)
    string(APPEND TAW_FULL_VERSION "-${TAW_PRERELEASE}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)

FetchContent_Declare(juce
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG        9.0.3
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(juce)

# Steinberg ASIO SDK, used under its GPLv3 option (compatible with taw's AGPLv3).
if (WIN32)
    FetchContent_Declare(asiosdk
        URL      https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.4_2025-10-15.zip
        URL_HASH SHA256=D5EBF0C20DD2C5F43771FD0C1418F4B361BF52434EE670097CFA6B3A335E2ECA)
    FetchContent_MakeAvailable(asiosdk)

    # FFmpeg's libraries (Gyan's shared GPL build, compatible with taw's AGPLv3): video decoding
    # for the picture window.
    FetchContent_Declare(ffmpeg
        URL      https://github.com/GyanD/codexffmpeg/releases/download/9.0.2/ffmpeg-9.0.2-full_build-shared.zip
        URL_HASH SHA256=8D31E162F1616E37AAB3FA2DB991B97E1B8DBEB1C8465FD81A81BE16FF91B328)
    FetchContent_MakeAvailable(ffmpeg)
endif()

# Nayuki's QR code generator (MIT): the phone link's address, as a code on the screen.
FetchContent_Declare(qrcodegen
    GIT_REPOSITORY https://github.com/nayuki/QR-Code-generator.git
    GIT_TAG        v1.8.0
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(qrcodegen)

# Mbed TLS (Apache-2.0): the phone link over HTTPS, which a phone's browser asks for before it
# lets a page record. The release archive (its generated sources are in it: no Python or Perl).
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(mbedtls
    URL      https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.5/mbedtls-3.6.5.tar.bz2
    URL_HASH SHA256=4A11F1777BB95BF4AD96721CAC945A26E04BF19F57D905F241FE77EBEDDF46D8
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(mbedtls)

juce_add_console_app(taw PRODUCT_NAME "taw")

target_sources(taw PRIVATE
    src/main.cpp
    src/AgentEdits.cpp
    src/Agents.cpp
    src/Analysis.cpp
    src/AnalysisTests.cpp
    src/App.cpp
    src/Session.cpp
    src/Commands.cpp
    src/Credits.cpp
    src/AudioEditor.cpp
    src/AutoEditor.cpp
    src/HitEditor.cpp
    src/AudioEngine.cpp
    src/Bounce.cpp
    src/Browser.cpp
    src/BrowserWindow.cpp
    src/Cam.cpp
    src/Import.cpp
    src/Library.cpp
    src/LiveKeys.cpp
    src/Timing.cpp
    src/Safety.cpp
    src/Editing.cpp
    src/Fades.cpp
    src/Kits.cpp
    src/Playlists.cpp
    src/Instruments.cpp
    src/KeyCast.cpp
    src/Routing.cpp
    src/Inserts.cpp
    src/AlsImport.cpp
    src/SessionScreen.cpp
    src/SessionCopy.cpp
    src/SessionCopyTests.cpp
    src/RenderPool.cpp
    src/SystemStats.cpp
    src/AutomationEdit.cpp
    src/HubPanel.cpp
    src/Hum.cpp
    src/TrackMenu.cpp
    src/Midi.cpp
    src/MidiEditor.cpp
    src/Phone.cpp
    src/PhoneTakes.cpp
    src/PhoneTls.cpp
    ${qrcodegen_SOURCE_DIR}/cpp/qrcodegen.cpp
    src/Plugins.cpp
    src/PluginParams.cpp
    src/PluginTests.cpp
    src/OpenPresets.cpp
    src/StockPlugins.cpp
    src/Ui.cpp
    src/Video.cpp)

target_include_directories(taw SYSTEM PRIVATE ${qrcodegen_SOURCE_DIR}/cpp ${mbedtls_SOURCE_DIR}/include)

target_compile_definitions(taw PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_USE_CAMERA=1 # the cam window (Cam.h)
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_PLUGINHOST_VST3=1 # instrument tracks host VST3 plugins (in process for now)
    TAW_VERSION="${TAW_FULL_VERSION}")

if (APPLE)
    target_compile_definitions(taw PRIVATE JUCE_PLUGINHOST_AU=1) # and Audio Units on macOS
    target_link_libraries(taw PRIVATE "-framework CoreAudioKit")  # their generic editor (AUGenericView)
endif()

# Which build this is (commit, + for changes on top, when), shown in the title bar.
set(TAW_BUILD_INFO ${CMAKE_BINARY_DIR}/generated/BuildInfo.cpp)
add_custom_target(taw_build_info
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_SOURCE_DIR} -DOUT=${TAW_BUILD_INFO} -P ${CMAKE_SOURCE_DIR}/cmake/BuildInfo.cmake
    BYPRODUCTS ${TAW_BUILD_INFO})
add_dependencies(taw taw_build_info)
target_sources(taw PRIVATE ${TAW_BUILD_INFO})

if (WIN32)
    target_sources(taw PRIVATE src/ConsoleWindows.cpp assets/taw.rc) # taw.rc: the exe's icon
else()
    target_sources(taw PRIVATE src/ConsolePosix.cpp)
endif()

if (APPLE)
    target_sources(taw PRIVATE src/TerminalSetup.cpp src/MacFocus.mm)
endif()

# The audio hub (docs/plan-audio-hub.md): macOS only so far, and off unless asked
# for (-DTAW_WITH_HUB=ON): taw is built without it (the hub command and page say so).
option(TAW_WITH_HUB "Build the audio hub (macOS only so far)" OFF)

if (APPLE AND TAW_WITH_HUB)
    # The hub's virtual devices: taw.driver, a CoreAudio plug-in ("taw 1" to "taw 4", and the
    # hidden "taw hub"), built beside taw; taw --install-driver puts it where coreaudiod looks.
    add_library(taw_driver MODULE driver/TawDriver.c)
    configure_file(driver/Info.plist ${CMAKE_BINARY_DIR}/generated/DriverInfo.plist @ONLY)
    set_target_properties(taw_driver PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION driver
        OUTPUT_NAME taw
        C_STANDARD 11
        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/taw_artefacts/$<CONFIG>)
    target_compile_options(taw_driver PRIVATE -Wall -Wextra)
    target_link_libraries(taw_driver PRIVATE "-framework CoreAudio" "-framework CoreFoundation")
    add_custom_command(TARGET taw_driver POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_BINARY_DIR}/generated/DriverInfo.plist $<TARGET_BUNDLE_CONTENT_DIR:taw_driver>/Info.plist
        COMMAND codesign --force --sign - $<TARGET_BUNDLE_DIR:taw_driver>
        VERBATIM)
    add_dependencies(taw taw_driver)

    # The hub itself; its shared memory is POSIX.
    target_sources(taw PRIVATE src/Hub.cpp src/HubDevice.cpp src/HubServer.cpp src/HubShared.cpp src/HubMac.mm)
    target_link_libraries(taw PRIVATE "-framework AVFoundation")
    target_compile_definitions(taw PRIVATE TAW_HUB=1)

    # The hub runs from "taw hub.app" beside taw: the same binary in a bundle of its own, so
    # macOS asks about the microphone for it (it runs from launchd, not a terminal).
    configure_file(cmake/HubInfo.plist ${CMAKE_BINARY_DIR}/generated/HubInfo.plist @ONLY)
    set(TAW_HUB_APP "$<TARGET_FILE_DIR:taw>/taw hub.app")
    add_custom_command(TARGET taw POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${TAW_HUB_APP}/Contents/MacOS"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/generated/HubInfo.plist "${TAW_HUB_APP}/Contents/Info.plist"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:taw> "${TAW_HUB_APP}/Contents/MacOS/taw"
        COMMAND codesign --force --sign - "${TAW_HUB_APP}"
        VERBATIM)
endif()

if (WIN32)
    target_compile_definitions(taw PRIVATE JUCE_ASIO=1 JUCE_WASAPI=1 JUCE_DIRECTSOUND=1 NOMINMAX
        JUCE_USE_WINDOWS_MEDIA_FORMAT=1) # import m4a/aac/wma through Windows
    target_include_directories(taw PRIVATE ${asiosdk_SOURCE_DIR}/common)

    # Delay-loaded: taw starts (and loads ~130 MB less) until a video is opened, and without the
    # DLLs it still runs, just without video. They're copied next to taw.exe, with FFmpeg's licence.
    # The build's own .lib files are MinGW import libraries, which MSVC links but can't delay-load
    # (LNK4199, and taw.exe wouldn't start without the DLLs): import libraries made here from its
    # .def files instead.
    set(TAW_FFMPEG_DLLS avformat-63 avcodec-63 avutil-61 swscale-10)
    set(TAW_FFMPEG_IMPLIB_DIR ${CMAKE_BINARY_DIR}/ffmpeg-implib)
    file(MAKE_DIRECTORY ${TAW_FFMPEG_IMPLIB_DIR})
    target_include_directories(taw SYSTEM PRIVATE ${ffmpeg_SOURCE_DIR}/include) # its headers' warnings aren't ours
    foreach(dll ${TAW_FFMPEG_DLLS})
        execute_process(
            COMMAND ${CMAKE_AR} /nologo /machine:x64 /def:${ffmpeg_SOURCE_DIR}/lib/${dll}.def
                    /name:${dll}.dll /out:${TAW_FFMPEG_IMPLIB_DIR}/${dll}.lib
            RESULT_VARIABLE implib_result OUTPUT_QUIET)
        if (NOT implib_result EQUAL 0)
            message(FATAL_ERROR "couldn't make an import library for ${dll}.dll")
        endif()
        target_link_libraries(taw PRIVATE ${TAW_FFMPEG_IMPLIB_DIR}/${dll}.lib)
    endforeach()
    target_link_libraries(taw PRIVATE delayimp)
    foreach(dll ${TAW_FFMPEG_DLLS})
        target_link_options(taw PRIVATE /DELAYLOAD:${dll}.dll)
    endforeach()
    foreach(dll ${TAW_FFMPEG_DLLS} swresample-7) # avcodec needs swresample
        add_custom_command(TARGET taw POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ffmpeg_SOURCE_DIR}/bin/${dll}.dll $<TARGET_FILE_DIR:taw>)
    endforeach()
    add_custom_command(TARGET taw POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ffmpeg_SOURCE_DIR}/LICENSE $<TARGET_FILE_DIR:taw>/FFMPEG-LICENSE.txt)
    target_compile_definitions(taw PRIVATE TAW_VIDEO=1)

    # taw-mcp.exe, the copy agents run (taw-mcp.exe --mcp), so their bridges never hold taw.exe.
    add_custom_command(TARGET taw POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DFROM=$<TARGET_FILE:taw> -DTO=$<TARGET_FILE_DIR:taw>/taw-mcp.exe
                -P ${CMAKE_SOURCE_DIR}/cmake/CopyBridge.cmake
        VERBATIM)
endif()

if (APPLE)
    # FFmpeg's libraries from Homebrew (brew install ffmpeg). Weak-linked: without them taw still
    # starts, just without video. Without them at build time, video is left out.
    find_path(TAW_FFMPEG_INCLUDE libavformat/avformat.h
        HINTS /opt/homebrew/opt/ffmpeg/include /usr/local/opt/ffmpeg/include)
    set(TAW_FFMPEG_FOUND ${TAW_FFMPEG_INCLUDE})
    foreach(lib avformat avcodec avutil swscale)
        find_library(TAW_FFMPEG_${lib} ${lib} HINTS /opt/homebrew/opt/ffmpeg/lib /usr/local/opt/ffmpeg/lib)
        if (NOT TAW_FFMPEG_${lib})
            set(TAW_FFMPEG_FOUND "")
        endif()
    endforeach()

    if (TAW_FFMPEG_FOUND)
        target_include_directories(taw SYSTEM PRIVATE ${TAW_FFMPEG_INCLUDE}) # its headers' warnings aren't ours
        foreach(lib avformat avcodec avutil swscale)
            target_link_options(taw PRIVATE "LINKER:-weak_library,${TAW_FFMPEG_${lib}}")
        endforeach()
        target_compile_definitions(taw PRIVATE TAW_VIDEO=1)
    else()
        message(STATUS "FFmpeg not found (brew install ffmpeg): building without video")
    endif()
endif()

target_link_libraries(taw PRIVATE
    mbedtls
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_data_structures
    juce::juce_dsp
    juce::juce_events
    juce::juce_video
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)

# Warnings: taw's own files (not JUCE's, the SDKs' or FFmpeg's) are held to clang's strict set
# wherever clang compiles them. That's JUCE's recommended list, which JUCE gives Clang and
# AppleClang but not clang-cl (only /W4), so it's spelled out here too. Less -Wswitch-enum:
# taw's key handlers switch on the key with a default for the many they ignore; -Wswitch
# still catches a switch without a default that misses a case. MSVC keeps JUCE's /W4.
# TAW_WARNINGS_AS_ERRORS (CI turns it on) fails the build on any of them.
option(TAW_WARNINGS_AS_ERRORS "Fail the build on a warning in taw's own code" OFF)

get_target_property(taw_own_sources taw SOURCES)
list(FILTER taw_own_sources INCLUDE REGEX "^src/|/generated/BuildInfo\\.cpp$")

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(taw_warnings
        -Wall -Wshadow-all -Wshorten-64-to-32 -Wstrict-aliasing -Wuninitialized -Wunused-parameter
        -Wconversion -Wsign-compare -Wint-conversion -Wconditional-uninitialized -Wconstant-conversion
        -Wsign-conversion -Wbool-conversion -Wextra-semi -Wunreachable-code -Wcast-align
        -Wshift-sign-overflow -Wmissing-prototypes -Wnullable-to-nonnull-conversion -Wno-ignored-qualifiers
        -Wpedantic -Wdeprecated -Wfloat-equal -Wmissing-field-initializers
        -Wzero-as-null-pointer-constant -Wunused-private-field -Woverloaded-virtual -Wreorder
        -Winconsistent-missing-destructor-override
        -Wno-switch-enum)

    if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        list(TRANSFORM taw_warnings REPLACE "^-Wall$" "/clang:-Wall") # clang-cl reads -Wall as /Wall: everything
    endif()

    set_property(SOURCE ${taw_own_sources} APPEND PROPERTY COMPILE_OPTIONS ${taw_warnings})
endif()

if (TAW_WARNINGS_AS_ERRORS)
    if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" OR MSVC)
        set_property(SOURCE ${taw_own_sources} APPEND PROPERTY COMPILE_OPTIONS /WX)
    else()
        set_property(SOURCE ${taw_own_sources} APPEND PROPERTY COMPILE_OPTIONS -Werror)
    endif()
endif()

# The plugins that come with taw (plugins/, docs/plan-stock-plugins.md), as VST3.
option(TAW_STOCK_PLUGINS "Build the stock plugins" ON)

if (TAW_STOCK_PLUGINS)
    add_subdirectory(plugins)
endif()
