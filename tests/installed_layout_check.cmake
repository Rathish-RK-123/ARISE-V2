# Installs into a scratch prefix and checks that the result stands alone:
# every binary and plugin resolves its libraries, the integrity list covers
# every plugin with matching hashes, and bundled llama.cpp libraries do not
# point back into a build tree. Run with:
#   cmake -DBUILD_DIR=<build> -DWORK_DIR=<scratch> -P installed_layout_check.cmake
file(REMOVE_RECURSE "${WORK_DIR}")
# DESTDIR with prefix "/" stages into WORK_DIR for relative install destinations
# (lib/..., sbin/...) and for the absolute /etc and /var ones used by a /usr build.
set(ENV{DESTDIR} "${WORK_DIR}")
execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix /
                RESULT_VARIABLE install_result OUTPUT_QUIET ERROR_VARIABLE install_error)
unset(ENV{DESTDIR})
if(NOT install_result EQUAL 0)
  message(FATAL_ERROR "install failed: ${install_error}")
endif()

set(problems "")
# The library directory is lib/ for most prefixes and lib/<multiarch triple>/ for
# a Debian /usr build, so look in both.
file(GLOB plugins "${WORK_DIR}/lib/arise/plugins/*.so" "${WORK_DIR}/lib/*/arise/plugins/*.so")
if(NOT plugins)
  message(FATAL_ERROR "no plugins were installed")
endif()
foreach(binary "${WORK_DIR}/sbin/arised" "${WORK_DIR}/sbin/arise-plugin-host" ${plugins})
  execute_process(COMMAND ldd "${binary}" OUTPUT_VARIABLE linked ERROR_VARIABLE linked_error)
  if(linked MATCHES "not found")
    string(REGEX MATCHALL "[^\n]*not found" missing "${linked}")
    list(APPEND problems "${binary}: unresolved ${missing}")
  endif()
endforeach()

# Integrity list: one line per plugin, hash must match the installed file.
list(GET plugins 0 first_plugin)
get_filename_component(plugin_dir "${first_plugin}" DIRECTORY)
set(list_file "${plugin_dir}/trusted.sha256")
if(NOT EXISTS "${list_file}")
  list(APPEND problems "plugins/trusted.sha256 was not installed")
else()
  file(STRINGS "${list_file}" entries)
  foreach(plugin IN LISTS plugins)
    get_filename_component(name "${plugin}" NAME)
    file(SHA256 "${plugin}" actual)
    if(NOT "${entries}" MATCHES "${actual}  ${name}")
      list(APPEND problems "trusted.sha256 has no matching entry for ${name}")
    endif()
  endforeach()
endif()

# Bundled llama.cpp libraries must not look in the tree they were built in.
file(GLOB llama_libs "${plugin_dir}/../llama/*.so.*")
foreach(lib IN LISTS llama_libs)
  if(NOT IS_SYMLINK "${lib}")
    file(READ_ELF "${lib}" RUNPATH runpath)
    if(runpath AND NOT runpath STREQUAL "$ORIGIN")
      list(APPEND problems "${lib} has a run path outside the install: ${runpath}")
    endif()
  endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
if(problems)
  string(REPLACE ";" "\n  " text "${problems}")
  message(FATAL_ERROR "installed layout is not self-contained:\n  ${text}")
endif()
message(STATUS "installed layout is self-contained (${plugins})")
