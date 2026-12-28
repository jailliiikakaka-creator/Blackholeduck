cmake_minimum_required(VERSION 3.22)
project(BlackHoleDuck VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static runtime: no VC++ redistributable needed on the target PC
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)

FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 7.0.12)
FetchContent_Declare(fst
    GIT_REPOSITORY https://github.com/60cycle/FST.git
    GIT_TAG v0.177.0
    SOURCE_SUBDIR no_cmake)
FetchContent_MakeAvailable(JUCE fst)

# Forward JUCE's VST2 includes to the FST header
file(GLOB_RECURSE FST_HEADERS "${fst_SOURCE_DIR}/fst.h")
if(NOT FST_HEADERS)
    message(FATAL_ERROR "fst.h not found in FST checkout")
endif()
list(GET FST_HEADERS 0 FST_HEADER)

set(SHIM_DIR "${CMAKE_BINARY_DIR}/vst2shim")
foreach(name aeffect.h aeffectx.h vstfxstore.h)
    file(WRITE "${SHIM_DIR}/pluginterfaces/vst2.x/${name}"
        "#pragma once\n#include \"${FST_HEADER}\"\n")
endforeach()
juce_set_vst2_sdk_path("${SHIM_DIR}")

juce_add_plugin(BlackHoleDuck
    COMPANY_NAME "BHDAudio"
    PLUGIN_MANUFACTURER_CODE Bhda
    PLUGIN_CODE Bhd1
    FORMATS VST VST3
    PRODUCT_NAME "BlackHoleDuck"
    VST2_CATEGORY kPlugCategRoomFx
    VST3_CATEGORIES Fx Reverb)

target_sources(BlackHoleDuck PRIVATE Source/Plugin.cpp)

target_compile_definitions(BlackHoleDuck PUBLIC
    JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)

target_link_libraries(BlackHoleDuck
    PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
