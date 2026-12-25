set(test_dir "${CMAKE_CURRENT_BINARY_DIR}/tlbc-relative-include")
file(MAKE_DIRECTORY "${test_dir}/nested dir")
file(WRITE "${test_dir}/sample.tlb" "sample_value$0 value:uint32 = SampleValue;\n")

foreach(prefix "nested dir/sample" "${test_dir}/nested dir/sample")
  execute_process(
    COMMAND "${TLBC}" -z -o "${prefix}" sample.tlb
    WORKING_DIRECTORY "${test_dir}"
    RESULT_VARIABLE result
    ERROR_VARIABLE diagnostics)
  if(NOT result STREQUAL "0")
    message(FATAL_ERROR "tlbc failed (${result}): ${diagnostics}")
  endif()

  if(NOT EXISTS "${test_dir}/nested dir/sample.h")
    message(FATAL_ERROR "tlbc did not generate the sibling header")
  endif()
  file(STRINGS "${test_dir}/nested dir/sample.cpp" header REGEX "^#include" LIMIT_COUNT 1)
  if(NOT header STREQUAL "#include \"sample.h\"")
    message(FATAL_ERROR "Expected a sibling header include for ${prefix}, got: ${header}")
  endif()
endforeach()
