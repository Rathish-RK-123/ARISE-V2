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
  src/policy_engine.cpp
  src/telemetry.cpp
  src/linux_sensor_provider.cpp)
add_executable(arise::daemon ALIAS arised)
target_link_libraries(arised PRIVATE
  arise::foundation arise_project_options
  yaml-cpp::yaml-cpp SQLite::SQLite3 spdlog::spdlog pthread)
set_target_properties(arised PROPERTIES OUTPUT_NAME arised)
arise_enable_static_analysis(arised)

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
