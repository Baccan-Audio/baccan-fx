cmake_minimum_required(VERSION 3.25)

project(baccan-fx
    VERSION 0.1.0
    DESCRIPTION "Baccan First-Party Audio Effect Suite (Reverb Pro, Delay Pro, Chorus, Effector, Vocoder, Live Tune, Equalizer, Voice, Bus Compressor, Limiter, analyzers, Visualizer)"
    HOMEPAGE_URL "https://github.com/baccan-audio/baccan-fx"
    LANGUAGES CXX)

add_library(baccan_fx_headers INTERFACE)
target_include_directories(baccan_fx_headers INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
add_library(baccan::fx_headers ALIAS baccan_fx_headers)

if(TARGET baccan_audio AND TARGET baccan::clap_headers)
    # basic_synth.cpp: builtin_reverb.cpp holds the host's device factory, which creates it.
    add_library(baccan_fx_clap MODULE
        src/baccan_fx_clap.cpp
        "${CMAKE_SOURCE_DIR}/src/audio/devices/basic_synth.cpp"
        "${CMAKE_SOURCE_DIR}/src/audio/devices/builtin_delay.cpp"
        "${CMAKE_SOURCE_DIR}/src/audio/devices/builtin_reverb.cpp"
        # The Bus Compressor and the Limiter measure their output's loudness for their editors.
        "${CMAKE_SOURCE_DIR}/src/core/loudness.cpp")
    if(NOT BACCAN_SANITIZER)
        target_link_options(baccan_fx_clap PRIVATE "LINKER:--no-undefined") # fail here, not at load time
    endif()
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

# Dear ImGui editors of the analyzers (Spectrum, Scope, Vectorscope, Meter), the equalizer and the
# voice processor. Linked into the application, whose ImGui context draws them.
if(TARGET baccan::imgui)
    add_library(baccan_fx_ui STATIC
        src/analyzer_ui.cpp
        src/compressor_ui.cpp
        src/limiter_ui.cpp
        src/eq_ui.cpp
        src/voice_ui.cpp
        src/meter_ui.cpp
        src/scope_ui.cpp
        src/spectrum_ui.cpp
        src/vectorscope_ui.cpp
        src/visualizer_ui.cpp)
    target_include_directories(baccan_fx_ui PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_SOURCE_DIR}/src")
    target_link_libraries(baccan_fx_ui PUBLIC baccan::imgui PRIVATE baccan::warnings)
    add_library(baccan::fx_ui ALIAS baccan_fx_ui)
endif()
