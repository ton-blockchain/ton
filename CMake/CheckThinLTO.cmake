# CheckIPOSupported can test a different configuration or linker than Release,
# especially on CMake 3.16. Exercise the actual Release archive and link steps.
function(ton_check_release_ipo result)
  set(${result} OFF PARENT_SCOPE)
  set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
  set(dir "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/CheckThinLTO")
  file(MAKE_DIRECTORY "${dir}")
  foreach(ext IN ITEMS c cpp)
    file(WRITE "${dir}/foo.${ext}" "int foo(void); int foo(void) { return 0; }\n")
    file(WRITE "${dir}/main.${ext}" "int foo(void); int main(void) { return foo(); }\n")

    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    try_compile(ton_ipo_archive "${dir}/build-${ext}" "${dir}/foo.${ext}"
      CMAKE_FLAGS "-DCMAKE_INTERPROCEDURAL_OPTIMIZATION:BOOL=ON"
                  "-DCMAKE_STATIC_LINKER_FLAGS:STRING=${CMAKE_STATIC_LINKER_FLAGS}"
                  "-DCMAKE_STATIC_LINKER_FLAGS_RELEASE:STRING=${CMAKE_STATIC_LINKER_FLAGS_RELEASE}"
      COPY_FILE "${dir}/libfoo-${ext}.a")
    if(NOT ton_ipo_archive)
      return()
    endif()

    set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
    try_compile(ton_ipo_link "${dir}/build-${ext}" "${dir}/main.${ext}"
      CMAKE_FLAGS "-DCMAKE_INTERPROCEDURAL_OPTIMIZATION:BOOL=ON"
                  "-DCMAKE_EXE_LINKER_FLAGS_RELEASE:STRING=${CMAKE_EXE_LINKER_FLAGS_RELEASE}"
      LINK_LIBRARIES "${dir}/libfoo-${ext}.a")
    if(NOT ton_ipo_link)
      return()
    endif()
  endforeach()
  set(${result} ON PARENT_SCOPE)
endfunction()
