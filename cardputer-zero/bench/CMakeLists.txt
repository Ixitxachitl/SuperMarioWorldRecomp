cmake_minimum_required(VERSION 3.24)
project(CardputerZeroEngineBench C)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()
get_filename_component(ENGINE "${CMAKE_CURRENT_LIST_DIR}/../../snesrecomp/runner/src" ABSOLUTE)
add_executable(cz-engine-bench engine_bench.c
    ${ENGINE}/snes/ppu.c ${ENGINE}/snes/ppu_legacy.c ${ENGINE}/snes/hd_jobs.c
    ${ENGINE}/snes/apu.c ${ENGINE}/snes/spc.c
    ${ENGINE}/snes/dsp.c ${ENGINE}/snes/dsp_clock.c ${ENGINE}/snes/dsp_shadow.c
    ${ENGINE}/snes/audio_shadow.c ${ENGINE}/audio_trace.c ${ENGINE}/execution_mode.c)
target_include_directories(cz-engine-bench PRIVATE ${ENGINE} ${ENGINE}/snes)
# The settings the engine's release profile and default (hle) path select.
target_compile_definitions(cz-engine-bench PRIVATE
    SNESRECOMP_REVERSE_DEBUG=0 SNESRECOMP_TRACE=0 SNESRECOMP_DEBUG_RINGS=0
    SNESRECOMP_PPU_SPAN_RENDERER=1 SNESRECOMP_LEGACY_MODE7_NATIVE=1
    SNESRECOMP_APU_NATIVE=1 SNESRECOMP_DSP_NATIVE_MIX=1)
target_compile_options(cz-engine-bench PRIVATE -std=gnu11 -O3 -ffunction-sections -fdata-sections)
# Static: one file to copy, whatever libc the device has.
target_link_options(cz-engine-bench PRIVATE -static -Wl,--gc-sections)
target_link_libraries(cz-engine-bench PRIVATE m)
