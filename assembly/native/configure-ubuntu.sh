#!/bin/bash

cmake_args=(
  -GNinja
  -DCMAKE_C_COMPILER=clang-22
  -DCMAKE_CXX_COMPILER=clang++-22
  -DCMAKE_BUILD_TYPE:STRING=Release
  "$@"
  ..
)

cmake "${cmake_args[@]}" || exit 1

# CMake may discard the configure arguments when switching a cached compiler.
if ! grep -qx 'CMAKE_BUILD_TYPE:STRING=Release' CMakeCache.txt; then
  cmake "${cmake_args[@]}"
fi
