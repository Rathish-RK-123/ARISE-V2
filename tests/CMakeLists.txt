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
  gtest_discover_tests(arise_contract_cal_test)

  add_executable(arise_config_resolution_test
    config_resolution_test.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_config_resolution_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main
    yaml-cpp::yaml-cpp spdlog::spdlog pthread)
  arise_enable_static_analysis(arise_config_resolution_test)
  gtest_discover_tests(arise_config_resolution_test)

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
    ${PROJECT_SOURCE_DIR}/src/contract.cpp)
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
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp)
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
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_plugin_manager_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
  arise_enable_static_analysis(arise_plugin_manager_test)
  gtest_discover_tests(arise_plugin_manager_test)

  add_executable(arise_non_cv_validation_test
    non_cv_validation_test.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_non_cv_validation_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
  arise_enable_static_analysis(arise_non_cv_validation_test)
  gtest_discover_tests(arise_non_cv_validation_test)

  add_executable(arise_integration_test
    integration_runtime_loop_test.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp
    ${PROJECT_SOURCE_DIR}/src/policy_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/fsm.cpp
    ${PROJECT_SOURCE_DIR}/src/telemetry.cpp
    ${PROJECT_SOURCE_DIR}/src/action_executor.cpp
    ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/sensors/sensor_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/linux_sensor_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/ina219_provider.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_integration_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread dl)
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

  add_executable(arise_asr_test
    asr_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/asr/asr_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/backend/whisper_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_include_directories(arise_asr_test PRIVATE 
    ${PROJECT_SOURCE_DIR}/include 
    ${PROJECT_SOURCE_DIR}/build/_deps/whispercpp_sdk-src/include
    ${PROJECT_SOURCE_DIR}/build/_deps/whispercpp_sdk-src/ggml/include)
  target_link_libraries(arise_asr_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  target_link_libraries(arise_asr_test PRIVATE 
    ${CMAKE_BINARY_DIR}/_deps/whispercpp_sdk-build/src/libwhisper.so
    ${CMAKE_BINARY_DIR}/_deps/whispercpp_sdk-build/ggml/src/libggml.so)
  arise_enable_static_analysis(arise_asr_test)
  gtest_discover_tests(arise_asr_test)

  add_executable(arise_tts_test
    tts_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/tts/tts_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp)
  target_link_libraries(arise_tts_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  if(ARISE_USE_ONNX)
    target_compile_definitions(arise_tts_test PRIVATE HAS_ONNX)
    target_include_directories(arise_tts_test PRIVATE ${ONNXRUNTIME_INCLUDE})
    target_link_libraries(arise_tts_test PRIVATE ${ONNXRUNTIME_LIB})
  endif()
  arise_enable_static_analysis(arise_tts_test)
  gtest_discover_tests(arise_tts_test)

  add_executable(arise_nlp_test
    nlp_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/nlp/nlp_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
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
  gtest_discover_tests(arise_nlp_test)

  add_executable(arise_timeseries_test
    timeseries_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/timeseries/timeseries_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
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
  gtest_discover_tests(arise_timeseries_test)

  add_executable(arise_anomaly_test
    anomaly_test.cpp
    ${PROJECT_SOURCE_DIR}/src/plugins/anomaly/anomaly_plugin.cpp
    ${PROJECT_SOURCE_DIR}/src/onnx_engine.cpp
    ${PROJECT_SOURCE_DIR}/src/wal/plugin_manager.cpp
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
  gtest_discover_tests(arise_anomaly_test)

  add_executable(arise_arbiter_test
    arbiter_test.cpp)
  target_link_libraries(arise_arbiter_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog pthread dl)
  arise_enable_static_analysis(arise_arbiter_test)
  gtest_discover_tests(arise_arbiter_test)
else()
  message(STATUS "GoogleTest not available: tests are not added. Install libgtest-dev or configure -DARISE_FETCH_GTEST=ON.")
endif()
