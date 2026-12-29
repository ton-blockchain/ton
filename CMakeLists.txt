cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

project(TON VERSION 0.5 LANGUAGES C CXX)

#Compilation database
set(CMAKE_EXPORT_COMPILE_COMMANDS 1)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Define the two required variables before including the source code for watching a git repository.
# Only set up git tracking if not already done at a higher level
if(NOT TARGET git)
  set(PRE_CONFIGURE_FILE "git.cc.in")
  set(POST_CONFIGURE_FILE "${CMAKE_CURRENT_BINARY_DIR}/git.cc")
  include(git_watcher.cmake)

  # Create a library out of the compiled post-configure file.
  add_library(git STATIC ${POST_CONFIGURE_FILE})
  target_include_directories(git PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  add_dependencies(git check_git)
endif()

# Prevent in-source build
get_filename_component(TON_REAL_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
get_filename_component(TON_REAL_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}" REALPATH)

if (TON_REAL_BINARY_DIR STREQUAL TON_REAL_SOURCE_DIR)
  message("  Out-of-source build should be used to build TON.")
  message("  You need to remove the files already created by CMake and")
  message("  rerun CMake from a new directory:")
  message("  rm -rf CMakeFiles CMakeCache.txt")
  message("  mkdir build")
  message("  cd build")
  message("  cmake ..")
  message(FATAL_ERROR "In-source build failed.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)
set(CMAKE_CXX_EXTENSIONS FALSE)

set(CMAKE_COLOR_DIAGNOSTICS TRUE)

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(GCC 1)
elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  set(CLANG 1)
elseif (CMAKE_CXX_COMPILER_ID STREQUAL "Intel")
  set(INTEL 1)
elseif (NOT MSVC)
  message(FATAL_ERROR "Compiler isn't supported")
endif()

if (MINGW)
  if (NOT CMAKE_AR OR NOT EXISTS "${CMAKE_AR}")
    find_program(TON_LLVM_AR NAMES llvm-ar)
    if (TON_LLVM_AR)
      set(CMAKE_AR "${TON_LLVM_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
  endif()
  if (NOT CMAKE_RANLIB OR NOT EXISTS "${CMAKE_RANLIB}")
    find_program(TON_LLVM_RANLIB NAMES llvm-ranlib ranlib)
    if (TON_LLVM_RANLIB)
      set(CMAKE_RANLIB "${TON_LLVM_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
  # OpenSSL static libs need Windows socket/crypto system libs on MinGW.
  link_libraries(ws2_32 crypt32)
endif()

#BEGIN internal
option(BUILD_SHARED_LIBS "Use \"ON\" to build shared libraries instead of static where it's not specified (not recommended)" OFF)
option(USE_EMSCRIPTEN "Use \"ON\" for config building wasm." OFF)
option(TON_ONLY_TONLIB "Use \"ON\" to build only tonlib." OFF)
if (USE_EMSCRIPTEN)
  set(TON_ONLY_TONLIB true)
endif()
if (TON_ONLY_TONLIB)
  set(NOT_TON_ONLY_TONLIB false)
else()
  set(NOT_TON_ONLY_TONLIB true)
endif()
option(TON_USE_ROCKSDB "Use \"ON\" to enable RocksDb." ${NOT_TON_ONLY_TONLIB})
option(TON_USE_ABSEIL "Use \"ON\" to enable Abseil." ${NOT_TON_ONLY_TONLIB})
option(TON_USE_JEMALLOC "Use \"ON\" to enable JeMalloc." OFF)
#END internal

option(TONLIB_ENABLE_JNI "Use \"ON\" to enable JNI-compatible TonLib API.")
option(TON_USE_ASAN "Use \"ON\" to enable AddressSanitizer." OFF)
option(TON_USE_TSAN "Use \"ON\" to enable ThreadSanitizer." OFF)
option(TON_USE_UBSAN "Use \"ON\" to enable UndefinedBehaviorSanitizer." OFF)
option(TON_USE_COVERAGE "Use \"ON\" to enable code coverage with gcov." OFF)
set(TON_ARCH "native" CACHE STRING "Architecture, will be passed to -march=")

option(TON_INSERT_GDB_HOOKS "Insert GDB hooks" OFF)

#BEGIN M1 support
EXECUTE_PROCESS( COMMAND uname -m COMMAND tr -d '\n' OUTPUT_VARIABLE ARCHITECTURE )

if ((ARCHITECTURE MATCHES "arm64") AND (CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND
    (CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 13.0)) # only clang 13+ supports cpu=apple-m1
    set(TON_ARCH "apple-m1")
endif()
#END M1 support

option(TON_WERROR_BUILD "Use -Werror" OFF)

# If we want to check -Werror build in CI, we want to use it for third party projects as well but we
# don't want to force our warning options on them.
if (TON_WERROR_BUILD)
  add_compile_options(-Werror)
endif()

# Configure CCache before any bundled dependencies are configured or built.
find_program(CCACHE_FOUND ccache)
if (CCACHE_FOUND)
  if (NOT DEFINED CMAKE_C_COMPILER_LAUNCHER AND NOT DEFINED CMAKE_CXX_COMPILER_LAUNCHER)
    set(TON_CCACHE_LAUNCHER "${CCACHE_FOUND}")
    if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TON_ARCH STREQUAL "native")
      # Older ccache versions don't distinguish -march=native on different CPUs.
      separate_arguments(TON_NATIVE_COMPILER_ARG1 NATIVE_COMMAND "${CMAKE_CXX_COMPILER_ARG1}")
      execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env LC_ALL=C
          "${CMAKE_CXX_COMPILER}" ${TON_NATIVE_COMPILER_ARG1} -march=native "-###" -E -x c++ /dev/null
        RESULT_VARIABLE TON_NATIVE_OPTIONS_RESULT
        ERROR_VARIABLE TON_NATIVE_OPTIONS
        OUTPUT_QUIET
        TIMEOUT 10
      )
      execute_process(
        COMMAND "${CCACHE_FOUND}" --get-config extra_files_to_hash
        RESULT_VARIABLE TON_CCACHE_CONFIG_RESULT
        OUTPUT_VARIABLE TON_CCACHE_CONFIG_EXTRAFILES
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        TIMEOUT 10
      )
      if (TON_NATIVE_OPTIONS_RESULT STREQUAL "0" AND TON_NATIVE_OPTIONS MATCHES "cc1"
          AND TON_CCACHE_CONFIG_RESULT STREQUAL "0")
        set(TON_NATIVE_OPTIONS_FILE "${CMAKE_CURRENT_BINARY_DIR}/ccache-native-options.txt")
        file(WRITE "${TON_NATIVE_OPTIONS_FILE}" "${TON_NATIVE_OPTIONS}")
        set(TON_CCACHE_EXTRAFILES "${TON_NATIVE_OPTIONS_FILE}")
        if (NOT TON_CCACHE_CONFIG_EXTRAFILES STREQUAL "")
          string(APPEND TON_CCACHE_EXTRAFILES ":${TON_CCACHE_CONFIG_EXTRAFILES}")
        endif()
        set(TON_CCACHE_LAUNCHER "${CMAKE_COMMAND}" -E env
          "CCACHE_EXTRAFILES=${TON_CCACHE_EXTRAFILES}" "${CCACHE_FOUND}")
      else()
        message(STATUS "Skipping ccache: could not configure native CPU cache inputs")
        set(TON_CCACHE_LAUNCHER "")
      endif()
    endif()
    if (TON_CCACHE_LAUNCHER)
      message(STATUS "Using ccache")
      set(CMAKE_C_COMPILER_LAUNCHER "${TON_CCACHE_LAUNCHER}")
      set(CMAKE_CXX_COMPILER_LAUNCHER "${TON_CCACHE_LAUNCHER}")
    endif()
  endif()
else()
  message(STATUS "Could NOT find ccache")
endif()

# Ensure custom build modules (including OpenSSL/Sodium) are available early for QUIC/crypto checks.
set(CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/CMake" ${CMAKE_MODULE_PATH})
# Keep full dependency output for verbose builds and hosts without Python.
if (CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin|Windows)$" AND NOT USE_EMSCRIPTEN AND NOT CMAKE_VERBOSE_MAKEFILE)
  find_package(Python3 QUIET COMPONENTS Interpreter)
  if (Python3_Interpreter_FOUND)
    set(TON_RUN_DEPENDENCY "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/CMake/run_dependency.py"
        "${CMAKE_BINARY_DIR}/dependency-logs")
  endif()
endif()
include(BuildOpenSSL)
include(BuildSodium)
include(BuildLZ4)

if (USE_EMSCRIPTEN OR EMSCRIPTEN)
  set(SODIUM_ROOT_DIR ${CMAKE_BINARY_DIR}/3pp_emscripten/libsodium CACHE PATH "Sodium root directory" FORCE)
  if (EXISTS ${SODIUM_ROOT_DIR}/lib/libsodium.a)
    set(SODIUM_LIBRARY_PATH ${SODIUM_ROOT_DIR}/lib/libsodium.a)
    set(SODIUM_INCLUDE_PATH ${SODIUM_ROOT_DIR}/include)
  else()
    set(SODIUM_LIBRARY_PATH ${SODIUM_ROOT_DIR}/src/libsodium/.libs/libsodium.a)
    set(SODIUM_INCLUDE_PATH ${SODIUM_ROOT_DIR}/src/libsodium/include)
  endif()
  set(SODIUM_LIBRARY_RELEASE ${SODIUM_LIBRARY_PATH} CACHE FILEPATH "Sodium release library" FORCE)
  set(SODIUM_LIBRARY_DEBUG ${SODIUM_LIBRARY_PATH} CACHE FILEPATH "Sodium debug library" FORCE)
  set(SODIUM_INCLUDE_DIR ${SODIUM_INCLUDE_PATH} CACHE PATH "Sodium include directory" FORCE)
  set(SODIUM_FOUND TRUE CACHE BOOL "Sodium found" FORCE)
endif()

#message("Add OpenSSL")
#add_subdirectory(third-party/openssl EXCLUDE_FROM_ALL)

if (TON_USE_ROCKSDB)
  message("Add rocksdb")
  function(rocksdb_scope)
    if (ANDROID OR (TON_ARCH AND NOT TON_ARCH STREQUAL "native"))
      set(PORTABLE ON CACHE BOOL "")
    endif()
    set(WITH_GFLAGS OFF CACHE BOOL "")
    set(WITH_TESTS OFF CACHE BOOL "")
    set(WITH_TOOLS OFF CACHE BOOL "")
    set(USE_RTTI ON CACHE BOOL "")
    set(FAIL_ON_WARNINGS OFF CACHE BOOL "")
    set(WITH_ASAN ${TON_USE_ASAN} CACHE BOOL "")
    set(WITH_TSAN ${TON_USE_TSAN} CACHE BOOL "")
    set(WITH_UBSAN ${TON_USE_UBSAN} CACHE BOOL "")
    # Preserve the parent compiler launchers, including when caching is disabled.
    # RocksDB otherwise replaces them with plain ccache.
    set(CCACHE_FOUND OFF)
    if (CLANG AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
      # RocksDB uses offsetof in its option tables, an empty Windows prefetch macro,
      # and the MSVC-only /Gm- flag in its Debug and Release configurations.
      string(APPEND CMAKE_CXX_FLAGS " /clang:-Wno-unused-variable /clang:-Wno-invalid-offsetof"
                                    " -Wno-unused-command-line-argument")
    endif()
    add_subdirectory(third-party/rocksdb EXCLUDE_FROM_ALL)
    # Broken CMake in rocksdb alters properties it has no business changing.
    set_property(GLOBAL PROPERTY RULE_LAUNCH_COMPILE)
    set_property(GLOBAL PROPERTY RULE_LAUNCH_LINK)
  endfunction()
  rocksdb_scope()
endif()

if (TON_USE_ASAN)
  add_compile_options(-fsanitize=address)
  add_link_options(-fsanitize=address)
  add_definitions(-DTD_USE_ASAN=1)
endif()
if (TON_USE_TSAN)
  add_compile_options(-fsanitize=thread)
  add_link_options(-fsanitize=thread)
endif()
if (TON_USE_UBSAN)
  add_compile_options(-fsanitize=undefined)
  add_link_options(-fsanitize=undefined)
endif()

if (TON_USE_ABSEIL)
  message("Add abseil-cpp")
  function(abseil_scope)
    set(ABSL_PROPAGATE_CXX_STD TRUE)
    set(CMAKE_POLICY_VERSION_MINIMUM "3.10")
    add_subdirectory(third-party/abseil-cpp EXCLUDE_FROM_ALL)
  endfunction()
  abseil_scope()
  set(ABSL_FOUND 1)
endif()

if (WIN32)
  message("Add wingetopt")
  function(wingetopt_scope)
    set(CMAKE_POLICY_VERSION_MINIMUM "3.10")
    add_subdirectory(third-party/wingetopt EXCLUDE_FROM_ALL)
  endfunction()
  wingetopt_scope()
  set(WINGETOPT_FOUND 1)
endif()

set(CRC32C_BUILD_TESTS OFF CACHE BOOL "Build CRC32C's unit tests")
set(CRC32C_BUILD_BENCHMARKS OFF CACHE BOOL "Build CRC32C's benchmarks")
set(CRC32C_USE_GLOG OFF CACHE BOOL "Build CRC32C's tests with Google Logging")
set(CRC32C_INSTALL OFF CACHE BOOL "Install CRC32C's header and library")
message("Add crc32c")
function(crc32_scope)
  set(CMAKE_POLICY_VERSION_MINIMUM "3.10")
  set(CRC32C_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third-party/crc32c")
  set(CRC32C_SUBDIR_SOURCE "${CRC32C_SOURCE_DIR}")
  set(CRC32C_SUBDIR_BINARY "")
  if (WIN32 AND CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
    set(CRC32C_PATCHED_SOURCE_PARENT "${CMAKE_CURRENT_BINARY_DIR}/third-party-src")
    set(CRC32C_PATCHED_SOURCE_DIR "${CRC32C_PATCHED_SOURCE_PARENT}/crc32c")
    set(CRC32C_SUBDIR_BINARY "${CMAKE_CURRENT_BINARY_DIR}/third-party/crc32c-clang-cl")
    file(REMOVE_RECURSE "${CRC32C_PATCHED_SOURCE_DIR}")
    file(MAKE_DIRECTORY "${CRC32C_PATCHED_SOURCE_PARENT}")
    file(COPY "${CRC32C_SOURCE_DIR}" DESTINATION "${CRC32C_PATCHED_SOURCE_PARENT}")
    set(CRC32C_CMAKE_FILE "${CRC32C_PATCHED_SOURCE_DIR}/CMakeLists.txt")
    include("${CMAKE_CURRENT_SOURCE_DIR}/CMake/PatchCRC32C.cmake")
    set(CRC32C_SUBDIR_SOURCE "${CRC32C_PATCHED_SOURCE_DIR}")
  endif()
  if (NOT MSVC)
    # fix aarch64 build @ crc32c/src/crc32c_arm64_linux_check.h
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-error=address")
  endif()
  if (CRC32C_SUBDIR_BINARY)
    add_subdirectory("${CRC32C_SUBDIR_SOURCE}" "${CRC32C_SUBDIR_BINARY}" EXCLUDE_FROM_ALL)
  else()
    add_subdirectory("${CRC32C_SUBDIR_SOURCE}" EXCLUDE_FROM_ALL)
  endif()
endfunction()
crc32_scope()
set(CRC32C_FOUND 1)

option(USE_QUIC "use ngtcp2 QUIC library" ON)
if (USE_QUIC)
  # Set OpenSSL paths to use our custom-built OpenSSL with QUIC support
  # Use CACHE variables to override find_package(OpenSSL) behavior
  if (USE_EMSCRIPTEN OR EMSCRIPTEN)
    set(OPENSSL_ROOT_DIR ${CMAKE_BINARY_DIR}/3pp_emscripten/openssl_em CACHE PATH "OpenSSL root directory" FORCE)
    set(OPENSSL_INCLUDE_DIR ${OPENSSL_ROOT_DIR}/include CACHE PATH "OpenSSL include directory" FORCE)
    set(OPENSSL_CRYPTO_LIBRARY ${OPENSSL_ROOT_DIR}/libcrypto.a CACHE FILEPATH "OpenSSL crypto library" FORCE)
    set(OPENSSL_SSL_LIBRARY ${OPENSSL_ROOT_DIR}/libssl.a CACHE FILEPATH "OpenSSL SSL library" FORCE)
  elseif (ANDROID)
    include(AndroidThirdParty)
    set(OPENSSL_ROOT_DIR ${CMAKE_BINARY_DIR}/third-party/openssl-android-${TON_ANDROID_OPENSSL_DIR} CACHE PATH "OpenSSL root directory" FORCE)
    set(OPENSSL_INCLUDE_DIR ${OPENSSL_ROOT_DIR}/include CACHE PATH "OpenSSL include directory" FORCE)
    set(OPENSSL_CRYPTO_LIBRARY ${OPENSSL_ROOT_DIR}/libcrypto.a CACHE FILEPATH "OpenSSL crypto library" FORCE)
    set(OPENSSL_SSL_LIBRARY ${OPENSSL_ROOT_DIR}/libssl.a CACHE FILEPATH "OpenSSL SSL library" FORCE)
  elseif (MSVC)
    set(OPENSSL_ROOT_DIR ${CMAKE_BINARY_DIR}/third-party/openssl CACHE PATH "OpenSSL root directory" FORCE)
    set(OPENSSL_INCLUDE_DIR ${OPENSSL_ROOT_DIR}/include CACHE PATH "OpenSSL include directory" FORCE)
    set(OPENSSL_CRYPTO_LIBRARY ${OPENSSL_ROOT_DIR}/lib/libcrypto.lib CACHE FILEPATH "OpenSSL crypto library" FORCE)
    set(OPENSSL_SSL_LIBRARY ${OPENSSL_ROOT_DIR}/lib/libssl.lib CACHE FILEPATH "OpenSSL SSL library" FORCE)
  else()
    set(OPENSSL_ROOT_DIR ${CMAKE_BINARY_DIR}/third-party/openssl CACHE PATH "OpenSSL root directory" FORCE)
    set(OPENSSL_INCLUDE_DIR ${CMAKE_BINARY_DIR}/third-party/openssl/include CACHE PATH "OpenSSL include directory" FORCE)
    set(OPENSSL_CRYPTO_LIBRARY ${CMAKE_BINARY_DIR}/third-party/openssl/lib/libcrypto.a CACHE FILEPATH "OpenSSL crypto library" FORCE)
    set(OPENSSL_SSL_LIBRARY ${CMAKE_BINARY_DIR}/third-party/openssl/lib/libssl.a CACHE FILEPATH "OpenSSL SSL library" FORCE)
  endif()
  set(OPENSSL_LIBRARIES ${OPENSSL_SSL_LIBRARY} ${OPENSSL_CRYPTO_LIBRARY} ${CMAKE_DL_LIBS} ${CMAKE_THREAD_LIBS_INIT}
    CACHE STRING "OpenSSL libraries" FORCE)
  if (MSVC)
    set(OPENSSL_LIBRARIES ${OPENSSL_LIBRARIES} crypt32 CACHE STRING "OpenSSL libraries" FORCE)
  endif()
  set(OPENSSL_FOUND TRUE CACHE BOOL "OpenSSL found" FORCE)

  function(ngtcp2_scope)
    set(BUILD_TESTING OFF)
    message("Add ngtcp2 with custom OpenSSL from ${OPENSSL_ROOT_DIR}")
    if (MINGW)
      # Assume QUIC support for the custom OpenSSL to avoid MSYS2 patching issues.
      set(HAVE_SSL_SET_QUIC_TLS_CBS TRUE CACHE BOOL "OpenSSL QUIC support" FORCE)
    endif()
    add_subdirectory(third-party/ngtcp2 EXCLUDE_FROM_ALL)
    if (CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
      # ngtcp2 sets its own -Wall, which clang-cl interprets as -Weverything.
      foreach(target ngtcp2 ngtcp2_static ngtcp2_crypto_ossl ngtcp2_crypto_ossl_static)
        if (TARGET ${target})
          get_target_property(flags ${target} COMPILE_FLAGS)
          if (flags)
            string(REGEX REPLACE "(^| )-Wall( |$)" "\\1/clang:-Wall\\2" flags "${flags}")
            set_property(TARGET ${target} PROPERTY COMPILE_FLAGS "${flags}")
          endif()
        endif()
      endforeach()
    endif()
    set(NGTCP2_ROOT ${CMAKE_SOURCE_DIR}/third-party/ngtcp2)
  endfunction()
  ngtcp2_scope()

  # Make sure ngtcp2 libraries depend on OpenSSL being built first
  add_dependencies(ngtcp2 OpenSSL)
  if (TARGET ngtcp2_crypto_quictls)
    add_dependencies(ngtcp2_crypto_quictls OpenSSL)
  endif()
endif ()

message("Add tl-parser")
add_subdirectory(third-party/tl-parser EXCLUDE_FROM_ALL)
if (CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  # The bundled Windows getopt implementation uses C declarations without prototypes.
  target_compile_options(tl-parser PRIVATE /clang:-Wno-deprecated-non-prototype)
endif()

message("Add ton")
include(BuildBLST)
include(BuildSECP256K1)
include(BuildLibbacktrace)
include(BuildMHD)
include(BuildZlib)


include(CheckCXXCompilerFlag)

set(CMAKE_THREAD_PREFER_PTHREAD ON)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
find_package(PkgConfig QUIET)

if (MINGW)
  option(TON_USE_STATIC_ZLIB "Prefer static zlib on MinGW to avoid runtime DLLs" ON)
  if (TON_USE_STATIC_ZLIB)
    set(ZLIB_USE_STATIC_LIBS ON)
  endif()
endif()

if (NOT ZLIB_FOUND)
  find_package(ZLIB REQUIRED)
  if (MINGW AND TON_USE_STATIC_ZLIB AND ZLIB_LIBRARY MATCHES "\\.dll\\.a$")
    get_filename_component(_zlib_lib_dir "${ZLIB_LIBRARY}" DIRECTORY)
    if (EXISTS "${_zlib_lib_dir}/libz.a")
      set(ZLIB_LIBRARY "${_zlib_lib_dir}/libz.a" CACHE FILEPATH "Zlib library" FORCE)
      set(ZLIB_LIBRARIES "${ZLIB_LIBRARY}" CACHE STRING "Zlib libraries" FORCE)
    endif()
    unset(_zlib_lib_dir)
  endif()
else()
  message(STATUS "Using zlib ${ZLIB_LIBRARIES}")
endif()


if (TON_ARCH AND NOT MSVC)
  if (NOT TON_ARCH STREQUAL TON_CHECKED_ARCH)
    unset(COMPILER_OPT_ARCH_SUPPORTED CACHE)
    set(TON_CHECKED_ARCH "${TON_ARCH}" CACHE INTERNAL "Architecture used in the compiler flag check")
  endif()
  CHECK_CXX_COMPILER_FLAG( "-march=${TON_ARCH}" COMPILER_OPT_ARCH_SUPPORTED )
  if (TON_ARCH STREQUAL "apple-m1")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -mcpu=${TON_ARCH}")
  elseif(COMPILER_OPT_ARCH_SUPPORTED)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -march=${TON_ARCH}")
  elseif(NOT TON_ARCH STREQUAL "native")
    message(FATAL_ERROR "Compiler doesn't support arch ${TON_ARCH}")
  endif()
endif()
if (THREADS_HAVE_PTHREAD_ARG)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -pthread")
endif()

if (TON_USE_JEMALLOC)
  find_package(jemalloc REQUIRED)
else()
  set(JEMALLOC_LIBRARIES "")
  set(JEMALLOC_FOUND FALSE)
endif()

if (NIX)
  find_package(Secp256k1 REQUIRED)
endif()


set(MEMPROF "" CACHE STRING "Use one of \"ON\", \"FAST\" or \"SAFE\" to enable memory profiling. \
Works under macOS and Linux when compiled using glibc. \
In FAST mode stack is unwinded only using frame pointers, which may fail. \
In SAFE mode stack is unwinded using backtrace function from execinfo.h, which may be very slow. \
By default both methods are used to achieve maximum speed and accuracy")

if (CLANG OR GCC)
  if (MEMPROF)
    check_cxx_compiler_flag(-no-pie CXX_NO_PIE_FLAG)
    if (CXX_NO_PIE_FLAG)
      set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -no-pie")
    elseif (APPLE)
      set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-no_pie")
    endif()
  endif()
endif()

if (MSVC)
  if (CMAKE_CXX_FLAGS_DEBUG MATCHES "/RTC1")
    string(REPLACE "/RTC1" " " CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
  endif()
  add_definitions(-D_SCL_SECURE_NO_WARNINGS -D_CRT_SECURE_NO_WARNINGS)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /W4 /wd4100 /wd4127 /wd4324 /wd4456 /wd4457 /wd4458 /wd4505 /wd4702")
  if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /clang:-Wno-c++98-compat /clang:-Wno-c++98-compat-pedantic /clang:-Wno-shadow")
  else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /MP")
    add_compile_options(/experimental:external /external:anglebrackets)
  endif()
  add_compile_options(/external:W0)
elseif (CLANG OR GCC)
  if (GCC)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fstrong-eval-order=some")
  endif()
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-omit-frame-pointer")
  if (APPLE)
    #use "-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/export_list" for exported symbols
    set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fvisibility=hidden -Wl,-dead_strip,-x,-S")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "${CMAKE_EXE_LINKER_FLAGS_RELEASE} -fvisibility=hidden -Wl,-dead_strip,-x,-S")
    # Generate dSYM bundles for proper stack traces with libbacktrace (for Ninja/Make generators)
    if(NOT DSYMUTIL_LINK_CONFIGURED AND NOT CMAKE_GENERATOR MATCHES "Xcode" AND CMAKE_BUILD_TYPE MATCHES "Debug|RelWithDebInfo")
      set(DSYMUTIL_LINK_CONFIGURED TRUE CACHE INTERNAL "dSYM generation configured in linker")
      set(CMAKE_C_LINK_EXECUTABLE "${CMAKE_C_LINK_EXECUTABLE} && dsymutil <TARGET>")
      set(CMAKE_CXX_LINK_EXECUTABLE "${CMAKE_CXX_LINK_EXECUTABLE} && dsymutil <TARGET>")
    endif()
  else()
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -ffunction-sections -fdata-sections")
    if (NOT USE_EMSCRIPTEN)
      set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,--gc-sections")
      if (NOT MINGW)
        set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,--exclude-libs,ALL")
      endif()
    endif()
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--gc-sections")
    if (NOT TON_USE_ASAN AND NOT TON_USE_TSAN AND NOT TON_USE_COVERAGE AND NOT MEMPROF)
      if (NOT USE_EMSCRIPTEN)
        if (NOT MINGW)
          set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--exclude-libs,ALL")
        endif()
      endif()
    endif()
  endif()
endif()

if (WIN32)
  add_definitions(-DNTDDI_VERSION=0x06020000 -DWINVER=0x0602 -D_WIN32_WINNT=0x0602 -DNOMINMAX -DUNICODE -D_UNICODE)
endif()
if (CYGWIN)
  add_definitions(-D_DEFAULT_SOURCE=1 -DFD_SETSIZE=4096)
endif()

if (NOT ANDROID) # _FILE_OFFSET_BITS is broken in ndk r15 and r15b and doesn't work prior to Android 7.0
  add_definitions(-D_FILE_OFFSET_BITS=64)
endif()

if (TON_INSERT_GDB_HOOKS)
  add_compile_definitions(-DTON_INSERT_GDB_HOOKS=1)
endif()

set(INTERNAL_COMPILE "0")
#BEGIN internal
  add_definitions(-D_INTERNAL_COMPILE=1)
  set(INTERNAL_COMPILE "1")
#END internal

set(TONLIB_COMPILE "0")
#BEGIN tonlib
  add_definitions(-D_TONLIB_COMPILE=1)
  set(TONLIB_COMPILE "1")
#END tonlib

if (GCC OR CLANG)
  if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    # clang-cl interprets bare -Wall as MSVC /Wall, which enables -Weverything.
    add_compile_options(/clang:-Wall)
  else()
    add_compile_options(-Wall)
  endif()
  add_compile_options(-Wextra)

  add_compile_options(-Wpointer-arith)
  add_compile_options(-Wcast-qual)
  add_compile_options(-Wsign-compare)
  add_compile_options(-Wpointer-arith)
  add_compile_options(-Wvla)
  add_compile_options(-Wnon-virtual-dtor)
  add_compile_options(-Wconversion)

  # TODO: Either justify all of these or remove.
  add_compile_options(-Wno-tautological-compare)
  add_compile_options(-Wno-unused-parameter)
  add_compile_options(-Wno-sign-conversion)
  add_compile_options(-Wno-unused-private-field)
  add_compile_options(-Wno-redundant-move)

  if (GCC)
    add_compile_options(-Wimplicit-fallthrough=2)
    add_compile_options(-Wduplicated-branches)
    add_compile_options(-Wduplicated-cond)
    add_compile_options(-Walloc-zero)
    add_compile_options(-Wlogical-op)
  endif()
endif()

if (GCC OR CLANG)
  if (CMAKE_BUILD_TYPE MATCHES "RelWithDebInfo")
    # For historical reasons, CMake falls back to -O2 optimization level when CMAKE_BUILD_TYPE is
    # set to RelWithDebInfo.
    add_compile_options(-O3)
  endif()
endif()

if (TON_USE_COVERAGE)
  add_cxx_compiler_flag("-fprofile-arcs")
  add_cxx_compiler_flag("-ftest-coverage")
  add_cxx_compiler_flag("--coverage")
  add_cxx_compiler_flag("-O0")
  add_cxx_compiler_flag("-g")
  add_cxx_compiler_flag("-fno-inline")
  add_cxx_compiler_flag("-fno-inline-small-functions")
  add_cxx_compiler_flag("-fno-default-inline")
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fprofile-arcs -ftest-coverage --coverage")
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fprofile-arcs -ftest-coverage --coverage")
endif()
#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=thread")
#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=address")
#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=undefined")
#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fsanitize=leak")
#set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -finstrument-functions")

#BEGIN internal
option(TON_BUILD_DOCS "Build LaTeX/PDF documentation targets" OFF)
find_package(LATEX)
if (TON_BUILD_DOCS AND LATEX_FOUND)
  include(UseLATEX)
  add_latex_document(doc/ton.tex TARGET_NAME ton_white_paper)
  add_latex_document(doc/tvm.tex TARGET_NAME ton_vm_description)
  add_latex_document(doc/tblkch.tex TARGET_NAME ton_blockchain_description)
  add_latex_document(doc/fiftbase.tex TARGET_NAME fift_basic_description)
elseif (TON_BUILD_DOCS)
  message(STATUS "Could NOT find LATEX (this is NOT an error)")
endif()
#END internal

if (NOT OPENSSL_FOUND)
  find_package(OpenSSL REQUIRED)
endif()

function(target_link_libraries_system target)
  set(libs ${ARGN})
  foreach(lib ${libs})
    get_target_property(lib_include_dirs ${lib} INTERFACE_INCLUDE_DIRECTORIES)
    target_include_directories(${target} SYSTEM PUBLIC ${lib_include_dirs})
    target_link_libraries(${target} PUBLIC ${lib})
  endforeach(lib)
endfunction(target_link_libraries_system)

add_custom_target(all-tests)

function(ton_test TEST_NAME)
  add_test(NAME ${TEST_NAME} COMMAND ${TEST_NAME} ${ARGN})
  add_dependencies(all-tests ${TEST_NAME})
endfunction()

enable_testing()

set(TDUTILS_MIME_TYPE OFF CACHE BOOL "Generate mime type conversion")
add_subdirectory(tdutils)
if (TARGET lz4 AND TARGET tdutils)
  add_dependencies(tdutils lz4)
endif()
add_subdirectory(memprof)
add_subdirectory(metrics)
add_subdirectory(tdactor)
add_subdirectory(tdnet)
if (TON_USE_ROCKSDB)
  option(TDDB_USE_ROCKSDB "Use rockdb" ON)
endif()
add_subdirectory(tddb)

# Keep the installed TD archives and their dependencies usable by native linkers.
set(ton_enable_validator_ipo OFF)
if(NOT TON_ONLY_TONLIB AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
   AND NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE
   AND NOT DEFINED CMAKE_INTERPROCEDURAL_OPTIMIZATION)
  include(CheckThinLTO)
  ton_check_release_ipo(ton_exe_ipo_supported ton_shared_ipo_supported)
  # BUILD_SHARED_LIBS can create shared targets even after the SDK is defined.
  if(ton_exe_ipo_supported AND (NOT BUILD_SHARED_LIBS OR ton_shared_ipo_supported))
    set(ton_enable_validator_ipo ON)
    message(STATUS "Enabling ThinLTO by default for Linux Clang Release validator builds")
    # Without Abseil the C++ SDK installs these archives too. Static TonlibJson
    # and emulator builds also need native objects for their consumers.
    if(ton_shared_ipo_supported AND TON_USE_ABSEIL AND NOT TONLIBJSON_STATIC AND NOT EMULATOR_STATIC)
      set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    endif()
  else()
    message(STATUS "Building without ThinLTO: a required Release IPO link check failed")
  endif()
endif()
add_subdirectory(tdtl)
add_subdirectory(tl)
add_subdirectory(terminal)
add_subdirectory(keys)
add_subdirectory(tl-utils)
add_subdirectory(adnl)
add_subdirectory(crypto)
add_subdirectory(lite-client)
add_subdirectory(emulator)
add_subdirectory(tolk)

#BEGIN tonlib
add_subdirectory(tonlib)
#END tonlib

# Temporary (?) move those two targets in TONLIB targets
add_subdirectory(common)
add_subdirectory(http)

#BEGIN internal
if (NOT TON_ONLY_TONLIB)
if(ton_enable_validator_ipo)
  # All installable SDK libraries have been defined. Enable IPO for validator
  # targets even when the SDK and validator are built together.
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()
add_subdirectory(tdfec)
add_subdirectory(keyring)
add_subdirectory(fec)
add_subdirectory(dht)
add_subdirectory(overlay)
add_subdirectory(validator)
if (NOT USE_EMSCRIPTEN AND NOT EMSCRIPTEN)
  add_subdirectory(blockchain-explorer)
endif()
add_subdirectory(validator-engine)
add_subdirectory(validator-engine-console)
add_subdirectory(create-hardfork)
add_subdirectory(dht-server)
add_subdirectory(utils)
add_subdirectory(benchmark)
endif()
#END internal

if (USE_QUIC)
  add_subdirectory(quic)
endif ()

if (NOT CMAKE_CROSSCOMPILING)
  if (TDUTILS_MIME_TYPE)
    set(TDMIME_AUTO tdmime_auto)
  endif()
  add_custom_target(prepare_cross_compiling DEPENDS tl_prepare_cross_compiling tlb_generate_block gen_fif ${TDMIME_AUTO})
endif()

#TESTS
add_executable(test-ed25519 test/test-td-main.cpp ${ED25519_TEST_SOURCE})
target_link_libraries(test-ed25519 PRIVATE ton_crypto)

add_executable(test-vm test/test-td-main.cpp ${TONVM_TEST_SOURCE})
target_link_libraries(test-vm PRIVATE ton_crypto fift-lib)

add_executable(test-smartcont test/test-td-main.cpp ${SMARTCONT_TEST_SOURCE})
target_link_libraries(test-smartcont PRIVATE smc-envelope fift-lib ton_db)

add_executable(test-bigint ${BIGINT_TEST_SOURCE})
target_link_libraries(test-bigint PRIVATE ton_crypto)

if (WINGETOPT_FOUND)
  target_link_libraries_system(test-bigint wingetopt)
endif()

add_executable(test-cells test/test-td-main.cpp ${CELLS_TEST_SOURCE})
target_link_libraries(test-cells PRIVATE ton_crypto)

add_executable(test-boc-compression test/test-td-main.cpp ${BOC_COMPRESSION_TEST_SOURCE})
target_link_libraries(test-boc-compression PRIVATE ton_crypto)

add_executable(test-fift test/test-td-main.cpp ${FIFT_TEST_SOURCE})
target_link_libraries(test-fift PRIVATE fift-lib)

add_executable(test-tdutils test/test-td-main.cpp ${TDUTILS_TEST_SOURCE})
target_link_libraries(test-tdutils PRIVATE tdutils ${CMAKE_THREAD_LIBS_INIT} memprof ${JEMALLOC_LIBRARIES})

add_executable(test-tdactor test/test-td-main.cpp ${TDACTOR_TEST_SOURCE})
target_link_libraries(test-tdactor PRIVATE tdactor ${CMAKE_THREAD_LIBS_INIT})

add_executable(test-net test/test-td-main.cpp ${NET_TEST_SOURCE})
target_link_libraries(test-net PRIVATE tdnet tdutils ${CMAKE_THREAD_LIBS_INIT})

#BEGIN tonlib
add_executable(test-tonlib ${TONLIB_ONLINE_TEST_SOURCE})
target_link_libraries(test-tonlib tdactor adnllite tl_api ton_crypto tl_tonlib_api tonlib)

add_executable(test-tonlib-offline test/test-td-main.cpp ${TONLIB_OFFLINE_TEST_SOURCE})
target_link_libraries(test-tonlib-offline tdactor adnllite tl_api ton_crypto fift-lib tl_tonlib_api tonlib)

if (NOT CMAKE_CROSSCOMPILING)
  add_dependencies(test-tonlib-offline gen_fif)
endif()
#END tonlib

#BEGIN internal
if (NOT TON_ONLY_TONLIB)
add_executable(test-db test/test-td-main.cpp ${TONDB_TEST_SOURCE})
target_link_libraries(test-db PRIVATE ton_db memprof tdfec)

add_executable(test-rocksdb test/test-rocksdb.cpp)
target_link_libraries(test-rocksdb PRIVATE memprof tddb tdutils)

add_executable(test-tddb test/test-td-main.cpp ${TDDB_TEST_SOURCE})
target_link_libraries(test-tddb PRIVATE tdutils tddb ${CMAKE_THREAD_LIBS_INIT} memprof)

add_executable(test-fec test/test-td-main.cpp ${FEC_TEST_SOURCE})
target_link_libraries(test-fec PRIVATE tdfec tdutils ${CMAKE_THREAD_LIBS_INIT})

add_executable(test-hello-world test/test-hello-world.cpp )
target_link_libraries(test-hello-world tl_api ton_crypto)

add_executable(test-adnl test/test-adnl.cpp)
target_link_libraries(test-adnl adnl adnltest dht tl_api)
add_executable(test-dht test/test-dht.cpp)
target_link_libraries(test-dht adnl adnltest dht tl_api)
add_executable(bench-transport test/net/bench-transport.cpp)
target_link_libraries(bench-transport adnl dht tl_api quic metrics ${JEMALLOC_LIBRARIES})
add_executable(bench-adnl-quic-message test/net/bench-adnl-quic-message.cpp)
target_link_libraries(bench-adnl-quic-message adnl dht tl_api quic ${JEMALLOC_LIBRARIES})
add_executable(test-quic-sender test/net/test-quic-sender.cpp)
target_link_libraries(test-quic-sender adnl dht tl_api quic)

add_executable(test-overlay test/test-overlay.cpp)
target_link_libraries(test-overlay overlay tdutils tdactor adnl adnltest tl_api dht )
add_executable(plumtree-graph-sim
  test/plumtree/plumtree-graph-sim.cpp
  test/plumtree/graph.cpp
  test/plumtree/scheduler.cpp
  test/plumtree/transport.cpp
  test/plumtree/util.cpp
)
target_link_libraries(plumtree-graph-sim overlay tdutils tdactor adnl adnltest tl_api dht )
add_test(NAME plumtree-graph-sim-smoke COMMAND plumtree-graph-sim --smoke)
add_test(NAME plumtree-graph-sim-simple-smoke COMMAND plumtree-graph-sim --smoke --broadcast-mode simple)
add_dependencies(all-tests plumtree-graph-sim)
add_executable(test-ton-collator test/test-ton-collator.cpp)
target_link_libraries(test-ton-collator overlay tdutils tdactor adnl tl_api dht
  validator-disk ton_validator validator-disk )

add_executable(test-http test/test-http.cpp)
target_link_libraries(test-http PRIVATE tonhttp)

add_executable(test-emulator test/test-td-main.cpp emulator/test/emulator-tests.cpp)
target_link_libraries(test-emulator PRIVATE emulator)

get_directory_property(HAS_PARENT PARENT_DIRECTORY)
if (HAS_PARENT)
  set(ALL_TEST_SOURCE
          ${TDUTILS_TEST_SOURCE}
          ${TDACTOR_TEST_SOURCE}
          ${NET_TEST_SOURCE}
          ${TDDB_TEST_SOURCE}
          ${FEC_TEST_SOURCE}
          ${ED25519_TEST_SOURCE}
          ${BOC_COMPRESSION_TEST_SOURCE}
          ${TONDB_TEST_SOURCE}
          ${BIGNUM_TEST_SOURCE}
          ${CELLS_TEST_SOURCE}
          PARENT_SCOPE)
endif()
add_library(all_tests INTERFACE)
target_link_libraries(all_tests INTERFACE tdutils tdactor tdnet tdfec ton_db ton_crypto fift-lib)
endif()
#END internal

include(CMake/TestGroups.cmake)
set(TON_REGRESSION_TESTS test-vm test-fift test-cells test-boc-compression)

ton_test(test-ed25519)
ton_test(test-bigint)
foreach(target IN LISTS TON_REGRESSION_TESTS)
  ton_isolated_test(${target} ${target})
endforeach()
ton_test(test-smartcont)
ton_test(test-net)
ton_test(test-tdactor)

#BEGIN tonlib
include(test/tdutils-tests.cmake)
# The spin barriers in these tests slow down sharply under oversubscription.
set_tests_properties(test-tdactor test-tdutils-queues PROPERTIES PROCESSORS 3)
ton_test(test-tonlib-offline)
#END tonlib

if (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT NIX)
  add_test(
    NAME test-tolk-runner-utf8
    COMMAND ${CMAKE_COMMAND} -E env "LC_ALL=C" "PYTHONCOERCECLOCALE=0" "PYTHONUTF8=0"
      "TOLK_EXECUTABLE=$<TARGET_FILE:tolk>" "FIFT_EXECUTABLE=$<TARGET_FILE:fift>"
      "TOLK_STDLIB=${CMAKE_CURRENT_SOURCE_DIR}/crypto/smartcont/tolk-stdlib"
      "FIFTPATH=${CMAKE_CURRENT_SOURCE_DIR}/crypto/fift/lib"
      python3 tolk-tester.py tests/ strings-tests.tolk
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tolk-tester)
endif()

# FunC tests
if (NOT NIX)
    if (MSVC)
      set(PYTHON_VER "python")
    else()
      set(PYTHON_VER "python3")
    endif()
    add_test(
      NAME test-func
      COMMAND ${PYTHON_VER} run_tests.py tests/
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/crypto/func/auto-tests)
    if (WIN32)
        set_property(TEST test-func PROPERTY ENVIRONMENT
          "FUNC_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/func.exe"
          "FIFT_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/fift.exe"
          "FIFTPATH=${CMAKE_CURRENT_SOURCE_DIR}/crypto/fift/lib/")
    else()
        set_property(TEST test-func PROPERTY ENVIRONMENT
          "FUNC_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/func"
          "FIFT_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/fift"
          "FIFTPATH=${CMAKE_CURRENT_SOURCE_DIR}/crypto/fift/lib/")
    endif()

    add_test(
      NAME test-func-legacy
      COMMAND ${PYTHON_VER} legacy_tester.py
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/crypto/func/auto-tests)
    if (WIN32)
        set_property(TEST test-func-legacy PROPERTY ENVIRONMENT
          "FUNC_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/func.exe"
          "FIFT_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/fift.exe"
          "FIFTPATH=${CMAKE_CURRENT_SOURCE_DIR}/crypto/fift/lib/")
    else()
        set_property(TEST test-func-legacy PROPERTY ENVIRONMENT
          "FUNC_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/func"
          "FIFT_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/fift"
          "FIFTPATH=${CMAKE_CURRENT_SOURCE_DIR}/crypto/fift/lib/")
    endif()
endif()

# Tolk tests
if (NOT NIX)
    if (MSVC)
      set(PYTHON_VER "python")
    else()
      set(PYTHON_VER "python3")
    endif()
    add_test(
      NAME test-tolk
      COMMAND ${PYTHON_VER} tolk-tester.py tests/
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tolk-tester)
    if (WIN32)
        set_property(TEST test-tolk PROPERTY ENVIRONMENT
          "TOLK_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/tolk/tolk.exe"
          "FIFT_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/fift.exe"
          "FIFTPATH=${CMAKE_CURRENT_SOURCE_DIR}/crypto/fift/lib/")
    else()
        set_property(TEST test-tolk PROPERTY ENVIRONMENT
          "TOLK_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/tolk/tolk"
          "FIFT_EXECUTABLE=${CMAKE_CURRENT_BINARY_DIR}/crypto/fift"
          "FIFTPATH=${CMAKE_CURRENT_SOURCE_DIR}/crypto/fift/lib/")
    endif()
endif()

#BEGIN internal
if (NOT TON_ONLY_TONLIB)
ton_test(test-adnl)
ton_test(test-dht)
include(test/net/quic-sender-tests.cmake)
ton_test(test-emulator)

ton_test(test-fec)
list(APPEND TON_REGRESSION_TESTS test-tddb test-db)
ton_isolated_test(test-tddb test-tddb)
include(test/db-tests.cmake)

# The 16-thread benchmarks interfere with one another and QUIC bandwidth assertions.
set_tests_properties(test-db-sha-threaded test-tdutils-hash-map-threaded test-quic-sender-bandwidth
  PROPERTIES RESOURCE_LOCK high_cpu)
# Schedule the longest groups early. Pair the threaded benchmarks with
# restart scenarios that spend most of their time waiting for timeouts.
set_tests_properties(test-db-sha-threaded test-tdutils-hash-map-threaded PROPERTIES PROCESSORS 2 COST 3)
set_tests_properties(test-quic-sender-repeated-restart test-quic-sender-restart PROPERTIES COST 2)
set_tests_properties(test-db-dynamic-boc2 test-db-dynamic-boc-threads test-db-dynamic-boc-actors PROPERTIES COST 1)

add_subdirectory(test)
endif()
#END internal
