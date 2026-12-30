cmake_minimum_required(VERSION 3.24)
# libarchive ZIP local headers retain atime/ctime even with ARCHIVE_CREATE's
# MTIME set. Info-ZIP -X drops those fields and host UID/GID metadata.
file(REMOVE "${OUTPUT}")
file(STRINGS "${INPUT_FILE}" paths)
list(LENGTH paths file_count)
# The bundled MCP runtime can exceed the platform's argument size limits.
set(offset 0)
while(offset LESS file_count)
  list(SUBLIST paths ${offset} 256 batch)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E env TZ=UTC
    touch -t 202001010000 ${batch} COMMAND_ERROR_IS_FATAL ANY)
  math(EXPR offset "${offset} + 256")
endwhile()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env TZ=UTC
  zip -X -q "${OUTPUT}" -@ INPUT_FILE "${INPUT_FILE}" COMMAND_ERROR_IS_FATAL ANY)
