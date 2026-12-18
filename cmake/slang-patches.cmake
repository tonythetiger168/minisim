# Applies cmake/slang-*.patch to the fetched slang tree (the working directory).
# Run as slang's FetchContent PATCH_COMMAND. A patch that is already applied
# (a re-configure) is left alone.
file(GLOB patches "${PATCH_DIR}/slang-*.patch")
list(SORT patches)
foreach(p IN LISTS patches)
  execute_process(COMMAND git apply --reverse --check "${p}" RESULT_VARIABLE applied OUTPUT_QUIET ERROR_QUIET)
  if(NOT applied EQUAL 0)
    execute_process(COMMAND git apply "${p}" RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
      message(FATAL_ERROR "cannot apply ${p} to slang")
    endif()
  endif()
endforeach()
