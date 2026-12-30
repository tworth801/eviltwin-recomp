cmake_minimum_required(VERSION 3.21)
project(eviltwin_modern VERSION 0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Build this project as 64-bit (x64).")
endif()

# Platform independent: game logic, file formats, configuration.
add_library(et_core STATIC
  src/original/fourxm.cpp
  src/core/ini.cpp src/core/settings.cpp src/core/mixer.cpp
  src/assets/vfs.cpp src/assets/find_game.cpp src/assets/disc_install.cpp src/assets/disc_image.cpp third_party/puff/puff.c
  src/original/bfile.cpp src/original/bracket_config.cpp
  src/original/chunk.cpp src/original/scene.cpp src/original/animation.cpp src/original/font.cpp src/original/logic.cpp src/original/film.cpp src/original/face.cpp src/original/scenario.cpp src/original/sound.cpp
  src/game/collision.cpp src/game/triangle_mesh.cpp src/game/level.cpp src/game/logic.cpp src/game/logic_film.cpp src/game/face.cpp src/game/particles.cpp src/game/bolts.cpp src/game/shadows.cpp src/game/shot_effects.cpp
 src/game/traps.cpp src/game/hair.cpp src/game/player.cpp src/game/hero_moves.cpp src/game/hero_animator.cpp src/game/iris.cpp src/game/camera.cpp src/game/inventory.cpp src/game/menu.cpp src/game/combat.cpp
  src/game/invisible_walls.cpp src/game/character.cpp src/game/minigame.cpp src/game/boss.cpp src/game/boss_joce.cpp src/game/boss_vince.cpp src/game/boss_stephos.cpp src/game/boss_archiboldo.cpp src/game/boss_dave.cpp src/game/boss_giant.cpp src/game/boss_throne.cpp src/game/boss_master.cpp src/game/sounds.cpp src/game/hero_sounds.cpp src/game/hero_effects.cpp)
target_include_directories(et_core PUBLIC src)
target_include_directories(et_core PRIVATE third_party/minimp3 third_party/puff)
if(MSVC)
  target_compile_options(et_core PUBLIC /W4 /utf-8 /permissive-)
  target_compile_definitions(et_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
else()
  target_compile_options(et_core PUBLIC -Wall -Wextra)
endif()

# Prints what a .Scn/.Sco/.4X3 file contains.
add_executable(scene_info tools/scene_info.cpp)
target_link_libraries(scene_info PRIVATE et_core)

# Which script actions, values and events the whole game uses, to hold the port against.
add_executable(inventory tools/inventory.cpp)
target_link_libraries(inventory PRIVATE et_core)

enable_testing()
add_executable(et_tests tests/tests.cpp)
target_link_libraries(et_tests PRIVATE et_core)
target_compile_definitions(et_tests PRIVATE ET_CONFIG_DIR="${CMAKE_SOURCE_DIR}/config")
add_test(NAME et_tests COMMAND et_tests)

if(WIN32)
# The program must not carry the folders of the machine it was built on.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-ffile-prefix-map=${CMAKE_BINARY_DIR}=build -ffile-prefix-map=${CMAKE_SOURCE_DIR}=.)
  if(FETCHCONTENT_SOURCE_DIR_SDL2)
    add_compile_options(-ffile-prefix-map=${FETCHCONTENT_SOURCE_DIR_SDL2}=SDL2)
  endif()
endif()
  find_package(SDL2 CONFIG QUIET)
  if(TARGET SDL2::SDL2-static AND TARGET SDL2::SDL2main)
    message(STATUS "Using installed SDL2: ${SDL2_DIR}")
  else()
    message(STATUS "Installed static SDL2 not found; building downloaded SDL2")
    include(FetchContent)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST OFF CACHE BOOL "" FORCE)
    set(SDL_FORCE_STATIC_VCRT ON CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL2
      URL https://github.com/libsdl-org/SDL/releases/download/release-2.32.8/SDL2-2.32.8.tar.gz
      URL_HASH SHA256=0ca83e9c9b31e18288c7ec811108e58bac1f1bb5ec6577ad386830eac51c787e)
    FetchContent_MakeAvailable(SDL2)
  endif()

  # SMAA's shader goes into the program as it is (too long for one string literal).
  file(READ ${CMAKE_SOURCE_DIR}/third_party/smaa/SMAA.hlsl SMAA_HEX HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," SMAA_HEX "${SMAA_HEX}")
  file(WRITE ${CMAKE_BINARY_DIR}/generated/smaa_hlsl.h.in "static const unsigned char kSmaaHlsl[] = {${SMAA_HEX}};\n")
  configure_file(${CMAKE_BINARY_DIR}/generated/smaa_hlsl.h.in ${CMAKE_BINARY_DIR}/generated/smaa_hlsl.h COPYONLY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/third_party/smaa/SMAA.hlsl)
  add_executable(eviltwin_modern WIN32
    src/main.cpp src/platform/platform.cpp src/render/renderer_d3d11.cpp src/render/smaa.cpp src/render/scene_view.cpp src/render/gui.cpp)
  target_include_directories(eviltwin_modern PRIVATE third_party/smaa ${CMAKE_BINARY_DIR}/generated)
  target_link_libraries(eviltwin_modern PRIVATE et_core SDL2::SDL2main SDL2::SDL2-static
    d3d11 dxgi d3dcompiler dxguid ole32 shell32 uuid)
  if(MINGW)
    target_link_options(eviltwin_modern PRIVATE -static)
    target_link_options(et_tests PRIVATE -static)
  endif()
  add_custom_command(TARGET eviltwin_modern POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      ${CMAKE_SOURCE_DIR}/config/eviltwin_modern.ini ${CMAKE_SOURCE_DIR}/config/config.ini
      $<TARGET_FILE_DIR:eviltwin_modern>)
endif()
