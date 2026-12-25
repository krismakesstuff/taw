# The stock plugins (docs/plan-stock-plugins.md): one folder each, on the shared base in common/.
#
#   taw_plugins         every plugin, as VST3, into taw_artefacts/<config>/plugins
#   taw_presets         their .vstpreset files (beside them, in Presets/taw/<plugin>) and
#                       OpenPresets files (in the source tree: committed; and OpenPresets/taw/<plugin>)
#   taw_<plugin>_check  a plugin's tests (`test`), and a picture of its window
#
# TAW_ONLY_PLUGINS="eq;delay" builds just those.
set(TAW_ONLY_PLUGINS "" CACHE STRING "Stock plugins to build (folder names); empty: all")
set(TAW_STOCK_VERSION 1.0.0) # the plugins' own: it goes up when they change

if (CMAKE_CONFIGURATION_TYPES)
    set(TAW_STOCK_OUT ${CMAKE_BINARY_DIR}/taw_artefacts/$<CONFIG>/plugins)
else()
    set(TAW_STOCK_OUT ${CMAKE_BINARY_DIR}/taw_artefacts/${CMAKE_BUILD_TYPE}/plugins)
endif()

# Signalsmith Audio's DSP (MIT; hilbert-iir 0BSD), headers only. Pinned by commit.
set(taw_signalsmith_dsp     ca390d28c41ea5108a528e2e81faa4088f2f8ac8)
set(taw_signalsmith_linear  7bb1c8f36794d6980080ce817c91f8da8fe56a66)
set(taw_signalsmith_hilbert-iir 9e42e09714c8215d51eaa1b52a3d54ae8dd2a3a3)
set(taw_signalsmith_basics  369e906e03760ec219d07b06fa06dc4fd099f377)
add_library(taw_signalsmith INTERFACE)

foreach(lib dsp linear hilbert-iir basics)
    FetchContent_Declare(signalsmith_${lib}
        GIT_REPOSITORY https://github.com/Signalsmith-Audio/${lib}.git
        GIT_TAG        ${taw_signalsmith_${lib}}
        SOURCE_SUBDIR  none) # its headers only, not its CMake
    FetchContent_MakeAvailable(signalsmith_${lib})
    target_include_directories(taw_signalsmith SYSTEM INTERFACE ${signalsmith_${lib}_SOURCE_DIR}/include)
endforeach()

# JUCE and the shared base, compiled once for all the plugins.
add_library(taw_stock STATIC
    common/Params.cpp
    common/StockEditor.cpp
    common/StockPlugin.cpp)
set_target_properties(taw_stock PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
target_compile_definitions(taw_stock
    PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_DISPLAY_SPLASH_SCREEN=0
           JUCE_REPORT_APP_USAGE=0 $<$<BOOL:${WIN32}>:NOMINMAX>
    INTERFACE $<FILTER:$<TARGET_PROPERTY:taw_stock,COMPILE_DEFINITIONS>,EXCLUDE,^JUCE_STANDALONE_APPLICATION>) # each target's own
target_include_directories(taw_stock INTERFACE $<TARGET_PROPERTY:taw_stock,INCLUDE_DIRECTORIES> ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_link_libraries(taw_stock
    PRIVATE juce::juce_audio_processors juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags)

# The VST3 host that checks the preset files load.
juce_add_console_app(taw_stock_verify PRODUCT_NAME "taw_stock_verify")
target_sources(taw_stock_verify PRIVATE common/Verify.cpp)
target_compile_definitions(taw_stock_verify PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_VST3=1)
target_link_libraries(taw_stock_verify PRIVATE juce::juce_audio_processors juce::juce_recommended_config_flags)

add_custom_target(taw_plugins)
add_custom_target(taw_presets)
set_property(GLOBAL PROPERTY taw_stock_folders "")

# taw_stock_plugin(<folder> NAME "taw EQ" CODE TwEq [INSTRUMENT] CATEGORY <VST3 category> SOURCES ...)
#   CODE: four characters, one capital at least, for ever: the VST3 class ID is made from it.
#   Each folder has presets.json, presets.descriptions.json and Tests.cpp too.
function(taw_stock_plugin folder)
    cmake_parse_arguments(P "INSTRUMENT" "NAME;CODE" "CATEGORY;SOURCES" ${ARGN})
    set(target taw_${folder})
    set(here ${CMAKE_CURRENT_SOURCE_DIR})
    string(HEX "Tawa" maker_hex)
    string(HEX "${P_CODE}" code_hex)
    set(synth FALSE)
    if (P_INSTRUMENT)
        set(synth TRUE)
    endif()

    juce_add_plugin(${target}
        PRODUCT_NAME "${P_NAME}"
        PLUGIN_NAME "${P_NAME}"
        VERSION ${TAW_STOCK_VERSION}
        COMPANY_NAME taw
        BUNDLE_ID "audio.taw.${folder}"
        PLUGIN_MANUFACTURER_CODE Tawa
        PLUGIN_CODE ${P_CODE}
        FORMATS VST3
        IS_SYNTH ${synth}
        NEEDS_MIDI_INPUT ${synth}
        EDITOR_WANTS_KEYBOARD_FOCUS TRUE
        VST3_CATEGORIES ${P_CATEGORY}
        COPY_PLUGIN_AFTER_BUILD FALSE)

    juce_add_binary_data(${target}_data NAMESPACE taw_data HEADER_NAME PluginData.h SOURCES ${here}/presets.json)
    set_target_properties(${target}_data PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_sources(${target} PRIVATE ${P_SOURCES})
    target_link_libraries(${target} PRIVATE ${target}_data taw_signalsmith PUBLIC taw_stock)

    # Beside taw, where it looks.
    get_target_property(bundle ${target}_VST3 JUCE_PLUGIN_ARTEFACT_FILE)
    add_custom_command(TARGET ${target}_VST3 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${bundle}" "${TAW_STOCK_OUT}/${P_NAME}.vst3"
        VERBATIM)
    add_dependencies(taw_plugins ${target}_VST3)

    juce_add_console_app(${target}_check PRODUCT_NAME "${target}_check")
    target_sources(${target}_check PRIVATE ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/common/Check.cpp ${here}/Tests.cpp)
    target_compile_definitions(${target}_check PRIVATE
        TAW_PLUGIN_SOURCE="${here}"
        JucePlugin_Name="${P_NAME}" JucePlugin_Manufacturer="taw" JucePlugin_VersionString="${TAW_STOCK_VERSION}"
        JucePlugin_ManufacturerCode=0x${maker_hex}
        JucePlugin_PluginCode=0x${code_hex})
    # Both the plugin and the program say whether they're a standalone app; either will do.
    target_compile_options(${target}_check PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/wd4005,-Wno-macro-redefined>)
    target_include_directories(${target}_check PRIVATE ${here})
    target_link_libraries(${target}_check PRIVATE ${target} ${target}_data taw_signalsmith taw_stock)

    add_custom_target(${target}_presets
        COMMAND ${target}_check presets "${TAW_STOCK_OUT}/Presets/taw/${P_NAME}" ${here}/factory.openpresets.json
        COMMAND ${CMAKE_COMMAND} -E make_directory "${TAW_STOCK_OUT}/OpenPresets/taw/${P_NAME}"
        COMMAND ${CMAKE_COMMAND} -E copy ${here}/factory.openpresets.json "${TAW_STOCK_OUT}/OpenPresets/taw/${P_NAME}"
        VERBATIM)
    add_custom_target(${target}_verify
        COMMAND taw_stock_verify "${TAW_STOCK_OUT}/${P_NAME}.vst3" "${TAW_STOCK_OUT}/Presets/taw/${P_NAME}" ${here}/factory.openpresets.json
        VERBATIM)
    add_dependencies(${target}_verify ${target}_VST3 ${target}_presets)
    add_dependencies(taw_presets ${target}_presets)
endfunction()

foreach(folder eq compressor limiter reverb delay additive grain)
    if ((NOT TAW_ONLY_PLUGINS OR folder IN_LIST TAW_ONLY_PLUGINS) AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${folder}/CMakeLists.txt)
        add_subdirectory(${folder})
    endif()
endforeach()
