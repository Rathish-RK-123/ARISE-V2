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

  # Backend Abstraction tests
  add_executable(arise_backend_test
    backend_test.cpp
    ${PROJECT_SOURCE_DIR}/src/inference_manager.cpp
    ${PROJECT_SOURCE_DIR}/src/logger.cpp
    ${PROJECT_SOURCE_DIR}/src/contract.cpp)
  target_link_libraries(arise_backend_test PRIVATE
    arise::foundation arise_project_options GTest::gtest_main GTest::gmock
    spdlog::spdlog yaml-cpp::yaml-cpp pthread)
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
else()
  message(STATUS "GoogleTest not available: tests are not added. Install libgtest-dev or configure -DARISE_FETCH_GTEST=ON.")
endif()
