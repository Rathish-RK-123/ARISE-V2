cmake_minimum_required(VERSION 3.28)

project(ARISE
  VERSION 0.1.0
  DESCRIPTION "Adaptive Runtime for Inference Service Continuity at the Edge"
  LANGUAGES CXX C)

include(GNUInstallDirs)

# For a /usr prefix GNUInstallDirs sets CMAKE_INSTALL_FULL_SYSCONFDIR to /etc and
# CMAKE_INSTALL_FULL_LOCALSTATEDIR to /var, but the relative CMAKE_INSTALL_SYSCONFDIR
# and CMAKE_INSTALL_LOCALSTATEDIR stay "etc" and "var". An install(DESTINATION)
# using them would write /usr/etc and /usr/var, where neither the daemon (which
# looks in the FULL directory) nor the systemd unit finds its files. Use the
# absolute directories in that one case; any other prefix keeps the relative form.
if(CMAKE_INSTALL_PREFIX STREQUAL "/usr")
  set(ARISE_INSTALL_SYSCONFDIR "${CMAKE_INSTALL_FULL_SYSCONFDIR}")
  set(ARISE_INSTALL_LOCALSTATEDIR "${CMAKE_INSTALL_FULL_LOCALSTATEDIR}")
else()
  set(ARISE_INSTALL_SYSCONFDIR "${CMAKE_INSTALL_SYSCONFDIR}")
  set(ARISE_INSTALL_LOCALSTATEDIR "${CMAKE_INSTALL_LOCALSTATEDIR}")
endif()
include(CMakePackageConfigHelpers)
include(CTest)

include_directories(SYSTEM /usr/include)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ProjectOptions)
include(StaticAnalysis)
include(Dependencies)
include(Documentation)
include(Packaging)

option(ARISE_USE_OPENCV "Build with OpenCV support (CV workloads)" OFF)
option(ARISE_USE_ONNX "Build with ONNX Runtime backend" ON)
option(ARISE_USE_LLAMACPP "Build with llama.cpp backend" OFF)
option(ARISE_USE_WHISPERCPP "Build with whisper.cpp ASR backend" OFF)
option(ARISE_USE_WHISPER "Backward compatibility alias for ARISE_USE_WHISPERCPP" OFF)
if(ARISE_USE_WHISPER)
  set(ARISE_USE_WHISPERCPP ON)
endif()
option(ARISE_USE_RCLCPP "Build with ROS2/rclcpp support" OFF)

if(ARISE_USE_OPENCV)
  find_package(OpenCV REQUIRED)
endif()
if(ARISE_USE_ONNX)
  # PatchTST is encoded as ONNX IR v10.  The previously bundled 1.17.3
  # runtime rejects that container before it can validate the graph; keep the
  # bundled runtime on this exact, integrity-pinned release instead.
  set(ARISE_ONNXRUNTIME_VERSION "1.29.0")
  find_library(ONNXRUNTIME_LIB onnxruntime)
  find_path(ONNXRUNTIME_INCLUDE onnxruntime_cxx_api.h)

  if(NOT ONNXRUNTIME_LIB OR NOT ONNXRUNTIME_INCLUDE)
    message(STATUS "System ONNX Runtime not found. Fetching official ONNX Runtime C++ binaries...")
    include(FetchContent)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
      set(ONNX_URL "https://github.com/microsoft/onnxruntime/releases/download/v${ARISE_ONNXRUNTIME_VERSION}/onnxruntime-linux-aarch64-${ARISE_ONNXRUNTIME_VERSION}.tgz")
      set(ONNX_URL_HASH "SHA256=e1799098ebc054b370f6176a450f158720f297818c613e5dc99b92e2ec82346f")
    else()
      set(ONNX_URL "https://github.com/microsoft/onnxruntime/releases/download/v${ARISE_ONNXRUNTIME_VERSION}/onnxruntime-linux-x64-${ARISE_ONNXRUNTIME_VERSION}.tgz")
      set(ONNX_URL_HASH "SHA256=c3fddc4f139a045b0c4902c57410f0694f1c2fdf9b6939fbe38b1aeae7cd14ba")
    endif()
    FetchContent_Declare(
      onnxruntime_sdk
      URL ${ONNX_URL}
      URL_HASH ${ONNX_URL_HASH}
    )
    FetchContent_MakeAvailable(onnxruntime_sdk)
    set(ONNXRUNTIME_INCLUDE "${onnxruntime_sdk_SOURCE_DIR}/include")
    set(ONNXRUNTIME_LIB "${onnxruntime_sdk_SOURCE_DIR}/lib/libonnxruntime.so")
  endif()
endif()

if(BUILD_TESTING AND ARISE_USE_ONNX)
  add_executable(arise_onnxruntime_lsan_repro tests/onnxruntime_lsan_repro.cpp)
  target_compile_features(arise_onnxruntime_lsan_repro PRIVATE cxx_std_20)
  target_include_directories(arise_onnxruntime_lsan_repro PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_link_libraries(arise_onnxruntime_lsan_repro PRIVATE ${ONNXRUNTIME_LIB})
endif()

if(ARISE_USE_WHISPERCPP)
  # Pinned release: tag v1.7.1
  message(STATUS "ARISE: Fetching whisper.cpp (pinned tag v1.7.1)...")
  include(FetchContent)
  set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    whispercpp_sdk
    URL https://github.com/ggerganov/whisper.cpp/archive/refs/tags/v1.7.1.tar.gz
  )
  FetchContent_MakeAvailable(whispercpp_sdk)
  if(TARGET whisper)
    target_include_directories(whisper BEFORE PRIVATE "${whispercpp_sdk_SOURCE_DIR}/ggml/include" "${whispercpp_sdk_SOURCE_DIR}/include" "${whispercpp_sdk_SOURCE_DIR}")
  endif()
  set(WHISPERCPP_INCLUDE "${whispercpp_sdk_SOURCE_DIR}/include" "${whispercpp_sdk_SOURCE_DIR}/ggml/include" "${whispercpp_sdk_SOURCE_DIR}")
  set(WHISPERCPP_LIB whisper)
endif()

if(ARISE_USE_LLAMACPP)
  # Pinned release: tag b3800. whisper.cpp is configured
  # first because both projects use a target named ggml; this lets llama.cpp
  # consume the compatible ggml target instead of silently overriding it.
  message(STATUS "ARISE: Fetching llama.cpp (pinned tag b3800)...")
  include(FetchContent)
  set(LLAMA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(LLAMA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(LLAMA_BUILD_SERVER OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    llamacpp_sdk
    URL https://github.com/ggerganov/llama.cpp/archive/refs/tags/b3800.tar.gz
  )
  FetchContent_MakeAvailable(llamacpp_sdk)
  set(LLAMACPP_INCLUDE "${llamacpp_sdk_SOURCE_DIR}/include" "${llamacpp_sdk_SOURCE_DIR}/ggml/include")
  set(LLAMACPP_LIB llama)
endif()

if(ARISE_USE_RCLCPP)
  find_package(rclcpp REQUIRED)
endif()

add_library(arise_foundation INTERFACE)
add_library(arise::foundation ALIAS arise_foundation)
target_compile_features(arise_foundation INTERFACE cxx_std_20)
target_include_directories(arise_foundation
  INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    /usr/include)

add_executable(arised 
  src/main.cpp 
  src/fsm.cpp 
  src/safety.cpp
  src/contract.cpp
  src/calibration.cpp
  src/runtime.cpp
  src/thermal_predictor.cpp
  src/backend/backend_registry.cpp
  src/hardware/accelerator_inventory.cpp
  src/observability.cpp
  src/logger.cpp
  src/inference_manager.cpp
  src/backend/llama_engine.cpp
  src/policy_engine.cpp
  src/telemetry.cpp
  src/wal/plugin_manager.cpp
    src/wal/isolated_plugin.cpp
  src/sensors/sensor_provider.cpp
  src/action_executor.cpp
  src/diagnostics/fault_manager.cpp
  src/diagnostics/recovery_manager.cpp
  src/predictive/predictive_manager.cpp
  src/arbiter/cgroup_manager.cpp
  src/linux_sensor_provider.cpp
  src/ina219_provider.cpp
  src/third_party/sqlite3.c)

set_source_files_properties(src/third_party/sqlite3.c PROPERTIES COMPILE_FLAGS "-w")

# Worker process for plugins run with `plugin_isolation: process`.
add_executable(arise-plugin-host src/wal/plugin_host_main.cpp)
target_include_directories(arise-plugin-host PRIVATE include)
target_compile_features(arise-plugin-host PRIVATE cxx_std_20)
target_link_libraries(arise-plugin-host PRIVATE ${CMAKE_DL_LIBS} pthread)
add_dependencies(arised arise-plugin-host)

add_library(arise_plugin_cv SHARED src/plugins/cv/cv_plugin.cpp src/onnx_engine.cpp)
target_include_directories(arise_plugin_cv PRIVATE include)
target_compile_features(arise_plugin_cv PRIVATE cxx_std_20)
set_target_properties(arise_plugin_cv PROPERTIES PREFIX "")

if(ARISE_USE_WHISPERCPP)
add_library(arise_plugin_asr SHARED src/plugins/asr/asr_plugin.cpp src/backend/whisper_engine.cpp)
target_include_directories(arise_plugin_asr PRIVATE 
  include 
  ${WHISPERCPP_INCLUDE})
target_compile_features(arise_plugin_asr PRIVATE cxx_std_20)
set_target_properties(arise_plugin_asr PROPERTIES PREFIX "")
if(TARGET whisper)
  # Link targets, not an assumed FetchContent directory layout.  whisper
  # carries its actual ggml dependency, which may be shared with llama.cpp.
  target_link_libraries(arise_plugin_asr PRIVATE whisper)
endif()
endif()

add_library(arise_plugin_tts SHARED src/plugins/tts/tts_plugin.cpp src/backend/espeak_engine.cpp)
target_include_directories(arise_plugin_tts PRIVATE include)
target_compile_features(arise_plugin_tts PRIVATE cxx_std_20)
set_target_properties(arise_plugin_tts PROPERTIES PREFIX "")
target_link_libraries(arise_plugin_tts PRIVATE dl)

# Language-model workload plugin. Point ARISE_LLAMA_CPP_DIR at a llama.cpp
# checkout already built as shared libraries in its build/ directory.
set(ARISE_LLAMA_CPP_DIR "" CACHE PATH "Prebuilt llama.cpp for the language-model plugin")
if(ARISE_LLAMA_CPP_DIR)
  # arised links whisper.cpp's own, different ggml, whose symbols would
  # override the one this plugin needs and make every model fail to load.
  if(ARISE_USE_WHISPERCPP OR ARISE_USE_WHISPER OR ARISE_USE_LLAMACPP)
    message(FATAL_ERROR "ARISE_LLAMA_CPP_DIR cannot be combined with ARISE_USE_WHISPERCPP or ARISE_USE_LLAMACPP")
  endif()
  find_library(ARISE_LLM_LIBLLAMA llama PATHS ${ARISE_LLAMA_CPP_DIR}/build/bin NO_DEFAULT_PATH REQUIRED)
  find_library(ARISE_LLM_LIBGGML ggml PATHS ${ARISE_LLAMA_CPP_DIR}/build/bin NO_DEFAULT_PATH REQUIRED)
  find_library(ARISE_LLM_LIBGGML_BASE ggml-base PATHS ${ARISE_LLAMA_CPP_DIR}/build/bin NO_DEFAULT_PATH REQUIRED)
  add_library(arise_plugin_llm SHARED src/plugins/llm/llm_plugin.cpp)
  target_include_directories(arise_plugin_llm PRIVATE include
    ${ARISE_LLAMA_CPP_DIR}/include ${ARISE_LLAMA_CPP_DIR}/ggml/include)
  target_compile_features(arise_plugin_llm PRIVATE cxx_std_20)
  target_link_libraries(arise_plugin_llm PRIVATE
    ${ARISE_LLM_LIBLLAMA} ${ARISE_LLM_LIBGGML} ${ARISE_LLM_LIBGGML_BASE})
  # llama.cpp's own libraries carry a run path into their build tree. Loading
  # the ggml backends through the plugin lets an installed copy resolve them.
  find_library(ARISE_LLM_LIBGGML_CPU ggml-cpu PATHS ${ARISE_LLAMA_CPP_DIR}/build/bin NO_DEFAULT_PATH)
  if(ARISE_LLM_LIBGGML_CPU)
    target_link_options(arise_plugin_llm PRIVATE "-Wl,--no-as-needed")
    target_link_libraries(arise_plugin_llm PRIVATE ${ARISE_LLM_LIBGGML_CPU})
  endif()
  set_target_properties(arise_plugin_llm PROPERTIES PREFIX ""
    BUILD_RPATH ${ARISE_LLAMA_CPP_DIR}/build/bin
    INSTALL_RPATH "$ORIGIN/../llama:$ORIGIN/../..")
endif()

add_library(arise_plugin_nlp SHARED src/plugins/nlp/nlp_plugin.cpp src/onnx_engine.cpp)
target_include_directories(arise_plugin_nlp PRIVATE include)
target_compile_features(arise_plugin_nlp PRIVATE cxx_std_20)
set_target_properties(arise_plugin_nlp PROPERTIES PREFIX "")

add_library(arise_plugin_timeseries SHARED src/plugins/timeseries/timeseries_plugin.cpp src/onnx_engine.cpp)
target_include_directories(arise_plugin_timeseries PRIVATE include)
target_compile_features(arise_plugin_timeseries PRIVATE cxx_std_20)
set_target_properties(arise_plugin_timeseries PROPERTIES PREFIX "")

add_library(arise_plugin_anomaly SHARED src/plugins/anomaly/anomaly_plugin.cpp src/onnx_engine.cpp)
target_include_directories(arise_plugin_anomaly PRIVATE include)
target_compile_features(arise_plugin_anomaly PRIVATE cxx_std_20)
set_target_properties(arise_plugin_anomaly PROPERTIES PREFIX "")

add_library(arise_plugin_rl SHARED src/plugins/rl/rl_plugin.cpp src/onnx_engine.cpp)
target_include_directories(arise_plugin_rl PRIVATE include)
target_compile_features(arise_plugin_rl PRIVATE cxx_std_20)
set_target_properties(arise_plugin_rl PROPERTIES PREFIX "")

# A declarative robotics workload profile.  This intentionally contains no
# ROS 2/rclcpp/DDS implementation and therefore has no model/backend linkage.
add_library(arise_plugin_robotics SHARED src/plugins/robotics/robotics_plugin.cpp)
target_include_directories(arise_plugin_robotics PRIVATE include)
target_compile_features(arise_plugin_robotics PRIVATE cxx_std_20)
set_target_properties(arise_plugin_robotics PROPERTIES PREFIX "")

add_library(arise_plugin_sensor_fusion SHARED src/plugins/sensor_fusion/sensor_fusion_plugin.cpp)
target_include_directories(arise_plugin_sensor_fusion PRIVATE include)
target_compile_features(arise_plugin_sensor_fusion PRIVATE cxx_std_20)
set_target_properties(arise_plugin_sensor_fusion PROPERTIES PREFIX "")

if(ARISE_USE_ONNX)
  target_compile_definitions(arise_plugin_cv PRIVATE HAS_ONNX)
  target_include_directories(arise_plugin_cv PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_link_libraries(arise_plugin_cv PRIVATE ${ONNXRUNTIME_LIB})


  target_compile_definitions(arise_plugin_nlp PRIVATE HAS_ONNX)
  target_include_directories(arise_plugin_nlp PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_link_libraries(arise_plugin_nlp PRIVATE ${ONNXRUNTIME_LIB})

  target_compile_definitions(arise_plugin_timeseries PRIVATE HAS_ONNX)
  target_include_directories(arise_plugin_timeseries PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_link_libraries(arise_plugin_timeseries PRIVATE ${ONNXRUNTIME_LIB})

  target_compile_definitions(arise_plugin_anomaly PRIVATE HAS_ONNX)
  target_include_directories(arise_plugin_anomaly PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_link_libraries(arise_plugin_anomaly PRIVATE ${ONNXRUNTIME_LIB})

  target_compile_definitions(arise_plugin_rl PRIVATE HAS_ONNX)
  target_include_directories(arise_plugin_rl PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_link_libraries(arise_plugin_rl PRIVATE ${ONNXRUNTIME_LIB})
endif()

if(ARISE_USE_OPENCV)
  target_sources(arised PRIVATE src/camera_pipeline.cpp)
endif()
# ONNX is moved to arise_plugin_cv
if(ARISE_USE_LLAMACPP)
  # target_sources(arised PRIVATE src/llama_engine.cpp)
endif()
add_executable(arise::daemon ALIAS arised)
target_link_libraries(arised PRIVATE
  arise::foundation arise_project_options
  yaml-cpp::yaml-cpp spdlog::spdlog pthread dl)

add_executable(arise-fsm-cascade-demo
  src/fsm_cascade_demo.cpp
  src/fsm.cpp
  src/contract.cpp
  src/policy_engine.cpp
  src/logger.cpp)
target_link_libraries(arise-fsm-cascade-demo PRIVATE
  arise::foundation arise_project_options
  yaml-cpp::yaml-cpp spdlog::spdlog pthread)

# Terminal branding is presentation only and links no runtime code.
add_library(arise_branding STATIC src/branding/banner.cpp)
target_include_directories(arise_branding PUBLIC include)
target_compile_features(arise_branding PUBLIC cxx_std_20)
target_compile_definitions(arise_branding PRIVATE ARISE_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(arised PRIVATE arise_branding)

add_executable(arise-status src/cli_status.cpp)
target_link_libraries(arise-status PRIVATE arise::foundation arise_branding)

if(ARISE_USE_OPENCV)
  target_link_libraries(arised PRIVATE ${OpenCV_LIBS})
  target_include_directories(arised PRIVATE ${OpenCV_INCLUDE_DIRS})
  target_compile_definitions(arised PRIVATE HAS_OPENCV)
endif()
if(ARISE_USE_ONNX)
  target_sources(arised PRIVATE src/onnx_engine.cpp)
  target_compile_definitions(arised PRIVATE HAS_ONNX)
  target_include_directories(arised PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_link_libraries(arised PRIVATE ${ONNXRUNTIME_LIB})
  target_sources(arise_plugin_cv PRIVATE src/onnx_engine.cpp)
  target_link_libraries(arise_plugin_cv PRIVATE ${ONNXRUNTIME_LIB})
  target_include_directories(arise_plugin_cv PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_compile_definitions(arise_plugin_cv PRIVATE HAS_ONNX)
endif()
if(ARISE_USE_WHISPERCPP)
  target_sources(arised PRIVATE src/backend/whisper_engine.cpp)
  target_compile_definitions(arised PRIVATE HAS_WHISPER)
  target_include_directories(arised PRIVATE ${WHISPERCPP_INCLUDE})
  target_link_libraries(arised PRIVATE whisper)
endif()
target_sources(arised PRIVATE src/backend/espeak_engine.cpp)
target_compile_definitions(arised PRIVATE HAS_ESPEAK)
if(ARISE_USE_LLAMACPP)
  target_link_libraries(arised PRIVATE ${LLAMACPP_LIB})
  target_compile_definitions(arised PRIVATE HAS_LLAMACPP)
endif()
if(ARISE_USE_RCLCPP)
  target_link_libraries(arised PRIVATE rclcpp::rclcpp)
  target_compile_definitions(arised PRIVATE HAS_RCLCPP)
endif()

set_target_properties(arised PROPERTIES OUTPUT_NAME arised)
arise_enable_static_analysis(arised)

add_executable(arise-arbiterd src/arbiter/arbiterd_main.cpp src/arbiter/cgroup_manager.cpp)
target_link_libraries(arise-arbiterd PRIVATE arise::foundation spdlog::spdlog yaml-cpp::yaml-cpp)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

target_compile_definitions(arised PRIVATE
  ARISE_DEFAULT_CONFIG_DIR="${CMAKE_INSTALL_FULL_SYSCONFDIR}/arise"
  ARISE_DEFAULT_PLUGIN_DIR="${CMAKE_INSTALL_FULL_LIBDIR}/arise/plugins"
  ARISE_DEFAULT_MODEL_DIR="${CMAKE_INSTALL_FULL_LOCALSTATEDIR}/lib/arise/models"
  ARISE_DEFAULT_RUN_DIR="/run/arise")

target_compile_definitions(arise-status PRIVATE
  ARISE_DEFAULT_RUN_DIR="/run/arise")

# Installed binaries find the shared libraries installed beside them (ONNX
# Runtime lands in the libdir, which Debian's loader does not search by
# default). Without these the installed daemon fails to start.
# (Only the daemon needs it: the other executables do not link ONNX Runtime,
# and the host loads plugins that carry their own run path.)
set_target_properties(arised PROPERTIES INSTALL_RPATH "\$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
# whisper.cpp's libraries are installed without a run path of their own, and a
# DT_RUNPATH is not used for a library's own dependencies. The old-style
# DT_RPATH is, so the daemon and the ASR plugin use that.
target_link_options(arised PRIVATE -Wl,--disable-new-dtags)
if(TARGET arise_plugin_asr)
  set_target_properties(arise_plugin_asr PROPERTIES INSTALL_RPATH "\$ORIGIN/../..")
  target_link_options(arise_plugin_asr PRIVATE -Wl,--disable-new-dtags)
endif()
foreach(plugin arise_plugin_cv arise_plugin_nlp arise_plugin_timeseries arise_plugin_anomaly arise_plugin_rl)
  set_target_properties(${plugin} PROPERTIES INSTALL_RPATH "\$ORIGIN/../..")
endforeach()
install(TARGETS arise_foundation arised arise-status arise-arbiterd arise-plugin-host
  EXPORT ARISETargets
  RUNTIME_DEPENDENCY_SET arise_runtime_dependencies
  RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS
  arise_plugin_cv
  arise_plugin_tts
  arise_plugin_nlp
  arise_plugin_timeseries
  arise_plugin_anomaly
  arise_plugin_rl
  arise_plugin_robotics
  arise_plugin_sensor_fusion
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/arise/plugins)
if(ARISE_USE_WHISPERCPP)
  install(TARGETS arise_plugin_asr LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/arise/plugins)
endif()
if(ARISE_LLAMA_CPP_DIR)
  # Installed under the prefix: the service cannot see a checkout in /home.
  install(TARGETS arise_plugin_llm LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/arise/plugins)
  install(DIRECTORY ${ARISE_LLAMA_CPP_DIR}/build/bin/ DESTINATION ${CMAKE_INSTALL_LIBDIR}/arise/llama
    FILES_MATCHING PATTERN "libllama.so*" PATTERN "libggml*.so*")
  install(FILES configs/llm_workload.yaml DESTINATION ${ARISE_INSTALL_SYSCONFDIR}/arise)
  # llama.cpp's libraries carry a run path into the tree they were built in.
  # Point it at their own directory so the installed copy is self-contained.
  install(CODE "
    file(GLOB llama_libs \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}/arise/llama/*.so.*\")
    foreach(lib IN LISTS llama_libs)
      if(NOT IS_SYMLINK \"\${lib}\")
        file(READ_ELF \"\${lib}\" RUNPATH old_runpath)
        string(REPLACE \";\" \":\" old_runpath \"\${old_runpath}\")  # the list form uses ; for :
        if(old_runpath)
          file(RPATH_CHANGE FILE \"\${lib}\" OLD_RPATH \"\${old_runpath}\" NEW_RPATH \"\\\$ORIGIN\")
        endif()
      endif()
    endforeach()
  ")
endif()
# arised refuses installed plugins that do not match this list.
install(CODE "
  set(plugin_dir \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}/arise/plugins\")
  file(GLOB plugins \"\${plugin_dir}/*.so\")
  set(list \"\")
  foreach(plugin IN LISTS plugins)
    file(SHA256 \"\${plugin}\" hash)
    get_filename_component(name \"\${plugin}\" NAME)
    string(APPEND list \"\${hash}  \${name}\\n\")
  endforeach()
  file(WRITE \"\${plugin_dir}/trusted.sha256\" \"\${list}\")
")
if(NOT CMAKE_CROSSCOMPILING)
  install(RUNTIME_DEPENDENCY_SET arise_runtime_dependencies
    PRE_EXCLUDE_REGEXES "^linux-vdso\\.so" "^ld-linux.*"
    POST_EXCLUDE_REGEXES "^/lib/.*" "^/usr/lib/.*"
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
if(TARGET spdlog)
  install(TARGETS spdlog
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES configs/arise.env configs/arise.yaml configs/arise.cv.yaml DESTINATION ${ARISE_INSTALL_SYSCONFDIR}/arise)
install(DIRECTORY models/ DESTINATION ${ARISE_INSTALL_LOCALSTATEDIR}/lib/arise/models)
install(DIRECTORY tests/fixtures/ DESTINATION ${ARISE_INSTALL_LOCALSTATEDIR}/lib/arise/data)
configure_file(systemd/arised.service.in arised.service @ONLY)
# systemd unit and sysusers lookup paths are deliberately not tied to
# CMAKE_INSTALL_LIBDIR: Debian's multiarch library directory is not searched
# for either class of system resource.
set(ARISE_SYSTEMD_UNITDIR "lib/systemd/system" CACHE PATH
  "Systemd system-unit installation directory relative to the install prefix")
set(ARISE_SYSUSERSDIR "lib/sysusers.d" CACHE PATH
  "systemd-sysusers installation directory relative to the install prefix")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/arised.service"
  DESTINATION ${ARISE_SYSTEMD_UNITDIR})
install(FILES systemd/arise.slice
  DESTINATION ${ARISE_SYSTEMD_UNITDIR})
install(FILES systemd/arise.sysusers
  DESTINATION ${ARISE_SYSUSERSDIR}
  RENAME arise.conf)

install(PROGRAMS scripts/install.sh scripts/install_arise.sh
  DESTINATION ${CMAKE_INSTALL_DATADIR}/arise/scripts)
install(DIRECTORY scripts/init
  DESTINATION ${CMAKE_INSTALL_DATADIR}/arise/scripts)

configure_package_config_file(
  cmake/ARISEConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/ARISEConfig.cmake"
  INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ARISE")
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/ARISEConfigVersion.cmake"
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)
install(EXPORT ARISETargets
  FILE ARISETargets.cmake
  NAMESPACE arise::
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ARISE")
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/ARISEConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/ARISEConfigVersion.cmake"
  DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ARISE")

# CPack Packaging Configuration
set(CPACK_PACKAGE_NAME "arise")
set(CPACK_PACKAGE_VENDOR "ARISE Edge AI Team")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "ARISE Generic Edge AI Daemon & Adaptive Runtime")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_VERSION_MAJOR 2)
set(CPACK_PACKAGE_VERSION_MINOR 0)
set(CPACK_PACKAGE_VERSION_PATCH 0)
set(CPACK_PACKAGE_CONTACT "ARISE Team <support@arise-runtime.org>")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "arise")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/README.md")

set(CPACK_SET_DESTDIR ON)
set(CPACK_PACKAGING_INSTALL_PREFIX "/")
set(CPACK_GENERATOR "DEB;RPM;TGZ")

set(CPACK_PACKAGE_FILE_NAME "arise-${PROJECT_VERSION}-${CMAKE_SYSTEM_PROCESSOR}")

# Debian Packaging Rules
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "ARISE Edge AI Team <support@arise-runtime.org>")
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/arise-edge/arise")
if(CMAKE_CROSSCOMPILING)
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "arm64")
  set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6 (>= 2.27), libstdc++6 (>= 8)")
else()
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
endif()
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
  "${CMAKE_CURRENT_SOURCE_DIR}/systemd/conffiles;${CMAKE_CURRENT_SOURCE_DIR}/systemd/prerm;${CMAKE_CURRENT_SOURCE_DIR}/systemd/postinst;${CMAKE_CURRENT_SOURCE_DIR}/systemd/postrm")

# RPM Packaging Rules
set(CPACK_RPM_PACKAGE_SUMMARY "ARISE Generic Edge AI Daemon & Adaptive Runtime")
set(CPACK_RPM_PACKAGE_LICENSE "Apache-2.0")
set(CPACK_RPM_PACKAGE_GROUP "Applications/System")
set(CPACK_RPM_PACKAGE_AUTOREQPROV "yes")
set(CPACK_RPM_POST_INSTALL_SCRIPT_FILE "${CMAKE_CURRENT_SOURCE_DIR}/systemd/postinst")
set(CPACK_RPM_POST_UNINSTALL_SCRIPT_FILE "${CMAKE_CURRENT_SOURCE_DIR}/systemd/postrm")

include(CPack)
