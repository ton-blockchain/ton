if (TONLIB_ENABLE_JNI)
  set(TL_VARIANT jni)
  set(TL_CROSS_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/auto/jni")
else()
  set(TL_VARIANT native)
  set(TL_CROSS_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

if (CMAKE_CROSSCOMPILING)
  set(TON_HOST_BUILD_DIR "" CACHE PATH "Native TON build directory containing generated TL sources for cross-compilation")
  if (TON_HOST_BUILD_DIR)
    set(TL_GENERATED_DIR "${TON_HOST_BUILD_DIR}/tl/generate/${TL_VARIANT}")
  else()
    set(TL_GENERATED_DIR "${TL_CROSS_GENERATED_DIR}")
  endif()
else()
  set(TL_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/${TL_VARIANT}")
endif()
set(TL_GENERATED_DIR "${TL_GENERATED_DIR}" PARENT_SCOPE)
set(TL_CPP_DIR "${TL_GENERATED_DIR}/auto/tl")

set(TL_TON_API
  ${TL_CPP_DIR}/ton_api.cpp
  ${TL_CPP_DIR}/ton_api.h
  ${TL_CPP_DIR}/ton_api.hpp

  ${TL_CPP_DIR}/ton_api_json.cpp
  ${TL_CPP_DIR}/ton_api_json.h
)
set(TL_TON_API ${TL_TON_API} PARENT_SCOPE)

set(TL_LITE_API
  ${TL_CPP_DIR}/lite_api.cpp
  ${TL_CPP_DIR}/lite_api.h
  ${TL_CPP_DIR}/lite_api.hpp
)
set(TL_LITE_API ${TL_LITE_API} PARENT_SCOPE)

set(TL_TONLIB_API
  ${TL_CPP_DIR}/tonlib_api.cpp
  ${TL_CPP_DIR}/tonlib_api.h
  ${TL_CPP_DIR}/tonlib_api.hpp
)
set(TL_TONLIB_API ${TL_TONLIB_API} PARENT_SCOPE)

set(TL_TONLIB_API_JSON
  ${TL_CPP_DIR}/tonlib_api_json.cpp
  ${TL_CPP_DIR}/tonlib_api_json.h
)
set(TL_TONLIB_API_JSON ${TL_TONLIB_API_JSON} PARENT_SCOPE)

set(TL_CPP_FILES ${TL_TON_API} ${TL_LITE_API} ${TL_TONLIB_API} ${TL_TONLIB_API_JSON})

set(TL_GENERATE_COMMON_SOURCE
  generate_common.cpp

  tl_json_converter.cpp
  tl_writer_cpp.cpp
  tl_writer_h.cpp
  tl_writer_hpp.cpp
  tl_writer_td.cpp
  tl_writer_jni_cpp.cpp
  tl_writer_jni_h.cpp

  tl_json_converter.h
  tl_writer_cpp.h
  tl_writer_h.h
  tl_writer_hpp.h
  tl_writer_td.h
  tl_writer_jni_cpp.h
  tl_writer_jni_h.h
)

set(TL_GENERATE_JAVA_SOURCE
  generate_java.cpp
  tl_writer_java.cpp

  tl_writer_java.h
)
add_executable(tonlib_generate_java_api ${TL_GENERATE_JAVA_SOURCE})
target_link_libraries(tonlib_generate_java_api PRIVATE tdtl)

if (NOT CMAKE_CROSSCOMPILING)
  set(TL_SCHEME_DIR "${TL_GENERATED_DIR}/scheme")
  foreach(tl_scheme lite_api ton_api tonlib_api)
    set(tl_input "${CMAKE_CURRENT_SOURCE_DIR}/scheme/${tl_scheme}.tl")
    set(tl_output "${TL_SCHEME_DIR}/${tl_scheme}.tlo")
    add_custom_command(
      COMMAND ${CMAKE_COMMAND} -E make_directory "${TL_SCHEME_DIR}"
      COMMAND ${CMAKE_COMMAND} -E env ASAN_OPTIONS=detect_leaks=0
        $<TARGET_FILE:tl-parser> -e "${tl_output}" "${tl_input}"
      DEPENDS tl-parser "${tl_input}"
      OUTPUT "${tl_output}"
      VERBATIM
    )
    list(APPEND TL_SCHEME_FILES "${tl_output}")
  endforeach()

  add_executable(generate_common ${TL_GENERATE_COMMON_SOURCE})
  target_link_libraries(generate_common PRIVATE tdtl tdutils)
  add_custom_command(
    COMMAND ${CMAKE_COMMAND} -E make_directory "${TL_CPP_DIR}"
    COMMAND ${CMAKE_COMMAND} -E chdir "${TL_GENERATED_DIR}" $<TARGET_FILE:generate_common>
    COMMENT "Generate common tl source files"
    DEPENDS generate_common ${TL_SCHEME_FILES}
    OUTPUT ${TL_CPP_FILES}
    VERBATIM
  )
  add_custom_target(tl_generate_common DEPENDS ${TL_CPP_FILES})
  # Preserve source-tree staging for cross builds that do not specify a host build directory.
  add_custom_target(tl_prepare_cross_compiling
    COMMAND ${CMAKE_COMMAND} -E make_directory "${TL_CROSS_GENERATED_DIR}/auto/tl"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${TL_CPP_FILES} "${TL_CROSS_GENERATED_DIR}/auto/tl"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${TL_SCHEME_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/scheme"
    VERBATIM
  )
  add_dependencies(tl_prepare_cross_compiling tl_generate_common)
  if (TONLIB_ENABLE_JNI)
    target_compile_definitions(generate_common PRIVATE TONLIB_ENABLE_JNI=1)
  endif()
else()
  if (TON_HOST_BUILD_DIR)
    foreach(tl_file IN LISTS TL_CPP_FILES)
      if (NOT EXISTS "${tl_file}")
        message(FATAL_ERROR "Missing generated TL file: ${tl_file}. Build tl_generate_common with the same TONLIB_ENABLE_JNI setting in TON_HOST_BUILD_DIR first.")
      endif()
    endforeach()
  endif()
  add_custom_target(tl_generate_common)
endif()
