#!/bin/bash

#sudo apt-get update
#sudo apt-get install -y build-essential git cmake ninja-build automake libtool texinfo autoconf libc++-dev libc++abi-dev ccache

with_artifacts=false
with_ccache=false

while getopts 'tac' flag; do
  case "${flag}" in
    a) with_artifacts=true ;;
    c) with_ccache=true ;;
    *) break
       ;;
  esac
done

if [ "$with_ccache" = true ]; then
  mkdir -p ~/.ccache
  export CCACHE_DIR=~/.ccache
  ccache -M 0
  test $? -eq 0 || { echo "ccache not installed"; exit 1; }
else
  export CCACHE_DISABLE=1
fi

mkdir -p build && cd build || exit 1

cmake_args=(
  -GNinja
  -DCMAKE_C_COMPILER=clang-22
  -DCMAKE_CXX_COMPILER=clang++-22
  -DCMAKE_BUILD_TYPE:STRING=Release
  -DPORTABLE=ON
  -DTON_USE_JEMALLOC=OFF
  -DTON_WERROR_BUILD=OFF
  -DTON_ARCH="${TON_ARCH:-native}"
  ..
)
cached_compilers() {
  if [[ -f CMakeCache.txt ]]; then
    grep -E '^CMAKE_(C|CXX)_COMPILER:' CMakeCache.txt
  fi
}
previous_compilers=$(cached_compilers)
cmake "${cmake_args[@]}" || exit 1
# CMake resets other cache options when changing a configured compiler.
if [[ -n "$previous_compilers" && "$previous_compilers" != "$(cached_compilers)" ]]; then
  cmake "${cmake_args[@]}" || exit 1
fi

ninja tonlibjson emulator
test $? -eq 0 || { echo "Can't compile tonlibjson and emulator"; exit 1; }

cd ..

mkdir -p artifacts || exit 1
cp build/tonlib/libtonlibjson.so.0.5 artifacts/libtonlibjson.so || exit 1
cp build/emulator/libemulator.so artifacts/
