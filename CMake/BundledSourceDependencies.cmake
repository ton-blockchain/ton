include_guard(GLOBAL)

function(ton_bundled_source_dependencies output source_dir)
  file(GLOB_RECURSE sources CONFIGURE_DEPENDS LIST_DIRECTORIES false "${source_dir}/*")
  list(FILTER sources EXCLUDE REGEX "(^|/)\\.git(/|$)")
  if (ARGN)
    list(REMOVE_ITEM sources ${ARGN})
  endif()

  # Track removed files as well as edits and additions to the current inputs.
  set(manifest "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${output}.txt")
  file(GENERATE OUTPUT "${manifest}" CONTENT "${sources}\n")
  set(${output} "${manifest}" ${sources} PARENT_SCOPE)
endfunction()
