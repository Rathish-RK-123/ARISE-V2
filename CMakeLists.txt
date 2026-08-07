cmake_minimum_required(VERSION 3.28)

project(ARISE
  VERSION 0.1.0
  DESCRIPTION "Adaptive Runtime for Inference Service Continuity at the Edge"
  LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(CTest)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ProjectOptions)
include(StaticAnalysis)
include(Dependencies)
include(Documentation)
include(Packaging)

option(ARISE_USE_OPENCV "Build with OpenCV support (CV workloads)" OFF)
option(ARISE_USE_ONNX "Build with ONNX Runtime backend" OFF)
option(ARISE_USE_LLAMACPP "Build with llama.cpp backend" OFF)
option(ARISE_USE_RCLCPP "Build with ROS2/rclcpp support" OFF)

if(ARISE_USE_OPENCV)
  find_package(OpenCV REQUIRED)
endif()
if(ARISE_USE_ONNX)
  find_library(ONNXRUNTIME_LIB onnxruntime)
  find_path(ONNXRUNTIME_INCLUDE onnxruntime_cxx_api.h)
endif()
if(ARISE_USE_LLAMACPP)
  find_library(LLAMACPP_LIB llama)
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
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

add_executable(arised 
  src/main.cpp 
  src/fsm.cpp 
  src/safety.cpp
  src/contract.cpp
  src/calibration.cpp
  src/logger.cpp
  src/inference_manager.cpp
  src/backend/llama_engine.cpp
  src/policy_engine.cpp
  src/telemetry.cpp
  src/wal/plugin_manager.cpp
  src/sensors/sensor_provider.cpp
  src/action_executor.cpp
  src/linux_sensor_provider.cpp
  src/ina219_provider.cpp)

add_library(arise_plugin_cv SHARED src/plugins/cv/cv_plugin.cpp)
target_include_directories(arise_plugin_cv PRIVATE include)
target_compile_features(arise_plugin_cv PRIVATE cxx_std_20)
set_target_properties(arise_plugin_cv PROPERTIES PREFIX "")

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
  yaml-cpp::yaml-cpp SQLite::SQLite3 spdlog::spdlog pthread dl)

if(ARISE_USE_OPENCV)
  target_link_libraries(arised PRIVATE ${OpenCV_LIBS})
  target_include_directories(arised PRIVATE ${OpenCV_INCLUDE_DIRS})
  target_compile_definitions(arised PRIVATE HAS_OPENCV)
endif()
if(ARISE_USE_ONNX)
  target_sources(arise_plugin_cv PRIVATE src/onnx_engine.cpp)
  target_link_libraries(arise_plugin_cv PRIVATE ${ONNXRUNTIME_LIB})
  target_include_directories(arise_plugin_cv PRIVATE ${ONNXRUNTIME_INCLUDE})
  target_compile_definitions(arise_plugin_cv PRIVATE HAS_ONNX)
endif()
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
