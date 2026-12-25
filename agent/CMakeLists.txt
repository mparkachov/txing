cmake_minimum_required(VERSION 3.24)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../release/versions/agent" AGENT_RELEASE_VERSION LIMIT_COUNT 1)
project(txing_agent VERSION "${AGENT_RELEASE_VERSION}" LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(CTest)
include(FetchContent)
set(AGENT_BUILD_TESTING "${BUILD_TESTING}")
set(BUILD_TESTING OFF CACHE BOOL "Dependency tests" FORCE)
set(BUILD_ONLY "iot;iot-data;lambda-microvms;scheduler;ssm;bedrock-agentcore" CACHE STRING "AWS clients" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "AWS tests")
set(AUTORUN_UNIT_TESTS OFF CACHE BOOL "AWS tests")
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Static AWS SDK")
set(MINIMIZE_SIZE ON CACHE BOOL "Minimize AWS SDK")
set(ENABLE_UNITY_BUILD ON CACHE BOOL "AWS unity builds")
set(AWS_USE_CRYPTO_SHARED_LIBS ON CACHE BOOL "Use the same system crypto as KVS")
set(S2N_USE_CRYPTO_SHARED_LIBS ON CACHE BOOL "Use system crypto for s2n")
# aws-c-io otherwise prefers an installed s2n package over the pinned CRT
# submodule. That package can use a different crypto ABI (Homebrew uses AWS-LC).
set(CMAKE_DISABLE_FIND_PACKAGE_s2n ON)
# Pin both the release and its immutable commit, including recursive CRT pins.
FetchContent_Declare(aws_sdk
  GIT_REPOSITORY https://github.com/aws/aws-sdk-cpp.git
  GIT_TAG 1.11.913
  GIT_SHALLOW TRUE
  GIT_SUBMODULES_RECURSE TRUE)
FetchContent_MakeAvailable(aws_sdk)
set(BUILD_TESTING "${AGENT_BUILD_TESTING}" CACHE BOOL "Agent tests" FORCE)
execute_process(COMMAND git -C "${aws_sdk_SOURCE_DIR}" rev-parse HEAD
  OUTPUT_VARIABLE aws_sdk_revision OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT aws_sdk_revision STREQUAL "269ff2277f247d78526414b5052729844532362e")
  message(FATAL_ERROR "AWS SDK source does not match the pinned commit")
endif()
find_package(Threads REQUIRED)
add_library(agent_cloud_core src/aws.cpp src/activation.cpp src/controller.cpp src/controller_shadow.cpp src/cloud.cpp src/reconcile.cpp src/runtime_sample.cpp)
target_include_directories(agent_cloud_core PUBLIC include)
target_link_libraries(agent_cloud_core PUBLIC aws-cpp-sdk-core aws-cpp-sdk-iot aws-cpp-sdk-iot-data aws-cpp-sdk-lambda-microvms Threads::Threads)
target_compile_options(agent_cloud_core PRIVATE -Wall -Wextra -Wpedantic)
add_library(agent_core src/core.cpp src/discovery.cpp src/parameter_inventory.cpp src/parameter_tools.cpp src/harness_stream.cpp src/harness_tools.cpp src/harness_provider.cpp src/harness_conversation.cpp src/credentials.cpp src/kvs.cpp src/peer.cpp src/conversation_master.cpp src/local_conversation.cpp
            src/conversation_auth.cpp src/microvm.cpp src/microvm_server.cpp src/manual.cpp src/attach.cpp
            src/live_poc.cpp src/live_poc_events.cpp src/live_video.cpp src/live_direct.cpp)
target_include_directories(agent_core PUBLIC include)
target_link_libraries(agent_core PUBLIC agent_cloud_core Threads::Threads PRIVATE aws-cpp-sdk-ssm aws-cpp-sdk-bedrock-agentcore)
include(../devices/common/kvs/cmake/AwsKvsWebRtc.cmake)
txing_link_kvs_sdk(agent_core)
# Apply the agent fixes to its private checkout of the pinned SDK.
# CMake 3.27+ uses a separate patch step for UPDATE_DISCONNECTED builds.
# Depending on the normal patch step would force an update/rebuild every time.
set(agent_kvs_patch_step patch)
if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.27)
  set(agent_kvs_patch_step patch_disconnected)
endif()
ExternalProject_Add_Step(txing_aws_kvs_webrtc_sdk agent_signaling_fixes
  COMMAND "${CMAKE_COMMAND}"
    "-DSDK_SOURCE_DIR=${TXING_AWS_KVS_WEBRTC_SDK_SOURCE_DIR}"
    "-DEXPECTED_REVISION=${TXING_AWS_KVS_WEBRTC_SDK_GIT_TAG}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyKvsEventLoopFix.cmake"
  DEPENDEES "${agent_kvs_patch_step}"
  DEPENDERS configure
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyKvsEventLoopFix.cmake"
          "${CMAKE_CURRENT_SOURCE_DIR}/cmake/kvs-lws-event-loop.patch"
          "${CMAKE_CURRENT_SOURCE_DIR}/cmake/kvs-ice-refresh.patch"
          "${CMAKE_CURRENT_SOURCE_DIR}/../devices/common/kvs/patches/sctp-heartbeat.patch")
ExternalProject_Add_Step(txing_aws_kvs_webrtc_sdk agent_stage_archives
  COMMAND "${CMAKE_COMMAND}"
    "-DSYSTEM_DEPS_DIR=${TXING_AWS_KVS_WEBRTC_SDK_SYSTEM_DEPS_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageKvsArchives.cmake"
  DEPENDEES build
  DEPENDERS install
  DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/StageKvsArchives.cmake")
target_include_directories(agent_core PUBLIC "${TXING_AWS_KVS_WEBRTC_SDK_INSTALL_DIR}/include")
find_path(AGENT_LWS_INCLUDE_DIR libwebsockets.h REQUIRED)
target_include_directories(agent_core SYSTEM PRIVATE "${AGENT_LWS_INCLUDE_DIR}" ../devices/common/board/mavlink/include)
target_include_directories(agent_core PRIVATE ../devices/common/kvs)
set(TXING_AGENT_BUILD_ID "development" CACHE STRING "Source manifest identifier recorded by the probe")
target_compile_definitions(agent_core PRIVATE TXING_AGENT_BUILD_ID="${TXING_AGENT_BUILD_ID}")
target_compile_options(agent_core PRIVATE -Wall -Wextra -Wpedantic)
add_executable(txing-agent src/main.cpp)
target_link_libraries(txing-agent PRIVATE agent_core)
find_package(CURL REQUIRED)
target_link_libraries(agent_core PUBLIC CURL::libcurl)
add_executable(txing-agent-controller src/controller_main.cpp src/controller_handler.cpp src/controller_schedule.cpp)
target_link_libraries(txing-agent-controller PRIVATE agent_cloud_core aws-cpp-sdk-scheduler CURL::libcurl)
if(BUILD_TESTING)
  target_compile_definitions(agent_core PRIVATE TXING_AGENT_TESTING)
  add_executable(agent-activation-tests tests/activation_test.cpp)
  target_link_libraries(agent-activation-tests PRIVATE agent_core)
  add_test(NAME agent-activation COMMAND agent-activation-tests)
  add_executable(agent-reconcile-tests tests/reconcile_test.cpp)
  target_link_libraries(agent-reconcile-tests PRIVATE agent_core)
  add_test(NAME agent-reconcile COMMAND agent-reconcile-tests)
  add_executable(agent-cloud-api-tests tests/cloud_api_test.cpp)
  target_link_libraries(agent-cloud-api-tests PRIVATE agent_cloud_core)
  add_test(NAME agent-cloud-api COMMAND agent-cloud-api-tests)
  set_tests_properties(agent-cloud-api PROPERTIES TIMEOUT 20)
  add_executable(agent-controller-sweep-tests tests/controller_sweep_test.cpp tests/controller_drain_api_test.cpp tests/controller_enabled_api_test.cpp src/controller_handler.cpp src/controller_schedule.cpp)
  target_link_libraries(agent-controller-sweep-tests PRIVATE agent_cloud_core aws-cpp-sdk-scheduler CURL::libcurl)
  add_test(NAME agent-controller-sweep COMMAND agent-controller-sweep-tests)
  add_executable(agent-attach-tests tests/attach_integration_test.cpp)
  target_compile_definitions(agent-attach-tests PRIVATE TXING_AGENT_TESTING)
  target_link_libraries(agent-attach-tests PRIVATE agent_core)
  add_test(NAME agent-attach-loopback COMMAND agent-attach-tests)
  set_tests_properties(agent-attach-loopback PROPERTIES TIMEOUT 25)
  add_executable(agent-tests tests/runtime_test.cpp tests/peer_test.cpp tests/conversation_auth_test.cpp)
  target_include_directories(agent-tests PRIVATE ../devices/common/board/kvs_master/include)
  target_include_directories(agent-tests SYSTEM PRIVATE ../devices/common/board/mavlink/include)
  target_link_libraries(agent-tests PRIVATE agent_core OpenSSL::Crypto aws-cpp-sdk-bedrock-agentcore)
  add_test(NAME agent-runtime COMMAND agent-tests)
  set_tests_properties(agent-runtime PROPERTIES TIMEOUT 45)
  add_executable(agent-manual-tests tests/manual_test.cpp)
  target_link_libraries(agent-manual-tests PRIVATE agent_core)
  target_include_directories(agent-manual-tests SYSTEM PRIVATE ../devices/common/board/mavlink/include)
  add_test(NAME agent-manual-udp COMMAND agent-manual-tests)
  set_tests_properties(agent-manual-udp PROPERTIES TIMEOUT 20)
  add_executable(agent-discovery-tests tests/discovery_test.cpp)
  target_link_libraries(agent-discovery-tests PRIVATE agent_core)
  target_include_directories(agent-discovery-tests SYSTEM PRIVATE ../devices/common/board/mavlink/include)
  add_test(NAME agent-discovery COMMAND agent-discovery-tests)
  add_executable(agent-parameter-inventory-tests tests/parameter_inventory_test.cpp)
  target_link_libraries(agent-parameter-inventory-tests PRIVATE agent_core)
  target_include_directories(agent-parameter-inventory-tests SYSTEM PRIVATE ../devices/common/board/mavlink/include)
  add_test(NAME agent-parameter-inventory COMMAND agent-parameter-inventory-tests)
  add_executable(agent-harness-stream-tests tests/harness_stream_test.cpp)
  target_link_libraries(agent-harness-stream-tests PRIVATE agent_core)
  add_test(NAME agent-harness-stream COMMAND agent-harness-stream-tests)
  add_executable(agent-harness-conversation-tests tests/harness_conversation_test.cpp)
  target_link_libraries(agent-harness-conversation-tests PRIVATE agent_core)
  add_test(NAME agent-harness-conversation COMMAND agent-harness-conversation-tests)
  add_executable(agent-host-tests tests/microvm_test.cpp)
  target_link_libraries(agent-host-tests PRIVATE agent_core)
  add_test(NAME agent-microvm-host COMMAND agent-host-tests)
  set_tests_properties(agent-microvm-host PROPERTIES TIMEOUT 20)
  add_executable(agent-microvm-probe tests/microvm_probe.cpp)
  target_link_libraries(agent-microvm-probe PRIVATE agent_core)
  target_include_directories(agent-microvm-probe SYSTEM PRIVATE "${AGENT_LWS_INCLUDE_DIR}")
  # Requires an operator-selected active Thing; default tests never call AWS.
  add_executable(agent-live-tests tests/live_test.cpp)
  target_link_libraries(agent-live-tests PRIVATE agent_core)
  add_executable(agent-conversation-live-tests tests/conversation_live_test.cpp)
  target_link_libraries(agent-conversation-live-tests PRIVATE agent_core)
  target_include_directories(agent-conversation-live-tests SYSTEM PRIVATE ../devices/common/board/mavlink/include)
  add_test(NAME agent-conversation-live-comparison COMMAND agent-conversation-live-tests --self-test)
  add_executable(agent-model-comparison-case tests/model_comparison/model_comparison_case.cpp)
  target_link_libraries(agent-model-comparison-case PRIVATE agent_core)
  add_test(NAME agent-model-comparison-fixtures COMMAND agent-model-comparison-case --self-test)
  add_executable(agent-live-poc-tests tests/live_poc/live_poc_test.cpp)
  target_link_libraries(agent-live-poc-tests PRIVATE agent_core)
  add_test(NAME agent-live-poc COMMAND agent-live-poc-tests)
  set_tests_properties(agent-live-poc PROPERTIES TIMEOUT 20)
  add_executable(agent-live-local-test tests/live_poc/local_direct.cpp)
  target_include_directories(agent-live-local-test PRIVATE ../devices/common/kvs)
  target_link_libraries(agent-live-local-test PRIVATE agent_core)
endif()
