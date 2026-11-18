cmake_minimum_required(VERSION 3.25)

project(baccan-fx
    VERSION 0.1.5
    DESCRIPTION "Baccan First-Party Audio Effect Suite (Reverb Pro, Delay Pro, Chorus, 3-Band EQ, Bus Compressor)"
    HOMEPAGE_URL "https://github.com/baccan-audio/baccan-fx"
    LANGUAGES CXX)

add_library(baccan_fx_headers INTERFACE)
target_include_directories(baccan_fx_headers INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
add_library(baccan::fx_headers ALIAS baccan_fx_headers)

if(TARGET baccan_audio AND TARGET baccan::clap_headers)
    add_library(baccan_fx_clap MODULE
        src/baccan_fx_clap.cpp
        "${CMAKE_SOURCE_DIR}/src/audio/devices/builtin_delay.cpp"
        "${CMAKE_SOURCE_DIR}/src/audio/devices/builtin_reverb.cpp")
    target_include_directories(baccan_fx_clap PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_SOURCE_DIR}/plugins/baccan-synth/include"
        "${CMAKE_SOURCE_DIR}/src")
    target_compile_options(baccan_fx_clap PRIVATE -fno-exceptions -fno-rtti)
    target_link_libraries(baccan_fx_clap PRIVATE baccan::clap_headers baccan::warnings)
    set_target_properties(baccan_fx_clap PROPERTIES
        PREFIX ""
        OUTPUT_NAME "baccan-fx"
        SUFFIX ".clap"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins")
endif()
