include_guard(GLOBAL)

add_library(arise_project_options INTERFACE)
target_compile_features(arise_project_options INTERFACE cxx_std_20)
target_compile_options(arise_project_options INTERFACE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra;-Wpedantic;-Wconversion;-Wsign-conversion>
  $<$<CXX_COMPILER_ID:MSVC>:/W4;/permissive->)

option(ARISE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
if(ARISE_WARNINGS_AS_ERRORS)
  target_compile_options(arise_project_options INTERFACE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Werror>
    $<$<CXX_COMPILER_ID:MSVC>:/WX>)
endif()
