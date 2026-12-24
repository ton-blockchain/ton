#!/bin/bash

with_tests=false
with_artifacts=false
with_ccache=false

while getopts 'tac' flag; do
  case "${flag}" in
    t) with_tests=true ;;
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
  -DTON_USE_JEMALLOC=ON
  -DTON_ARCH="${TON_ARCH:-native}"
  -DTON_WERROR_BUILD=OFF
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

if [ "$with_tests" = true ]; then
ninja fift func tolk tonlib tonlibjson tonlib-cli \
      validator-engine lite-client validator-engine-console blockchain-explorer \
      generate-random-id json2tlo dht-server http-proxy dht-ping-servers dht-resolve \
      create-state emulator proxy-liteserver all-tests
      test $? -eq 0 || { echo "Can't compile ton"; exit 1; }
else
ninja fift func tolk tonlib tonlibjson tonlib-cli \
      validator-engine lite-client validator-engine-console blockchain-explorer \
      generate-random-id json2tlo dht-server http-proxy \
      create-state emulator proxy-liteserver dht-ping-servers dht-resolve
      test $? -eq 0 || { echo "Can't compile ton"; exit 1; }
fi

# simple binaries' test
./validator-engine/validator-engine -V || exit 1
./lite-client/lite-client -V || exit 1
./crypto/fift  -V || exit 1

echo validator-engine
ldd ./validator-engine/validator-engine || exit 1
ldd ./validator-engine-console/validator-engine-console || exit 1
ldd ./crypto/fift || exit 1
echo blockchain-explorer
ldd ./blockchain-explorer/blockchain-explorer || exit 1
echo libtonlibjson.so
ldd ./tonlib/libtonlibjson.so || exit 1
echo libemulator.so
ldd ./emulator/libemulator.so  || exit 1

cd ..

if [ "$with_artifacts" = true ]; then
  rm -rf artifacts
  mkdir artifacts
  cp build/crypto/fift build/crypto/tlbc build/crypto/func build/tolk/tolk build/crypto/create-state build/blockchain-explorer/blockchain-explorer \
     build/validator-engine-console/validator-engine-console build/tonlib/tonlib-cli build/utils/proxy-liteserver \
     build/tonlib/libtonlibjson.so build/http/http-proxy \
     build/dht-server/dht-server build/lite-client/lite-client build/validator-engine/validator-engine \
     build/utils/generate-random-id build/utils/json2tlo build/emulator/libemulator.so \
     build/dht/dht-ping-servers build/dht/dht-resolve \
     artifacts
  test $? -eq 0 || { echo "Can't copy final binaries"; exit 1; }
  cp -R crypto/smartcont artifacts
  cp -R crypto/fift/lib artifacts
  chmod -R +x artifacts/*
fi

if [ "$with_tests" = true ]; then
  cd build || exit
  ctest --output-on-failure --timeout 1800
fi
