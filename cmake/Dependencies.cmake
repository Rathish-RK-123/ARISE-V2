include_guard(GLOBAL)

option(ARISE_FETCH_GTEST "Download GoogleTest when no system package is available" OFF)

if(BUILD_TESTING)
  find_package(GTest CONFIG QUIET)
  if(NOT GTest_FOUND AND ARISE_FETCH_GTEST)
    include(FetchContent)
    FetchContent_Declare(googletest
      URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
      URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
  endif()
endif()

# yaml-cpp for QoS contract parsing
include(FetchContent)
FetchContent_Declare(yaml-cpp
  GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
  GIT_TAG 0.8.0
  GIT_SHALLOW ON)
set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(YAML_CPP_INSTALL OFF CACHE BOOL "" FORCE)
# yaml-cpp 0.8.0 declares a CMake minimum that CMake 4 rejects, and omits
# <cstdint>, which GCC 15 no longer includes transitively.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_MakeAvailable(yaml-cpp)
unset(CMAKE_POLICY_VERSION_MINIMUM)
if(TARGET yaml-cpp)
  target_compile_options(yaml-cpp PRIVATE "SHELL:-include cstdint")
endif()

# SQLite3 — try system first, then build amalgamation from source
find_package(SQLite3 QUIET)
if(NOT SQLite3_FOUND)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(SQLITE3 IMPORTED_TARGET sqlite3)
    if(SQLITE3_FOUND)
      add_library(SQLite::SQLite3 ALIAS PkgConfig::SQLITE3)
      set(SQLite3_FOUND TRUE)
    endif()
  endif()
endif()

if(NOT SQLite3_FOUND)
  # Build SQLite amalgamation from source
  FetchContent_Declare(sqlite3
    URL https://www.sqlite.org/2024/sqlite-amalgamation-3450100.zip)
  FetchContent_MakeAvailable(sqlite3)

  add_library(sqlite3_lib STATIC ${sqlite3_SOURCE_DIR}/sqlite3.c)
  target_include_directories(sqlite3_lib PUBLIC ${sqlite3_SOURCE_DIR})
  target_compile_definitions(sqlite3_lib PRIVATE SQLITE_THREADSAFE=1)
  # Suppress warnings from third-party code
  target_compile_options(sqlite3_lib PRIVATE -w)
  add_library(SQLite::SQLite3 ALIAS sqlite3_lib)
endif()

# spdlog for asynchronous logging
find_package(spdlog QUIET)
if(NOT spdlog_FOUND)
  FetchContent_Declare(spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG v1.13.0
    GIT_SHALLOW ON)
  set(SPDLOG_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(SPDLOG_BUILD_EXAMPLE OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(spdlog)
endif()
