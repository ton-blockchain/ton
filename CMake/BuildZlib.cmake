include(AndroidThirdParty)
include(BundledSourceDependencies)

get_filename_component(TON_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(TON_THIRD_PARTY_SOURCE_DIR "${TON_SOURCE_DIR}/third-party")
set(TON_THIRD_PARTY_BINARY_DIR "${CMAKE_BINARY_DIR}/third-party")

set(ZLIB_SOURCE_DIR ${TON_THIRD_PARTY_SOURCE_DIR}/zlib)
set(ZLIB_BINARY_DIR ${TON_THIRD_PARTY_BINARY_DIR}/zlib)
if (ANDROID)
  set(ZLIB_BINARY_DIR ${TON_ANDROID_THIRD_PARTY_DIR}/zlib/${TON_ANDROID_ARCH_DIR})
endif()
set(ZLIB_BUILD_DIR ${ZLIB_BINARY_DIR}/src)

if (MSVC)
  set(ZLIB_BUNDLED_LIBRARY ${ZLIB_BINARY_DIR}/lib/libzs.lib)
else()
  set(ZLIB_BUNDLED_LIBRARY ${ZLIB_BINARY_DIR}/lib/libz.a)
endif()

if (ZLIB_FOUND)
  if (NOT ZLIB_LIBRARY AND ZLIB_LIBRARIES)
    list(GET ZLIB_LIBRARIES 0 ZLIB_LIBRARY)
  endif()
  if (NOT ZLIB_INCLUDE_DIR AND ZLIB_INCLUDE_DIRS)
    list(GET ZLIB_INCLUDE_DIRS 0 ZLIB_INCLUDE_DIR)
  endif()
  # The bundled archive still needs a build rule on subsequent configures.
  if (ZLIB_LIBRARY AND ZLIB_INCLUDE_DIR AND NOT ZLIB_LIBRARY STREQUAL ZLIB_BUNDLED_LIBRARY)
    if (NOT ZLIB_LIBRARY_DIRS)
      get_filename_component(ZLIB_LIBRARY_DIRS "${ZLIB_LIBRARY}" DIRECTORY)
    endif()
    set(ZLIB_LIBRARY ${ZLIB_LIBRARY} CACHE FILEPATH "Zlib library" FORCE)
    set(ZLIB_LIBRARIES ${ZLIB_LIBRARY} CACHE STRING "Zlib libraries" FORCE)
    set(ZLIB_INCLUDE_DIR ${ZLIB_INCLUDE_DIR} CACHE PATH "Zlib include dir" FORCE)
    set(ZLIB_INCLUDE_DIRS ${ZLIB_INCLUDE_DIR} CACHE PATH "Zlib include dir" FORCE)
    set(ZLIB_LIBRARY_DIRS ${ZLIB_LIBRARY_DIRS} CACHE PATH "Zlib library dir" FORCE)
    set(ZLIB_FOUND TRUE CACHE BOOL "Zlib found" FORCE)
    if (NOT TARGET zlib)
      add_custom_target(zlib DEPENDS ${ZLIB_LIBRARY})
    endif()
    message(STATUS "Using preconfigured zlib: ${ZLIB_LIBRARY}")
    return()
  endif()
endif()

ton_bundled_source_dependencies(ZLIB_SOURCES "${ZLIB_SOURCE_DIR}")
set(ZLIB_LIBRARY ${ZLIB_BUNDLED_LIBRARY})
if (MSVC)
  # zlib 1.4 removed the hand-maintained Visual Studio projects.
  set(ZLIB_BUILD_DIR ${ZLIB_BINARY_DIR}/cmake)
  set(ZLIB_INCLUDE_DIR ${ZLIB_BINARY_DIR}/include)
  set(ZLIB_MSVC_CMAKE_ARGS)
  if (CMAKE_GENERATOR)
    list(APPEND ZLIB_MSVC_CMAKE_ARGS -G "${CMAKE_GENERATOR}")
  endif()
  if (CMAKE_GENERATOR_PLATFORM)
    list(APPEND ZLIB_MSVC_CMAKE_ARGS -A "${CMAKE_GENERATOR_PLATFORM}")
  endif()
  if (CMAKE_GENERATOR_TOOLSET)
    list(APPEND ZLIB_MSVC_CMAKE_ARGS -T "${CMAKE_GENERATOR_TOOLSET}")
  endif()
  if (CMAKE_MSVC_RUNTIME_LIBRARY)
    list(APPEND ZLIB_MSVC_CMAKE_ARGS "-DCMAKE_MSVC_RUNTIME_LIBRARY=${CMAKE_MSVC_RUNTIME_LIBRARY}")
  endif()
  set(ZLIB_CONFIGURE_COMMAND ${TON_RUN_DEPENDENCY} ${CMAKE_COMMAND}
    -S ${ZLIB_SOURCE_DIR}
    -B ${ZLIB_BUILD_DIR}
    ${ZLIB_MSVC_CMAKE_ARGS}
    -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_PREFIX=${ZLIB_BINARY_DIR}
    -DCMAKE_INSTALL_LIBDIR=lib
    -DZLIB_BUILD_SHARED=OFF
    -DZLIB_BUILD_STATIC=ON
    -DZLIB_BUILD_TESTING=OFF
  )
  set(ZLIB_BUILD_COMMAND ${TON_RUN_DEPENDENCY} ${CMAKE_COMMAND} --build ${ZLIB_BUILD_DIR} --config Release --target zlibstatic)
  set(ZLIB_INSTALL_COMMAND ${TON_RUN_DEPENDENCY} ${CMAKE_COMMAND} --install ${ZLIB_BUILD_DIR} --config Release)
  if (NOT EXISTS "${ZLIB_LIBRARY}" OR NOT EXISTS "${ZLIB_INCLUDE_DIR}/zlib.h")
    execute_process(
      COMMAND ${ZLIB_CONFIGURE_COMMAND}
      RESULT_VARIABLE ZLIB_CONFIG_RESULT
    )
    if (NOT ZLIB_CONFIG_RESULT EQUAL 0)
      message(FATAL_ERROR "Zlib configuration failed with code ${ZLIB_CONFIG_RESULT}")
    endif()
    execute_process(
      COMMAND ${ZLIB_BUILD_COMMAND}
      RESULT_VARIABLE ZLIB_BUILD_RESULT
    )
    if (NOT ZLIB_BUILD_RESULT EQUAL 0)
      message(FATAL_ERROR "Zlib build failed with code ${ZLIB_BUILD_RESULT}")
    endif()
    execute_process(
      COMMAND ${ZLIB_INSTALL_COMMAND}
      RESULT_VARIABLE ZLIB_INSTALL_RESULT
    )
    if (NOT ZLIB_INSTALL_RESULT EQUAL 0)
      message(FATAL_ERROR "Zlib installation failed with code ${ZLIB_INSTALL_RESULT}")
    endif()
  endif()
  add_custom_command(
    COMMAND ${ZLIB_CONFIGURE_COMMAND}
    COMMAND ${ZLIB_BUILD_COMMAND}
    COMMAND ${ZLIB_INSTALL_COMMAND}
    COMMENT "Build zlib (MSVC)"
    DEPENDS ${ZLIB_SOURCES} ${CMAKE_CURRENT_LIST_FILE}
    OUTPUT ${ZLIB_LIBRARY}
  )
else()
  if (ANDROID)
    set(ZLIB_CC ${TON_ANDROID_CC})
    set(ZLIB_AR ${TON_ANDROID_AR})
    set(ZLIB_RANLIB ${TON_ANDROID_RANLIB})
  else()
    set(ZLIB_CC ${CMAKE_C_COMPILER})
    set(ZLIB_AR ${CMAKE_AR})
    set(ZLIB_RANLIB ${CMAKE_RANLIB})
  endif()
  if (NOT ZLIB_RANLIB)
    find_program(ZLIB_RANLIB ranlib)
  endif()

  set(ZLIB_INCLUDE_DIR ${ZLIB_BINARY_DIR}/include)
  file(MAKE_DIRECTORY ${ZLIB_BINARY_DIR}/lib)
  file(MAKE_DIRECTORY ${ZLIB_INCLUDE_DIR})
  file(MAKE_DIRECTORY ${ZLIB_BUILD_DIR})

  if (CMAKE_C_FLAGS)
    set(ZLIB_CFLAGS "${CMAKE_C_FLAGS} -fPIC")
  else()
    set(ZLIB_CFLAGS "-fPIC")
  endif()

  if (MINGW)
    find_program(MSYS2_BASH bash)
    if (NOT MSYS2_BASH)
      message(FATAL_ERROR "bash not found in PATH; ensure MSYS2 is in PATH.")
    endif()
    add_custom_command(
      WORKING_DIRECTORY ${ZLIB_BINARY_DIR}
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${ZLIB_BUILD_DIR}
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${ZLIB_SOURCE_DIR} ${ZLIB_BUILD_DIR}
      COMMAND ${TON_RUN_DEPENDENCY} ${MSYS2_BASH} -lc "cd '${ZLIB_BUILD_DIR}' && CC='${ZLIB_CC}' AR='${ZLIB_AR}' RANLIB='${ZLIB_RANLIB}' CFLAGS='${ZLIB_CFLAGS}' ./configure --static --prefix='${ZLIB_BINARY_DIR}'"
      COMMAND ${TON_RUN_DEPENDENCY} ${MSYS2_BASH} -lc "cd '${ZLIB_BUILD_DIR}' && CC='${ZLIB_CC}' AR='${ZLIB_AR}' RANLIB='${ZLIB_RANLIB}' CFLAGS='${ZLIB_CFLAGS}' make clean"
      COMMAND ${TON_RUN_DEPENDENCY} ${MSYS2_BASH} -lc "cd '${ZLIB_BUILD_DIR}' && CC='${ZLIB_CC}' AR='${ZLIB_AR}' RANLIB='${ZLIB_RANLIB}' CFLAGS='${ZLIB_CFLAGS}' make -j16"
      COMMAND ${TON_RUN_DEPENDENCY} ${MSYS2_BASH} -lc "cd '${ZLIB_BUILD_DIR}' && CC='${ZLIB_CC}' AR='${ZLIB_AR}' RANLIB='${ZLIB_RANLIB}' CFLAGS='${ZLIB_CFLAGS}' make install"
      COMMENT "Build zlib"
      DEPENDS ${ZLIB_SOURCES}
      OUTPUT ${ZLIB_LIBRARY}
    )
  else()
    set(ZLIB_POST_INSTALL_COMMANDS)
    if (ZLIB_RANLIB)
      list(APPEND ZLIB_POST_INSTALL_COMMANDS COMMAND ${ZLIB_RANLIB} ${ZLIB_LIBRARY})
    endif()
    add_custom_command(
      WORKING_DIRECTORY ${ZLIB_BINARY_DIR}
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${ZLIB_BUILD_DIR}
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${ZLIB_SOURCE_DIR} ${ZLIB_BUILD_DIR}
      COMMAND ${CMAKE_COMMAND} -E rm -f ${ZLIB_LIBRARY}
      COMMAND ${TON_RUN_DEPENDENCY} ${CMAKE_COMMAND} -E chdir ${ZLIB_BUILD_DIR} ${CMAKE_COMMAND} -E env
        CC=${ZLIB_CC}
        AR=${ZLIB_AR}
        RANLIB=${ZLIB_RANLIB}
        CFLAGS=${ZLIB_CFLAGS}
        ./configure --static --prefix=${ZLIB_BINARY_DIR}
      COMMAND ${TON_RUN_DEPENDENCY} ${CMAKE_COMMAND} -E chdir ${ZLIB_BUILD_DIR} ${CMAKE_COMMAND} -E env
        CC=${ZLIB_CC}
        AR=${ZLIB_AR}
        RANLIB=${ZLIB_RANLIB}
        CFLAGS=${ZLIB_CFLAGS}
        make clean
      COMMAND ${TON_RUN_DEPENDENCY} ${CMAKE_COMMAND} -E chdir ${ZLIB_BUILD_DIR} ${CMAKE_COMMAND} -E env
        CC=${ZLIB_CC}
        AR=${ZLIB_AR}
        RANLIB=${ZLIB_RANLIB}
        CFLAGS=${ZLIB_CFLAGS}
        make -j16
      COMMAND ${TON_RUN_DEPENDENCY} ${CMAKE_COMMAND} -E chdir ${ZLIB_BUILD_DIR} ${CMAKE_COMMAND} -E env
        CC=${ZLIB_CC}
        AR=${ZLIB_AR}
        RANLIB=${ZLIB_RANLIB}
        CFLAGS=${ZLIB_CFLAGS}
        make install
      ${ZLIB_POST_INSTALL_COMMANDS}
      COMMENT "Build zlib"
      DEPENDS ${ZLIB_SOURCES}
      OUTPUT ${ZLIB_LIBRARY}
    )
  endif()
endif()

set(ZLIB_LIBRARY ${ZLIB_LIBRARY} CACHE FILEPATH "Zlib library" FORCE)
set(ZLIB_LIBRARIES ${ZLIB_LIBRARY} CACHE STRING "Zlib libraries" FORCE)
set(ZLIB_INCLUDE_DIR ${ZLIB_INCLUDE_DIR} CACHE PATH "Zlib include dir" FORCE)
set(ZLIB_INCLUDE_DIRS ${ZLIB_INCLUDE_DIR} CACHE PATH "Zlib include dir" FORCE)
if (NOT ZLIB_LIBRARY_DIRS)
  get_filename_component(ZLIB_LIBRARY_DIRS "${ZLIB_LIBRARY}" DIRECTORY)
endif()
set(ZLIB_LIBRARY_DIRS ${ZLIB_LIBRARY_DIRS} CACHE PATH "Zlib library dir" FORCE)
set(ZLIB_FOUND TRUE CACHE BOOL "Zlib found" FORCE)

add_custom_target(zlib DEPENDS ${ZLIB_LIBRARY})
