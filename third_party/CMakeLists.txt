# Besprited
# Copyright (C) 2001-2016 David Capello
# Copyright (C) 2026      Veritaware

include_directories(.)

if(MSVC)
  add_definitions(-D_CRT_SECURE_NO_WARNINGS)
endif(MSVC)

add_subdirectory(simpleini)
add_subdirectory(modp_b64)
add_subdirectory(evalmath)

# We only consume QuickJS as a static library (linked into besprited); its CLI
# tools and headers must not land in our install tree / .tar.gz package.
set(QJS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(quickjs)

add_subdirectory(delta)
add_subdirectory(httplib)

# Disable observable tests
set(OBSERVABLE_TESTS OFF CACHE BOOL "Compile observable tests")
add_subdirectory(observable)
include_directories(observable)

if(NOT GEN_ONLY AND NOT EMSCRIPTEN)
  include(FetchContent)
  set(BESPRITED_LUAU_VERSION 0.751)
  set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
  set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
  set(LUAU_WERROR OFF CACHE BOOL "" FORCE)
  set(LUAU_BUILD_SHARED OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    luau
    GIT_REPOSITORY https://github.com/luau-lang/luau.git
    GIT_TAG        ${BESPRITED_LUAU_VERSION}
    GIT_SHALLOW    TRUE
  )
  FetchContent_MakeAvailable(luau)
endif()
