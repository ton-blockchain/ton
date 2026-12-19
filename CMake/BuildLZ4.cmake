include(AndroidThirdParty)
include(BundledSourceDependencies)

get_filename_component(TON_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(TON_THIRD_PARTY_SOURCE_DIR "${TON_SOURCE_DIR}/third-party")
set(TON_THIRD_PARTY_BINARY_DIR "${CMAKE_BINARY_DIR}/third-party")

set(LZ4_SOURCE_DIR ${TON_THIRD_PARTY_SOURCE_DIR}/lz4)
set(LZ4_BINARY_DIR ${TON_THIRD_PARTY_BINARY_DIR}/lz4)
ton_bundled_source_dependencies(LZ4_SOURCES "${LZ4_SOURCE_DIR}")

if (USE_EMSCRIPTEN OR EMSCRIPTEN)
  set(LZ4_BINARY_DIR ${TON_THIRD_PARTY_BINARY_DIR}/lz4-emscripten)
  set(LZ4_BUILD_DIR ${LZ4_BINARY_DIR}/src)
  set(LZ4_LIBRARY ${LZ4_BINARY_DIR}/lib/liblz4.a)
  set(LZ4_INCLUDE_DIRS ${LZ4_SOURCE_DIR}/lib)
  file(MAKE_DIRECTORY ${LZ4_BINARY_DIR}/lib)
  add_custom_command(
      WORKING_DIRECTORY ${LZ4_BINARY_DIR}
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${LZ4_BUILD_DIR}
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${LZ4_SOURCE_DIR} ${LZ4_BUILD_DIR}
      COMMAND emmake make -C ${LZ4_BUILD_DIR} clean
      COMMAND emmake make -C ${LZ4_BUILD_DIR} -j16 CC=emcc AR=emar RANLIB=emranlib
      COMMAND ${CMAKE_COMMAND} -E copy ${LZ4_BUILD_DIR}/lib/liblz4.a ${LZ4_LIBRARY}
      COMMENT "Build lz4 with emscripten"
      DEPENDS ${LZ4_SOURCES}
      OUTPUT ${LZ4_LIBRARY}
  )
elseif (ANDROID)
  set(LZ4_BINARY_DIR ${TON_ANDROID_THIRD_PARTY_DIR}/lz4/${TON_ANDROID_ARCH_DIR})
  set(LZ4_BUILD_DIR ${LZ4_BINARY_DIR}/cmake)
  set(LZ4_CMAKE_SOURCE_DIR ${LZ4_BINARY_DIR}/src)
  set(LZ4_INCLUDE_DIRS ${TON_ANDROID_THIRD_PARTY_DIR}/lz4/include)
  set(LZ4_LIBRARY ${LZ4_BINARY_DIR}/lib/liblz4.a)
  set(LZ4_ARCH_STAMP ${LZ4_BINARY_DIR}/.android_arch)
  set(LZ4_ARCH_EXPECTED "${TON_ANDROID_ABI};${TON_ANDROID_API};${TON_ANDROID_CC}")

  set(LZ4_ANDROID_CMAKE_ARGS)
  if (CMAKE_TOOLCHAIN_FILE)
    list(APPEND LZ4_ANDROID_CMAKE_ARGS -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE})
  endif()
  if (TON_ANDROID_ABI)
    list(APPEND LZ4_ANDROID_CMAKE_ARGS -DANDROID_ABI=${TON_ANDROID_ABI})
  endif()
  if (ANDROID_PLATFORM)
    list(APPEND LZ4_ANDROID_CMAKE_ARGS -DANDROID_PLATFORM=${ANDROID_PLATFORM})
  endif()
  if (ANDROID_NDK)
    list(APPEND LZ4_ANDROID_CMAKE_ARGS -DANDROID_NDK=${ANDROID_NDK})
  endif()

  file(MAKE_DIRECTORY ${LZ4_BUILD_DIR})
  file(MAKE_DIRECTORY ${LZ4_CMAKE_SOURCE_DIR})
  file(MAKE_DIRECTORY ${LZ4_BINARY_DIR}/lib)

  set(LZ4_NEEDS_BUILD FALSE)
  if (EXISTS ${LZ4_ARCH_STAMP})
    file(READ ${LZ4_ARCH_STAMP} LZ4_ARCH_CURRENT)
    string(STRIP "${LZ4_ARCH_CURRENT}" LZ4_ARCH_CURRENT)
    if (NOT LZ4_ARCH_CURRENT STREQUAL LZ4_ARCH_EXPECTED)
      set(LZ4_NEEDS_BUILD TRUE)
    endif()
  else()
    set(LZ4_NEEDS_BUILD TRUE)
  endif()
  if (NOT EXISTS "${LZ4_LIBRARY}")
    set(LZ4_NEEDS_BUILD TRUE)
  endif()

  if (LZ4_NEEDS_BUILD)
    file(REMOVE_RECURSE ${LZ4_BUILD_DIR})
    file(MAKE_DIRECTORY ${LZ4_BUILD_DIR})
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E echo "Patching LZ4 CMakeLists.txt"
    )
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${LZ4_CMAKE_SOURCE_DIR}
      RESULT_VARIABLE LZ4_PREP_RESULT
    )
    if (NOT LZ4_PREP_RESULT EQUAL 0)
      message(FATAL_ERROR "LZ4 source cleanup failed with code ${LZ4_PREP_RESULT}")
    endif()
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${LZ4_SOURCE_DIR} ${LZ4_CMAKE_SOURCE_DIR}
      RESULT_VARIABLE LZ4_COPY_RESULT
    )
    if (NOT LZ4_COPY_RESULT EQUAL 0)
      message(FATAL_ERROR "LZ4 source copy failed with code ${LZ4_COPY_RESULT}")
    endif()
    execute_process(
      COMMAND ${CMAKE_COMMAND}
        -DLZ4_CMAKE_FILE=${LZ4_CMAKE_SOURCE_DIR}/build/cmake/CMakeLists.txt
        -P ${CMAKE_CURRENT_SOURCE_DIR}/CMake/PatchLZ4.cmake
      RESULT_VARIABLE LZ4_PATCH_RESULT
    )
    if (NOT LZ4_PATCH_RESULT EQUAL 0)
      message(FATAL_ERROR "LZ4 patch failed with code ${LZ4_PATCH_RESULT}")
    endif()
    execute_process(
      COMMAND ${CMAKE_COMMAND}
        -S ${LZ4_CMAKE_SOURCE_DIR}/build/cmake
        -B ${LZ4_BUILD_DIR}
        ${LZ4_ANDROID_CMAKE_ARGS}
        -DLZ4_BUILD_CLI=OFF
        -DLZ4_BUILD_LEGACY_LZ4C=OFF
        -DBUILD_SHARED_LIBS=OFF
        -DBUILD_STATIC_LIBS=ON
        -DLZ4_BUNDLED_MODE=ON
        -DLZ4_POSITION_INDEPENDENT_LIB=ON
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY=${LZ4_BINARY_DIR}/lib
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_RELEASE=${LZ4_BINARY_DIR}/lib
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_DEBUG=${LZ4_BINARY_DIR}/lib
      RESULT_VARIABLE LZ4_CONFIG_RESULT
    )
    if (NOT LZ4_CONFIG_RESULT EQUAL 0)
      message(FATAL_ERROR "LZ4 config failed with code ${LZ4_CONFIG_RESULT}")
    endif()
    execute_process(
      COMMAND ${CMAKE_COMMAND} --build ${LZ4_BUILD_DIR} --config Release --parallel 16
      RESULT_VARIABLE LZ4_BUILD_RESULT
    )
    if (NOT LZ4_BUILD_RESULT EQUAL 0)
      message(FATAL_ERROR "LZ4 build failed with code ${LZ4_BUILD_RESULT}")
    endif()
    file(WRITE ${LZ4_ARCH_STAMP} "${LZ4_ARCH_EXPECTED}\n")
  endif()
  add_custom_command(
      WORKING_DIRECTORY ${LZ4_BINARY_DIR}
      COMMAND ${CMAKE_COMMAND} -E echo "Patching LZ4 CMakeLists.txt"
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${LZ4_BUILD_DIR}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${LZ4_BUILD_DIR}
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${LZ4_CMAKE_SOURCE_DIR}
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${LZ4_SOURCE_DIR} ${LZ4_CMAKE_SOURCE_DIR}
      COMMAND ${CMAKE_COMMAND}
        -DLZ4_CMAKE_FILE=${LZ4_CMAKE_SOURCE_DIR}/build/cmake/CMakeLists.txt
        -P ${CMAKE_CURRENT_SOURCE_DIR}/CMake/PatchLZ4.cmake
      COMMAND ${CMAKE_COMMAND}
        -S ${LZ4_CMAKE_SOURCE_DIR}/build/cmake
        -B ${LZ4_BUILD_DIR}
        ${LZ4_ANDROID_CMAKE_ARGS}
        -DLZ4_BUILD_CLI=OFF
        -DLZ4_BUILD_LEGACY_LZ4C=OFF
        -DBUILD_SHARED_LIBS=OFF
        -DBUILD_STATIC_LIBS=ON
        -DLZ4_BUNDLED_MODE=ON
        -DLZ4_POSITION_INDEPENDENT_LIB=ON
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON
        -DCMAKE_BUILD_TYPE=Release
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY=${LZ4_BINARY_DIR}/lib
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_RELEASE=${LZ4_BINARY_DIR}/lib
        -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_DEBUG=${LZ4_BINARY_DIR}/lib
      COMMAND ${CMAKE_COMMAND} --build ${LZ4_BUILD_DIR} --config Release --parallel 16
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${LZ4_SOURCE_DIR}/lib ${LZ4_INCLUDE_DIRS}
      COMMENT "Build lz4 (Android)"
      DEPENDS ${LZ4_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/CMake/PatchLZ4.cmake
      OUTPUT ${LZ4_LIBRARY}
  )
else()
  set(LZ4_INCLUDE_DIRS ${LZ4_SOURCE_DIR}/lib)

  if (MSVC)
    set(LZ4_PROJECT_DIR ${LZ4_SOURCE_DIR}/build/VS2022/liblz4)
    set(LZ4_LIBRARY ${LZ4_BINARY_DIR}/lib/liblz4_static.lib)
    set(LZ4_LIBRARY_DIRS ${LZ4_BINARY_DIR}/lib)
    file(MAKE_DIRECTORY ${LZ4_BINARY_DIR}/lib)
    file(MAKE_DIRECTORY ${LZ4_BINARY_DIR}/obj)
    set(LZ4_MSVC_OUT_DIR "${LZ4_BINARY_DIR}/lib/")
    set(LZ4_MSVC_INT_DIR "${LZ4_BINARY_DIR}/obj/")
  else()
    set(LZ4_LIBRARY ${LZ4_BINARY_DIR}/lib/liblz4.a)
  endif()

  if (MSVC)
    if (NOT EXISTS "${LZ4_LIBRARY}")
      execute_process(
        COMMAND msbuild liblz4.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /p:OutDir=${LZ4_MSVC_OUT_DIR} /p:IntDir=${LZ4_MSVC_INT_DIR}
        WORKING_DIRECTORY ${LZ4_PROJECT_DIR}
        RESULT_VARIABLE LZ4_BUILD_RESULT
      )
      if (NOT LZ4_BUILD_RESULT EQUAL 0)
        message(FATAL_ERROR "LZ4 build failed with code ${LZ4_BUILD_RESULT}")
      endif()
    endif()
    add_custom_command(
        WORKING_DIRECTORY ${LZ4_PROJECT_DIR}
        COMMAND msbuild liblz4.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /p:OutDir=${LZ4_MSVC_OUT_DIR} /p:IntDir=${LZ4_MSVC_INT_DIR}
        COMMENT "Build lz4 (MSVC)"
        DEPENDS ${LZ4_SOURCES}
        OUTPUT ${LZ4_LIBRARY}
    )
  else()
    set(LZ4_BUILD_DIR ${LZ4_BINARY_DIR}/cmake)
    set(LZ4_CMAKE_SOURCE_DIR ${LZ4_BINARY_DIR}/src)
    set(LZ4_CMAKE_GENERATOR_ARGS)
    if (CMAKE_GENERATOR)
      list(APPEND LZ4_CMAKE_GENERATOR_ARGS -G "${CMAKE_GENERATOR}")
    endif()
    if (CMAKE_GENERATOR_PLATFORM)
      list(APPEND LZ4_CMAKE_GENERATOR_ARGS -A "${CMAKE_GENERATOR_PLATFORM}")
    endif()
    if (CMAKE_GENERATOR_TOOLSET)
      list(APPEND LZ4_CMAKE_GENERATOR_ARGS -T "${CMAKE_GENERATOR_TOOLSET}")
    endif()

    file(MAKE_DIRECTORY ${LZ4_BUILD_DIR})
    file(MAKE_DIRECTORY ${LZ4_CMAKE_SOURCE_DIR})
    file(MAKE_DIRECTORY ${LZ4_BINARY_DIR}/lib)

    add_custom_command(
        WORKING_DIRECTORY ${LZ4_BINARY_DIR}
        COMMAND ${CMAKE_COMMAND} -E echo "Patching LZ4 CMakeLists.txt"
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${LZ4_BUILD_DIR}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${LZ4_BUILD_DIR}
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${LZ4_CMAKE_SOURCE_DIR}
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${LZ4_SOURCE_DIR} ${LZ4_CMAKE_SOURCE_DIR}
        COMMAND ${CMAKE_COMMAND}
          -DLZ4_CMAKE_FILE=${LZ4_CMAKE_SOURCE_DIR}/build/cmake/CMakeLists.txt
          -P ${CMAKE_CURRENT_SOURCE_DIR}/CMake/PatchLZ4.cmake
        COMMAND ${CMAKE_COMMAND}
          -S ${LZ4_CMAKE_SOURCE_DIR}/build/cmake
          -B ${LZ4_BUILD_DIR}
          ${LZ4_CMAKE_GENERATOR_ARGS}
          -DLZ4_BUILD_CLI=OFF
          -DLZ4_BUILD_LEGACY_LZ4C=OFF
          -DBUILD_SHARED_LIBS=OFF
          -DBUILD_STATIC_LIBS=ON
          -DLZ4_BUNDLED_MODE=ON
          -DLZ4_POSITION_INDEPENDENT_LIB=ON
          -DCMAKE_POSITION_INDEPENDENT_CODE=ON
          -DCMAKE_BUILD_TYPE=Release
          -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY=${LZ4_BINARY_DIR}/lib
          -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_RELEASE=${LZ4_BINARY_DIR}/lib
          -DCMAKE_ARCHIVE_OUTPUT_DIRECTORY_DEBUG=${LZ4_BINARY_DIR}/lib
        COMMAND ${CMAKE_COMMAND} --build ${LZ4_BUILD_DIR} --config Release --parallel 16
        COMMENT "Build lz4"
        DEPENDS ${LZ4_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/CMake/PatchLZ4.cmake
        OUTPUT ${LZ4_LIBRARY}
    )
  endif()
endif()

set(LZ4_LIBRARY ${LZ4_LIBRARY} CACHE FILEPATH "LZ4 library" FORCE)
set(LZ4_LIBRARIES ${LZ4_LIBRARY} CACHE STRING "LZ4 libraries" FORCE)
if (NOT LZ4_LIBRARY_DIRS)
  set(LZ4_LIBRARY_DIRS ${LZ4_BINARY_DIR}/lib)
endif()
set(LZ4_LIBRARY_DIRS ${LZ4_LIBRARY_DIRS} CACHE PATH "LZ4 library dir" FORCE)
set(LZ4_INCLUDE_DIRS ${LZ4_INCLUDE_DIRS} CACHE PATH "LZ4 include dir" FORCE)
set(LZ4_INCLUDE_DIR ${LZ4_INCLUDE_DIRS} CACHE PATH "LZ4 include dir" FORCE)
set(LZ4_FOUND TRUE CACHE BOOL "LZ4 found" FORCE)

add_custom_target(lz4 DEPENDS ${LZ4_LIBRARY})
