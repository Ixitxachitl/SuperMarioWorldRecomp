# One converted hack. tools/make_hack.py copies this folder and fills in the rest.
cmake_minimum_required(VERSION 3.24)
project(SmwHack LANGUAGES C CXX)
set(SNESRECOMP_ROOT "" CACHE PATH "Shared engine checkout")
include("${SNESRECOMP_ROOT}/cmake/SnesGame.cmake")
add_compile_definitions(SNESRECOMP_PRESENT_THREAD=1)
# Converted code calls the engine for every instruction, so let the compiler
# join the two. It saves about a sixth of the work.
include(ProcessorCount)
ProcessorCount(_processors)
add_compile_options(-flto=${_processors})
add_link_options(-flto=${_processors} -O3)
# The name the scripts on the device start.
snesrecomp_add_game(SuperMarioWorldCardputerZero TIER2 METADATA "${CMAKE_CURRENT_SOURCE_DIR}/title.json"
    SOURCES src/main.c src/second_screen.c src/panel_screen.c src/profile.c)
