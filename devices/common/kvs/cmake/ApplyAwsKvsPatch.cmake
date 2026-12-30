find_package(Git REQUIRED)

# Later patches add fields immediately after sctpHeartbeatIntervalMs.
# Check the actual hunks without requiring their original surrounding context
# on repeat builds. Forward application still requires the complete context.
execute_process(
  COMMAND "${GIT_EXECUTABLE}" apply --reverse --check -C0 "${TXING_KVS_PATCH}"
  WORKING_DIRECTORY "${TXING_KVS_SOURCE_DIR}"
  RESULT_VARIABLE already_applied
  OUTPUT_QUIET
  ERROR_QUIET
)
if(NOT already_applied EQUAL 0)
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" apply "${TXING_KVS_PATCH}"
    WORKING_DIRECTORY "${TXING_KVS_SOURCE_DIR}"
    COMMAND_ERROR_IS_FATAL ANY
  )
endif()
