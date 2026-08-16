cmake_minimum_required(VERSION 3.28)

project(ARISE
  VERSION 0.1.0
  DESCRIPTION "Adaptive Runtime for Inference Service Continuity at the Edge"
  LANGUAGES CXX C)

include(GNUInstallDirs)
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
  src/logger.cpp
  src/inference_manager.cpp
  src/backend/llama_engine.cpp
  src/policy_engine.cpp
  src/telemetry.cpp
  src/wal/plugin_manager.cpp
  src/sensors/sensor_provider.cpp
  src/action_executor.cpp
  src/linux_sensor_provider.cpp
  src/ina219_provider.cpp
  src/third_party/sqlite3.c)

set_source_files_properties(src/third_party/sqlite3.c PROPERTIES COMPILE_FLAGS "-w")

add_library(arise_plugin_cv SHARED src/plugins/cv/cv_plugin.cpp src/onnx_engine.cpp)
target_include_directories(arise_plugin_cv PRIVATE include)
target_compile_features(arise_plugin_cv PRIVATE cxx_std_20)
set_target_properties(arise_plugin_cv PROPERTIES PREFIX "")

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


add_library(arise_plugin_tts SHARED src/plugins/tts/tts_plugin.cpp src/backend/espeak_engine.cpp)
target_include_directories(arise_plugin_tts PRIVATE include)
target_compile_features(arise_plugin_tts PRIVATE cxx_std_20)
set_target_properties(arise_plugin_tts PROPERTIES PREFIX "")
target_link_libraries(arise_plugin_tts PRIVATE dl)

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

add_executable(arise-status src/cli_status.cpp)
target_link_libraries(arise-status PRIVATE arise::foundation)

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

add_executable(arise-arbiterd src/arbiter/arbiterd_main.cpp)
target_link_libraries(arise-arbiterd PRIVATE arise::foundation spdlog::spdlog yaml-cpp::yaml-cpp)
arise_enable_static_analysis(arise-arbiterd)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

install(TARGETS arise_foundation arised
  EXPORT ARISETargets
  RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES configs/arise.env DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/arise)
configure_file(systemd/arised.service.in arised.service @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/arised.service"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/systemd/system)

install(PROGRAMS scripts/install.sh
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

include(CPack)
