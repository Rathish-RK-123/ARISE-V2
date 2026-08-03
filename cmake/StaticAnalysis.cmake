include_guard(GLOBAL)

find_program(ARISE_CLANG_TIDY_EXECUTABLE NAMES clang-tidy)
if(ARISE_CLANG_TIDY_EXECUTABLE)
  option(ARISE_ENABLE_CLANG_TIDY "Run clang-tidy during compilation" OFF)
endif()

function(arise_enable_static_analysis target_name)
  if(ARISE_ENABLE_CLANG_TIDY AND ARISE_CLANG_TIDY_EXECUTABLE)
    set_property(TARGET ${target_name} PROPERTY CXX_CLANG_TIDY
      "${ARISE_CLANG_TIDY_EXECUTABLE};--config-file=${PROJECT_SOURCE_DIR}/.clang-tidy")
  endif()
endfunction()

find_program(ARISE_CLANG_FORMAT_EXECUTABLE NAMES clang-format)
if(ARISE_CLANG_FORMAT_EXECUTABLE)
  file(GLOB_RECURSE ARISE_FORMAT_SOURCES CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/include/*.hpp" "${PROJECT_SOURCE_DIR}/src/*.cpp" "${PROJECT_SOURCE_DIR}/tests/*.cpp")
  add_custom_target(format
    COMMAND ${ARISE_CLANG_FORMAT_EXECUTABLE} -i ${ARISE_FORMAT_SOURCES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Formatting C++ sources")
  add_custom_target(format-check
    COMMAND ${ARISE_CLANG_FORMAT_EXECUTABLE} --dry-run --Werror ${ARISE_FORMAT_SOURCES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Checking C++ formatting")
endif()
