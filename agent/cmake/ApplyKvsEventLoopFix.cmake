# Apply each agent patch independently so SDK checkouts can reuse earlier patches.
foreach(required IN ITEMS SDK_SOURCE_DIR EXPECTED_REVISION)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "${required} is required")
  endif()
endforeach()

execute_process(COMMAND git -C "${SDK_SOURCE_DIR}" rev-parse HEAD
  OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT revision STREQUAL EXPECTED_REVISION)
  message(FATAL_ERROR "KVS signaling patches require the pinned SDK revision")
endif()

foreach(patch_file IN ITEMS
    "${CMAKE_CURRENT_LIST_DIR}/kvs-lws-event-loop.patch"
    "${CMAKE_CURRENT_LIST_DIR}/kvs-ice-refresh.patch"
    "${CMAKE_CURRENT_LIST_DIR}/../../devices/common/kvs/patches/sctp-heartbeat.patch")
  get_filename_component(patch_name "${patch_file}" NAME)
  execute_process(COMMAND git -C "${SDK_SOURCE_DIR}" apply --check "${patch_file}"
    RESULT_VARIABLE applicable OUTPUT_QUIET ERROR_QUIET)
  if(applicable EQUAL 0)
    execute_process(COMMAND git -C "${SDK_SOURCE_DIR}" apply "${patch_file}"
      COMMAND_ERROR_IS_FATAL ANY)
    message(STATUS "Applied ${patch_name}")
  else()
    execute_process(COMMAND git -C "${SDK_SOURCE_DIR}" apply --reverse --check "${patch_file}"
      RESULT_VARIABLE applied OUTPUT_QUIET ERROR_QUIET)
    if(NOT applied EQUAL 0)
      message(FATAL_ERROR "${patch_name} does not match the pinned SDK source")
    endif()
  endif()
endforeach()
