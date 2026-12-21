#!/usr/bin/env bash
# Build target-architecture-only static SSH dependencies; invoked during image build.
set -euo pipefail

target="${1:?windows, android or android-arm32}"
: "${OPENSSL_VERSION:?}"
: "${LIBSSH2_VERSION:?}"
jobs="${DEPENDENCY_JOBS:-4}"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
cd "$work"
git clone --depth 1 --branch "openssl-$OPENSSL_VERSION" https://github.com/openssl/openssl.git openssl
git clone --depth 1 --branch "libssh2-$LIBSSH2_VERSION" https://github.com/libssh2/libssh2.git libssh2

case "$target" in
  windows)
    prefix=/usr/x86_64-w64-mingw32
    openssl_target=mingw64
    openssl_args=(--cross-compile-prefix=x86_64-w64-mingw32-)
    cmake_args=(
      -DCMAKE_SYSTEM_NAME=Windows
      -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
      -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres
      "-DCMAKE_FIND_ROOT_PATH=$prefix"
      -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER
      -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY
      -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY
      -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY
    )
    ;;
  android|android-arm32)
    if [ "$target" = android-arm32 ]; then
      prefix=/opt/dvl-sftp-android-arm32
      openssl_target=android-arm
      android_abi=armeabi-v7a
    else
      prefix=/opt/dvl-sftp-android
      openssl_target=android-arm64
      android_abi=arm64-v8a
    fi
    openssl_args=(-D__ANDROID_API__=21 -fPIC)
    export PATH="$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH"
    cmake_args=(
      "-DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake"
      "-DANDROID_ABI=$android_abi"
      -DANDROID_PLATFORM=android-21
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
      "-DCMAKE_FIND_ROOT_PATH=$prefix"
    )
    ;;
  *)
    echo "Unknown target: $target" >&2
    exit 2
    ;;
esac
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig"
(
  cd openssl
  ./Configure "$openssl_target" no-shared no-tests --prefix="$prefix" --libdir=lib "${openssl_args[@]}"
  make -j "$jobs"
  make install_sw
)
cmake -S libssh2 -B libssh2-build -G Ninja \
  "${cmake_args[@]}" \
  -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$prefix" \
  -DCMAKE_INSTALL_LIBDIR=lib -DCRYPTO_BACKEND=OpenSSL \
  "-DOPENSSL_ROOT_DIR=$prefix" -DOPENSSL_USE_STATIC_LIBS=TRUE \
  -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON \
  -DBUILD_EXAMPLES=OFF -DBUILD_TESTING=OFF -DENABLE_ZLIB_COMPRESSION=OFF
cmake --build libssh2-build --parallel "$jobs"
cmake --install libssh2-build
# Keep third-party notices alongside the eventual distributable artifacts.
mkdir -p "$prefix/share/dvl-sftp-licenses"
cp openssl/LICENSE.txt "$prefix/share/dvl-sftp-licenses/OpenSSL-LICENSE.txt"
cp libssh2/COPYING "$prefix/share/dvl-sftp-licenses/libssh2-LICENSE.txt"
