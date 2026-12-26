# cmake -DENGINE=path -P check-engine.cmake: removes an engine that no longer
# starts, so that the build makes it again.
if(NOT EXISTS "${ENGINE}")
  return()
endif()
execute_process(COMMAND "${ENGINE}" -g /nonexistent --version RESULT_VARIABLE result OUTPUT_QUIET ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(STATUS "Echo's engine no longer starts and will be built again: ${error}")
  file(REMOVE "${ENGINE}")
endif()
