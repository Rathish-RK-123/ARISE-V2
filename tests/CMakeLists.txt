if(TARGET GTest::gtest_main)
  include(GoogleTest)

  add_executable(arise_version_test version_test.cpp phase1_test.cpp ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_version_test PRIVATE arise::foundation arise_project_options GTest::gtest_main spdlog::spdlog)
  arise_enable_static_analysis(arise_version_test)
  gtest_discover_tests(arise_version_test)

  # FSM and SafetyLayer tests
  add_executable(arise_fsm_safety_test
    fsm_safety_test.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/safety.cpp
    ${PROJECT_SOURCE_DIR}/src/sensors/sensor_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_fsm_safety_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main spdlog::spdlog pthread)
  arise_enable_static_analysis(arise_fsm_safety_test)
  gtest_discover_tests(arise_fsm_safety_test)

  # ContractParser and CalibrationModule tests
  add_executable(arise_contract_cal_test
    contract_calibration_test.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/calibration.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_contract_cal_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main
    yaml-cpp::yaml-cpp SQLite::SQLite3 spdlog::spdlog pthread)
  arise_enable_static_analysis(arise_contract_cal_test)
  # These suites share files in the working directory; do not run them in parallel.
  gtest_discover_tests(arise_contract_cal_test PROPERTIES RESOURCE_LOCK shared_test_files)

  add_executable(arise_config_resolution_test
    config_resolution_test.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_config_resolution_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main
    yaml-cpp::yaml-cpp spdlog::spdlog pthread)
  arise_enable_static_analysis(arise_config_resolution_test)
  # These suites share files in the working directory; do not run them in parallel.
  gtest_discover_tests(arise_config_resolution_test PROPERTIES RESOURCE_LOCK shared_test_files)

  add_executable(arise_backend_test
    backend_test.cpp
    ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/backend/llama_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp)
  target_link_libraries(arise_backend_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread)
  if(ARISE_USE_ONNX)
    target_compile_definitions(arise_backend_test PRIVATE HAS_ONNX)
    target_include_directories(arise_backend_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_backend_test PRIVATE ${ONNXRUNTIME_LIB})
  endif()
  arise_enable_static_analysis(arise_backend_test)
  gtest_discover_tests(arise_backend_test)

  # Policy Engine tests
  add_executable(arise_policy_test
    policy_test.cpp
    ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/diagnostics/fault_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/diagnostics/recovery_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/predictive/predictive_manager.cpp)
  target_link_libraries(arise_policy_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread)
  arise_enable_static_analysis(arise_policy_test)
  gtest_discover_tests(arise_policy_test)

  # Telemetry tests
  add_executable(arise_telemetry_test
    telemetry_test.cpp
    ${PROJECT_SOURCE_DIR}/src/telemetry.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_telemetry_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread)
  arise_enable_static_analysis(arise_telemetry_test)
  gtest_discover_tests(arise_telemetry_test)

  # Sensor Discovery tests
  add_executable(arise_sensor_discovery_test
    sensor_discovery_test.cpp
    ${PROJECT_SOURCE_DIR}/src/sensors/sensor_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_sensor_discovery_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread)
  arise_enable_static_analysis(arise_sensor_discovery_test)
  gtest_discover_tests(arise_sensor_discovery_test)

  # WAL tests
  add_executable(arise_wal_test
    wal_test.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp)
  target_link_libraries(arise_wal_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread)
  arise_enable_static_analysis(arise_wal_test)
  gtest_discover_tests(arise_wal_test)
  # Plugin Manager tests
  add_library(dummy_plugin MODULE dummy_plugin.cpp)
  set_target_properties(dummy_plugin PROPERTIES PREFIX "")
  target_include_directories(dummy_plugin PRIVATE ${PROJECT_SOURCE_DIR}/include)
  
  add_library(bad_plugin_symbols MODULE bad_plugin_symbols.cpp)
  set_target_properties(bad_plugin_symbols PROPERTIES PREFIX "")
  target_include_directories(bad_plugin_symbols PRIVATE ${PROJECT_SOURCE_DIR}/include)
  
  add_library(bad_plugin_version MODULE bad_plugin_version.cpp)
  set_target_properties(bad_plugin_version PROPERTIES PREFIX "")
  target_include_directories(bad_plugin_version PRIVATE ${PROJECT_SOURCE_DIR}/include)

  add_library(bad_plugin_abi MODULE bad_plugin_abi.cpp)
  set_target_properties(bad_plugin_abi PROPERTIES PREFIX "")
  target_include_directories(bad_plugin_abi PRIVATE ${PROJECT_SOURCE_DIR}/include)

  add_library(duplicate_plugin MODULE duplicate_plugin.cpp)
  set_target_properties(duplicate_plugin PROPERTIES PREFIX "")
  target_include_directories(duplicate_plugin PRIVATE ${PROJECT_SOURCE_DIR}/include)

  add_library(non_cv_plugin MODULE non_cv_plugin.cpp ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp)
  set_target_properties(non_cv_plugin PROPERTIES PREFIX "")
  target_include_directories(non_cv_plugin PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_link_libraries(non_cv_plugin PRIVATE arise::foundation arise_project_options)
  if(ARISE_USE_ONNX)
    target_compile_definitions(non_cv_plugin PRIVATE HAS_ONNX)
    target_include_directories(non_cv_plugin PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(non_cv_plugin PRIVATE ${ONNXRUNTIME_LIB})
  endif()

  add_executable(arise_plugin_manager_test
    plugin_manager_test.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_plugin_manager_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
  add_dependencies(arise_plugin_manager_test arise_plugin_cv arise-plugin-host)
  target_compile_definitions(arise_plugin_manager_test PRIVATE
    ARISE_CV_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_cv>"
    ARISE_PLUGIN_HOST_PATH="$<TARGET_FILE:arise-plugin-host>")
  arise_enable_static_analysis(arise_plugin_manager_test)
  # These suites share files in the working directory; do not run them in parallel.
  gtest_discover_tests(arise_plugin_manager_test PROPERTIES RESOURCE_LOCK shared_test_files)

  add_executable(arise_plugin_input_contract_test
    plugin_input_contract_test.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_plugin_input_contract_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
  add_dependencies(arise_plugin_input_contract_test
    arise_plugin_tts arise_plugin_nlp arise_plugin_timeseries
    arise_plugin_anomaly arise_plugin_rl arise_plugin_robotics arise_plugin_sensor_fusion)
  target_compile_definitions(arise_plugin_input_contract_test PRIVATE
    ARISE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    ARISE_PLUGIN_DIR="$<TARGET_FILE_DIR:arise_plugin_timeseries>")
  if(ARISE_USE_WHISPERCPP)
    add_dependencies(arise_plugin_input_contract_test arise_plugin_asr)
    target_compile_definitions(arise_plugin_input_contract_test PRIVATE HAS_WHISPER)
  endif()
  arise_enable_static_analysis(arise_plugin_input_contract_test)
  gtest_discover_tests(arise_plugin_input_contract_test)

  add_executable(arise_non_cv_validation_test
    non_cv_validation_test.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp
    ${PROJECT_SOURCE_DIR}/src/diagnostics/fault_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/diagnostics/recovery_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/predictive/predictive_manager.cpp)
  target_link_libraries(arise_non_cv_validation_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
  arise_enable_static_analysis(arise_non_cv_validation_test)
  # These suites share files in the working directory; do not run them in parallel.
  gtest_discover_tests(arise_non_cv_validation_test PROPERTIES RESOURCE_LOCK shared_test_files)

  add_executable(arise_integration_test
    integration_runtime_loop_test.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/telemetry.cpp
    ${PROJECT_SOURCE_DIR}/src/action_executor.cpp
    ${PROJECT_SOURCE_DIR}/src/arbiter/cgroup_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/sensors/sensor_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/linux_sensor_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/ina219_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/hardware/accelerator_inventory.cpp
    ${PROJECT_SOURCE_DIR}/src/observability.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp
    ${PROJECT_SOURCE_DIR}/src/diagnostics/fault_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/diagnostics/recovery_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/predictive/predictive_manager.cpp)
  target_link_libraries(arise_integration_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
  add_dependencies(arise_integration_test arise_plugin_timeseries)
  target_compile_definitions(arise_integration_test PRIVATE
    ARISE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    ARISE_TIMESERIES_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_timeseries>")
  if(ARISE_USE_ONNX)
    target_compile_definitions(arise_integration_test PRIVATE HAS_ONNX)
    target_include_directories(arise_integration_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_integration_test PRIVATE ${ONNXRUNTIME_LIB})
  endif()
  arise_enable_static_analysis(arise_integration_test)
  gtest_discover_tests(arise_integration_test)

  add_executable(arise_synthetic_plugin_fsm_test
    synthetic_plugin_fsm_test.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_synthetic_plugin_fsm_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  arise_enable_static_analysis(arise_synthetic_plugin_fsm_test)
  gtest_discover_tests(arise_synthetic_plugin_fsm_test)

  if(ARISE_USE_WHISPERCPP)
  add_executable(arise_asr_test
    asr_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/asr/asr_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/backend/whisper_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_include_directories(arise_asr_test PRIVATE 
    ${PROJECT_SOURCE_DIR}/include 
    ${WHISPERCPP_INCLUDE})
  target_link_libraries(arise_asr_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  if(TARGET whisper)
    target_link_libraries(arise_asr_test PRIVATE whisper)
  endif()
  arise_enable_static_analysis(arise_asr_test)
  gtest_discover_tests(arise_asr_test)
  endif()

  add_executable(arise_tts_test
    tts_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/tts/tts_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/backend/espeak_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_tts_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  arise_enable_static_analysis(arise_tts_test)
  add_dependencies(arise_tts_test arise_plugin_tts)
  gtest_discover_tests(arise_tts_test)

  add_executable(arise_nlp_test
    nlp_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/nlp/nlp_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_nlp_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  if(ARISE_USE_ONNX)
    target_compile_definitions(arise_nlp_test PRIVATE HAS_ONNX)
    target_include_directories(arise_nlp_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_nlp_test PRIVATE ${ONNXRUNTIME_LIB})
  endif()
  arise_enable_static_analysis(arise_nlp_test)
  add_dependencies(arise_nlp_test arise_plugin_nlp)
  gtest_discover_tests(arise_nlp_test)

  add_executable(arise_timeseries_test
    timeseries_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/timeseries/timeseries_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_timeseries_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  if(ARISE_USE_ONNX)
    target_compile_definitions(arise_timeseries_test PRIVATE HAS_ONNX)
    target_include_directories(arise_timeseries_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_timeseries_test PRIVATE ${ONNXRUNTIME_LIB})
  endif()
  arise_enable_static_analysis(arise_timeseries_test)
  add_dependencies(arise_timeseries_test arise_plugin_timeseries)
  target_compile_definitions(arise_timeseries_test PRIVATE
    ARISE_TIMESERIES_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_timeseries>")
  gtest_discover_tests(arise_timeseries_test)

  add_executable(arise_anomaly_test
    anomaly_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/anomaly/anomaly_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_anomaly_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  if(ARISE_USE_ONNX)
    target_compile_definitions(arise_anomaly_test PRIVATE HAS_ONNX)
    target_include_directories(arise_anomaly_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_anomaly_test PRIVATE ${ONNXRUNTIME_LIB})
  endif()
  arise_enable_static_analysis(arise_anomaly_test)
  add_dependencies(arise_anomaly_test arise_plugin_anomaly)
  target_compile_definitions(arise_anomaly_test PRIVATE
    ARISE_ANOMALY_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_anomaly>")
  gtest_discover_tests(arise_anomaly_test)

  add_executable(arise_rl_test
    rl_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/rl/rl_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_rl_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  if(ARISE_USE_ONNX)
    target_compile_definitions(arise_rl_test PRIVATE HAS_ONNX)
    target_include_directories(arise_rl_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_rl_test PRIVATE ${ONNXRUNTIME_LIB})
  endif()
  arise_enable_static_analysis(arise_rl_test)
  add_dependencies(arise_rl_test arise_plugin_rl)
  target_compile_definitions(arise_rl_test PRIVATE
    ARISE_RL_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_rl>")
  gtest_discover_tests(arise_rl_test)

  add_executable(arise_robotics_test
    robotics_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/robotics/robotics_plugin.cpp)
  target_link_libraries(arise_robotics_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    pthread dl)
  arise_enable_static_analysis(arise_robotics_test)
  add_dependencies(arise_robotics_test arise_plugin_robotics)
  target_compile_definitions(arise_robotics_test PRIVATE
    ARISE_ROBOTICS_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_robotics>")
  gtest_discover_tests(arise_robotics_test)

  add_executable(arise_sensor_fusion_test
    sensor_fusion_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/sensor_fusion/sensor_fusion_plugin.cpp)
  target_link_libraries(arise_sensor_fusion_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    pthread dl)
  arise_enable_static_analysis(arise_sensor_fusion_test)
  add_dependencies(arise_sensor_fusion_test arise_plugin_sensor_fusion)
  target_compile_definitions(arise_sensor_fusion_test PRIVATE
    ARISE_SENSOR_FUSION_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_sensor_fusion>")
  gtest_discover_tests(arise_sensor_fusion_test)

  add_executable(arise_arbiter_test
    arbiter_test.cpp
    ${PROJECT_SOURCE_DIR}/src/arbiter/cgroup_manager.cpp)
  target_link_libraries(arise_arbiter_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  arise_enable_static_analysis(arise_arbiter_test)
  gtest_discover_tests(arise_arbiter_test)

  if(ARISE_USE_ONNX)
    add_executable(arise_runtime_test
      phase3_runtime_test.cpp
      ${PROJECT_SOURCE_DIR}/src/runtime.cpp
      ${PROJECT_SOURCE_DIR}/src/thermal_predictor.cpp
      ${PROJECT_SOURCE_DIR}/src/backend/backend_registry.cpp
      ${PROJECT_SOURCE_DIR}/src/hardware/accelerator_inventory.cpp
      ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/backend/espeak_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/linux_sensor_provider.cpp
      ${PROJECT_SOURCE_DIR}/src/sensors/sensor_provider.cpp
      ${PROJECT_SOURCE_DIR}/src/contract.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp)
    target_compile_definitions(arise_runtime_test PRIVATE
      HAS_ONNX
      HAS_ESPEAK
      ARISE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    target_include_directories(arise_runtime_test PRIVATE
      ${ONNXRUNTIME_INCLUDE}
      ${WHISPERCPP_INCLUDE})
    target_link_libraries(arise_runtime_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main
      yaml-cpp::yaml-cpp spdlog::spdlog pthread dl ${ONNXRUNTIME_LIB})
    if(ARISE_USE_WHISPERCPP)
      target_sources(arise_runtime_test PRIVATE ${PROJECT_SOURCE_DIR}/src/backend/whisper_engine.cpp)
      target_compile_definitions(arise_runtime_test PRIVATE HAS_WHISPER)
      target_link_libraries(arise_runtime_test PRIVATE whisper)
    endif()
    arise_enable_static_analysis(arise_runtime_test)
    gtest_discover_tests(arise_runtime_test)

    add_executable(arise_production_foundation_test
      production_foundation_test.cpp
      ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp)
    target_link_libraries(arise_production_foundation_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main GTest::gmock
      spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
    arise_enable_static_analysis(arise_production_foundation_test)
    gtest_discover_tests(arise_production_foundation_test)

    add_executable(arise_hardware_discovery_test
      hardware_discovery_test.cpp
      ${PROJECT_SOURCE_DIR}/src/hardware/accelerator_inventory.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp)
    target_link_libraries(arise_hardware_discovery_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main GTest::gmock
      spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
    arise_enable_static_analysis(arise_hardware_discovery_test)
    gtest_discover_tests(arise_hardware_discovery_test)

    add_executable(arise_observability_test
      observability_test.cpp
      ${PROJECT_SOURCE_DIR}/src/observability.cpp
      ${PROJECT_SOURCE_DIR}/src/hardware/accelerator_inventory.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp)
    target_link_libraries(arise_observability_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main GTest::gmock
      spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
    arise_enable_static_analysis(arise_observability_test)
    gtest_discover_tests(arise_observability_test)

    add_executable(arise_production_packaging_test
      production_packaging_test.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp)
    target_link_libraries(arise_production_packaging_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main GTest::gmock
      spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
    target_compile_definitions(arise_production_packaging_test PRIVATE
      ARISE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    arise_enable_static_analysis(arise_production_packaging_test)
    gtest_discover_tests(arise_production_packaging_test)
  endif()
  if(ARISE_USE_ONNX)
    add_executable(arise_stability_test
      stability_regression_test.cpp
      ${PROJECT_SOURCE_DIR}/src/action_executor.cpp
      ${PROJECT_SOURCE_DIR}/src/arbiter/cgroup_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/backend/llama_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/calibration.cpp
      ${PROJECT_SOURCE_DIR}/src/contract.cpp
      ${PROJECT_SOURCE_DIR}/src/fsm.cpp
      ${PROJECT_SOURCE_DIR}/src/hardware/accelerator_inventory.cpp
      ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp
      ${PROJECT_SOURCE_DIR}/src/observability.cpp
      ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/sensors/sensor_provider.cpp
      ${PROJECT_SOURCE_DIR}/src/telemetry.cpp
      ${PROJECT_SOURCE_DIR}/src/third_party/sqlite3.c
      ${PROJECT_SOURCE_DIR}/src/diagnostics/fault_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/diagnostics/recovery_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/predictive/predictive_manager.cpp)
    add_dependencies(arise_stability_test arise_plugin_timeseries)
    target_compile_definitions(arise_stability_test PRIVATE HAS_ONNX ARISE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
      ARISE_TIMESERIES_PLUGIN="$<TARGET_FILE:arise_plugin_timeseries>")
    target_include_directories(arise_stability_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_stability_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main
      yaml-cpp::yaml-cpp spdlog::spdlog pthread dl ${ONNXRUNTIME_LIB})
    gtest_discover_tests(arise_stability_test)
  endif()
  if(ARISE_USE_ONNX)
    add_executable(arise_fault_recovery_test fault_recovery_test.cpp
      ${PROJECT_SOURCE_DIR}/src/action_executor.cpp
      ${PROJECT_SOURCE_DIR}/src/arbiter/cgroup_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/backend/llama_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/calibration.cpp
      ${PROJECT_SOURCE_DIR}/src/contract.cpp
      ${PROJECT_SOURCE_DIR}/src/fsm.cpp
      ${PROJECT_SOURCE_DIR}/src/hardware/accelerator_inventory.cpp
      ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp
      ${PROJECT_SOURCE_DIR}/src/observability.cpp
      ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/sensors/sensor_provider.cpp
      ${PROJECT_SOURCE_DIR}/src/telemetry.cpp
      ${PROJECT_SOURCE_DIR}/src/third_party/sqlite3.c
      ${PROJECT_SOURCE_DIR}/src/diagnostics/fault_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/diagnostics/recovery_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/predictive/predictive_manager.cpp)
    target_compile_definitions(arise_fault_recovery_test PRIVATE HAS_ONNX)
    target_include_directories(arise_fault_recovery_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_fault_recovery_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main spdlog::spdlog yaml-cpp::yaml-cpp pthread dl
      ${ONNXRUNTIME_LIB})
    gtest_discover_tests(arise_fault_recovery_test)

    add_executable(arise_predictive_test predictive_test.cpp
      ${PROJECT_SOURCE_DIR}/src/diagnostics/fault_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/predictive/predictive_manager.cpp
      ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
      ${PROJECT_SOURCE_DIR}/src/fsm.cpp
      ${PROJECT_SOURCE_DIR}/src/logger.cpp)
    target_link_libraries(arise_predictive_test PRIVATE
      arise::foundation arise_project_options GTest::gtest_main spdlog::spdlog yaml-cpp::yaml-cpp pthread)
    gtest_discover_tests(arise_predictive_test)

    # Test-only plugin, kept in its own directory so nothing else discovers it.
    add_library(arise_plugin_fault_injection SHARED fault_injection_plugin.cpp)
    target_include_directories(arise_plugin_fault_injection PRIVATE ${PROJECT_SOURCE_DIR}/include)
    set_target_properties(arise_plugin_fault_injection PROPERTIES PREFIX ""
      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fault_plugin)
    add_executable(arise_recovery_daemon_test recovery_daemon_test.cpp)
    add_dependencies(arise_recovery_daemon_test arised arise_plugin_fault_injection)
    target_compile_definitions(arise_recovery_daemon_test PRIVATE
      ARISE_DAEMON_PATH="$<TARGET_FILE:arised>"
      ARISE_FAULT_PLUGIN_DIR="$<TARGET_FILE_DIR:arise_plugin_fault_injection>")
    target_link_libraries(arise_recovery_daemon_test PRIVATE arise_project_options GTest::gtest_main pthread)
    gtest_discover_tests(arise_recovery_daemon_test PROPERTIES TIMEOUT 120)

    add_executable(arise_multi_workload_test multi_workload_test.cpp)
    add_dependencies(arise_multi_workload_test arised arise-plugin-host arise_plugin_fault_injection)
    target_compile_definitions(arise_multi_workload_test PRIVATE
      ARISE_DAEMON_PATH="$<TARGET_FILE:arised>"
      ARISE_FAULT_PLUGIN_DIR="$<TARGET_FILE_DIR:arise_plugin_fault_injection>")
    target_link_libraries(arise_multi_workload_test PRIVATE arise_project_options GTest::gtest_main pthread)
    gtest_discover_tests(arise_multi_workload_test PROPERTIES TIMEOUT 180)
  endif()

  # Packaging regression: an installed tree must run without the build tree.
  add_test(NAME InstalledLayout.IsSelfContained
    COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR} -DWORK_DIR=${CMAKE_BINARY_DIR}/installed-layout-check
            -P ${CMAKE_CURRENT_SOURCE_DIR}/installed_layout_check.cmake)
  set_tests_properties(InstalledLayout.IsSelfContained PROPERTIES TIMEOUT 300 RESOURCE_LOCK install_tree)

  add_executable(arise_banner_test banner_test.cpp)
  target_link_libraries(arise_banner_test PRIVATE arise_branding arise_project_options GTest::gtest_main)
  gtest_discover_tests(arise_banner_test)

# Language-model plugin: only when it is built (-DARISE_LLAMA_CPP_DIR). The
# model-driven cases skip unless ARISE_LLM_TEST_MODEL names a GGUF file.
if(TARGET arise_plugin_llm)
  add_executable(arise_llm_plugin_test llm_plugin_test.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/isolated_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_llm_plugin_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
  add_dependencies(arise_llm_plugin_test arise_plugin_llm arise-plugin-host)
  target_compile_definitions(arise_llm_plugin_test PRIVATE
    ARISE_LLM_PLUGIN_PATH="$<TARGET_FILE:arise_plugin_llm>"
    ARISE_PLUGIN_HOST_PATH="$<TARGET_FILE:arise-plugin-host>")
  gtest_discover_tests(arise_llm_plugin_test PROPERTIES TIMEOUT 600)
endif()

else()
  message(STATUS "GoogleTest not available: tests are not added. Install libgtest-dev or configure -DARISE_FETCH_GTEST=ON.")
endif()

