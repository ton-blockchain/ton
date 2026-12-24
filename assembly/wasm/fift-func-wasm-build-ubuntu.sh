#!/bin/bash

# Execute these prerequisites first
# sudo apt update
# sudo apt install -y build-essential git make cmake ninja-build clang libgflags-dev \
#                    libreadline-dev pkg-config libgsl-dev python3 python3-dev python3-pip \
#                    nodejs automake libtool libjemalloc-dev ccache

# wget https://apt.llvm.org/llvm.sh
# chmod +x llvm.sh
# sudo ./llvm.sh 22 clang

with_artifacts=false
scratch_new=false
with_ccache=false

while getopts 'afc' flag; do
  case "${flag}" in
    a) with_artifacts=true ;;
    f) scratch_new=true ;;
    c) with_ccache=true ;;
    *) break
       ;;
  esac
done

ROOT_DIR=$(pwd)
HOST_BUILD_DIR="$ROOT_DIR/build-wasm-host"
WASM_BUILD_DIR="$ROOT_DIR/build-wasm"
EMSCRIPTEN_3PP_DIR="$WASM_BUILD_DIR/3pp_emscripten"
build_jobs=${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}

if [ "$with_ccache" = true ]; then
  command -v ccache >/dev/null || { echo "ccache not installed"; exit 1; }
  unset CCACHE_DISABLE
  cache_root=${CCACHE_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/ton-wasm-ccache}
  export CCACHE_DIR="$cache_root/host"
else
  export CCACHE_DISABLE=1
fi

if [ "$scratch_new" = true ]; then
  rm -rf "$HOST_BUILD_DIR" "$WASM_BUILD_DIR" "$ROOT_DIR/emsdk" || exit 1
fi

cmake -S "$ROOT_DIR" -B "$HOST_BUILD_DIR" -GNinja \
  -DCMAKE_C_COMPILER=clang-22 -DCMAKE_CXX_COMPILER=clang++-22 \
  -DTON_USE_JEMALLOC=ON -DTONLIB_ENABLE_JNI=OFF -DCMAKE_BUILD_TYPE=Release || exit 1
cmake --build "$HOST_BUILD_DIR" --parallel "$build_jobs" \
  --target fift smc-envelope tl_generate_common || exit 1

mkdir -p "$EMSCRIPTEN_3PP_DIR" || exit 1

if [ ! -d "emsdk" ]; then
  git clone https://github.com/emscripten-core/emsdk.git || exit 1
fi

cd emsdk || exit
./emsdk install 4.0.17 || exit 1
./emsdk activate 4.0.17 || exit 1
EMSDK_DIR=$(pwd)

. "$EMSDK_DIR/emsdk_env.sh" || exit 1

cd "$ROOT_DIR" || exit 1

OPENSSL_DIR="$EMSCRIPTEN_3PP_DIR/openssl_em"
if [ ! -f "$OPENSSL_DIR/.build-complete" ]; then
  if [ ! -d "$OPENSSL_DIR/.git" ]; then
    git clone https://github.com/openssl/openssl "$OPENSSL_DIR" || exit 1
  fi
  cd "$OPENSSL_DIR" || exit 1
  emconfigure ./Configure linux-generic32 no-shared no-dso no-unit-test no-tests no-fuzz-afl no-fuzz-libfuzzer enable-quic || exit 1
  sed -i -e 's/CROSS_COMPILE=.*/CROSS_COMPILE=/g' -e 's/-ldl//g' -e 's/-O3/-Os/g' Makefile || exit 1
  emmake make depend && emmake make -j"$build_jobs" && touch .build-complete || exit 1
  cd "$ROOT_DIR" || exit 1
fi

ZLIB_DIR="$EMSCRIPTEN_3PP_DIR/zlib"
if [ ! -f "$ZLIB_DIR/.build-complete" ]; then
  if [ ! -d "$ZLIB_DIR/.git" ]; then
    git clone https://github.com/madler/zlib.git "$ZLIB_DIR" || exit 1
  fi
  cd "$ZLIB_DIR" || exit 1
  git checkout v1.3.1 && emconfigure ./configure --static || exit 1
  emmake make -j"$build_jobs" && touch .build-complete || exit 1
  cd "$ROOT_DIR" || exit 1
fi

LZ4_DIR="$EMSCRIPTEN_3PP_DIR/lz4"
if [ ! -f "$LZ4_DIR/.build-complete" ]; then
  if [ ! -d "$LZ4_DIR/.git" ]; then
    git clone https://github.com/lz4/lz4.git "$LZ4_DIR" || exit 1
  fi
  cd "$LZ4_DIR" || exit 1
  git checkout v1.9.4 && emmake make -j"$build_jobs" && touch .build-complete || exit 1
  cd "$ROOT_DIR" || exit 1
fi

SODIUM_DIR="$EMSCRIPTEN_3PP_DIR/libsodium"
if [ ! -f "$SODIUM_DIR/.build-complete" ]; then
  if [ ! -d "$SODIUM_DIR/.git" ]; then
    git clone https://github.com/jedisct1/libsodium "$SODIUM_DIR" || exit 1
  fi
  cd "$SODIUM_DIR" || exit 1
  git checkout 1.0.18-RELEASE && emconfigure ./configure --disable-ssp || exit 1
  emmake make -j"$build_jobs" && touch .build-complete || exit 1
  cd "$ROOT_DIR" || exit 1
fi

wasm_launcher_args=()
if [ "$with_ccache" = true ]; then
  export CCACHE_DIR="$cache_root/emscripten"
  export EM_COMPILER_WRAPPER=ccache
  # Emscripten wraps its underlying Clang. Keep CMake from also wrapping emcc.
  wasm_launcher_args=(-DCMAKE_C_COMPILER_LAUNCHER= -DCMAKE_CXX_COMPILER_LAUNCHER=)
fi

emcmake cmake -S "$ROOT_DIR" -B "$WASM_BUILD_DIR" -G 'Unix Makefiles' \
"${wasm_launcher_args[@]}" \
-DUSE_EMSCRIPTEN=ON -DCMAKE_BUILD_TYPE=Release -DCMAKE_VERBOSE_MAKEFILE:BOOL=ON \
-DTONLIB_ENABLE_JNI=OFF -DTON_HOST_BUILD_DIR="$HOST_BUILD_DIR" \
-DZLIB_FOUND=1 \
-DZLIB_LIBRARIES="$ZLIB_DIR/libz.a" \
-DZLIB_INCLUDE_DIR="$ZLIB_DIR" \
-DLZ4_FOUND=1 \
-DLZ4_LIBRARIES="$LZ4_DIR/lib/liblz4.a" \
-DLZ4_INCLUDE_DIRS="$LZ4_DIR/lib" \
-DOPENSSL_FOUND=1 \
-DOPENSSL_INCLUDE_DIR="$OPENSSL_DIR/include" \
-DOPENSSL_CRYPTO_LIBRARY="$OPENSSL_DIR/libcrypto.a" \
-DCMAKE_CXX_FLAGS="-sUSE_ZLIB=1" \
-DSODIUM_FOUND=1 \
-DSODIUM_INCLUDE_DIR="$SODIUM_DIR/src/libsodium/include" \
-DSODIUM_USE_STATIC_LIBS=1 \
-DSODIUM_LIBRARY_RELEASE="$SODIUM_DIR/src/libsodium/.libs/libsodium.a"

test $? -eq 0 || { echo "Can't configure TON with emmake "; exit 1; }
cp -R crypto/smartcont crypto/fift/lib "$WASM_BUILD_DIR/crypto" || exit 1

emmake make -C "$WASM_BUILD_DIR" -j"$build_jobs" funcfiftlib func fift tlbc emulator-emscripten

test $? -eq 0 || { echo "Can't compile TON with emmake "; exit 1; }

if [ "$with_artifacts" = true ]; then
  echo "Creating artifacts..."
  rm -rf artifacts
  mkdir artifacts
  cp "$WASM_BUILD_DIR"/crypto/{fift,func,tlbc}* "$WASM_BUILD_DIR"/emulator/emulator-emscripten* artifacts || exit 1
  cp -R crypto/smartcont artifacts
  cp -R crypto/fift/lib artifacts
fi
