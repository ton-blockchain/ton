# CheckIPOSupported can test a different configuration or linker than Release,
# especially on CMake 3.16. Exercise the actual Release archive and link steps.
function(ton_check_release_ipo exe_result shared_result)
  set(${exe_result} OFF PARENT_SCOPE)
  set(${shared_result} OFF PARENT_SCOPE)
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
                  "-DCMAKE_C_LINKER_LAUNCHER:STRING=${CMAKE_C_LINKER_LAUNCHER}"
                  "-DCMAKE_CXX_LINKER_LAUNCHER:STRING=${CMAKE_CXX_LINKER_LAUNCHER}"
                  "-DCMAKE_EXE_LINKER_FLAGS_RELEASE:STRING=${CMAKE_EXE_LINKER_FLAGS_RELEASE}"
      LINK_LIBRARIES "${dir}/libfoo-${ext}.a")
    if(NOT ton_ipo_link)
      return()
    endif()
  endforeach()
  set(${exe_result} ON PARENT_SCOPE)

  # SDK libraries use the C++ shared linker, which can differ from the
  # executable linker. The source-file form of try_compile cannot build a .so.
  file(WRITE "${dir}/shared.cpp" "int foo(void); int bar(void); int bar(void) { return foo(); }\n")
  file(WRITE "${dir}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.16)
project(ThinLTOShared LANGUAGES CXX)
add_library(probe SHARED shared.cpp)
target_link_libraries(probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libfoo-cpp.a")
]=])
  if(POLICY CMP0137)
    cmake_policy(SET CMP0137 NEW)
  endif()
  # Project-mode try_compile on CMake 3.16 needs the caller's platform
  # settings explicitly. Include the variables requested by its toolchain.
  set(shared_flags)
  foreach(var IN ITEMS CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_RELEASE
      CMAKE_SHARED_LINKER_FLAGS CMAKE_SHARED_LINKER_FLAGS_RELEASE CMAKE_CXX_LINKER_LAUNCHER
      CMAKE_CXX_COMPILER_TARGET CMAKE_CXX_COMPILER_EXTERNAL_TOOLCHAIN
      CMAKE_SYSROOT CMAKE_SYSROOT_COMPILE CMAKE_SYSROOT_LINK
      ${CMAKE_TRY_COMPILE_PLATFORM_VARIABLES})
    if(DEFINED ${var})
      string(REPLACE ";" "\\;" value "${${var}}")
      list(APPEND shared_flags "-D${var}:STRING=${value}")
    endif()
  endforeach()
  # A reconfigure can remove a launcher or a toolchain setting from the parent.
  file(REMOVE_RECURSE "${dir}/build-shared")
  try_compile(ton_ipo_shared "${dir}/build-shared" "${dir}" ThinLTOShared probe
    CMAKE_FLAGS "-DCMAKE_BUILD_TYPE:STRING=Release"
                "-DCMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE:BOOL=ON"
                ${shared_flags})
  set(${shared_result} ${ton_ipo_shared} PARENT_SCOPE)
endfunction()
