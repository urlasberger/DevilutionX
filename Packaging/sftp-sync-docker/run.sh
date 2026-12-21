#!/usr/bin/env bash
set -euo pipefail

mode="${1:?linux-quick, linux-test, linux-nosync, linux-format, windows-x64, android-arm64 or android-arm32}"
case "$mode" in
  linux-quick|linux-test|linux-nosync|linux-format|windows-x64|android-arm64|android-arm32) ;;
  *) echo "Unknown mode: $mode" >&2; exit 2 ;;
esac
mkdir -p /out /build
# Keep the console and a persistent log; propagate failures from the runner
# and tee, and wait until the entire log is written before the container exits.
if [ "${DVL_BUILD_LOGGING:-}" != yes ]; then
  DVL_BUILD_LOGGING=yes bash "$0" "$@" 2>&1 | tee "/out/$mode.log"
  exit
fi

jobs="${BUILD_JOBS:-4}"
if ! [[ "$jobs" =~ ^[1-9][0-9]*$ ]]; then
  echo "BUILD_JOBS must be a positive integer" >&2
  exit 2
fi
git_checkout() {
  GIT_OPTIONAL_LOCKS=0 git -c safe.directory=/checkout -c core.fsmonitor=false -C /checkout "$@"
}
snapshot="$(mktemp -d)"
trap 'rm -rf -- "$snapshot"' EXIT
source_dir=/build/source
# Keep Gradle outputs and native caches for the two ABIs separate while
# sharing the Android debug key and downloaded Gradle dependencies.
if [ "$mode" = android-arm32 ]; then
  source_dir=/build/source-arm32
fi
mkdir -p "$snapshot/source" "$source_dir"
commit="$(git_checkout rev-parse --short HEAD)"
echo "Source: $(git_checkout rev-parse HEAD)"
git_checkout archive HEAD | tar -xf - -C "$snapshot/source"
# Include staged and unstaged tracked changes, but never arbitrary untracked
# files (which may include real saves or credentials). Stage new source files
# with git add before building; a commit is not needed.
git_checkout diff --binary HEAD -- > "$snapshot/changes.patch"
if [ -s "$snapshot/changes.patch" ]; then
  echo "Including tracked working-tree changes"
  git -C "$snapshot/source" apply --binary --whitespace=nowarn "$snapshot/changes.patch"
  commit="$commit-dirty"
fi

if [ "$mode" = linux-format ]; then
  # Match upstream's clang-format-18 and translation checks. The host
  # checkout stays read-only; export a patch for review if formatting differs.
  base="${DVL_PR_BASE:-$(git_checkout merge-base HEAD origin/master)}"
  : > /out/clang-format.patch
  git_checkout -c core.whitespace=cr-at-eol diff --check "$base"
  cd "$snapshot/source"
  python3 tools/validate_translations.py
  files=()
  git_checkout diff --name-only --diff-filter=ACMRT -z "$base" -- Source test > "$snapshot/format-files"
  while IFS= read -r -d '' path; do
    case "$path" in
      *.c|*.cpp|*.cc|*.cxx|*.h|*.hpp|*.hh|*.hxx) files+=("$path") ;;
    esac
  done < "$snapshot/format-files"
  if [ "${#files[@]}" -gt 0 ]; then
    git init -q
    git add -- "${files[@]}"
    clang-format-18 -i -- "${files[@]}"
    git -c core.whitespace=cr-at-eol diff --binary -- "${files[@]}" > /out/clang-format.patch
  fi
  if [ -s /out/clang-format.patch ]; then
    echo 'Formatting changes needed. Review build-sftp-docker/clang-format.patch, apply it, then rerun.' >&2
    exit 1
  fi
  echo 'Formatting and translation checks passed.'
  exit 0
fi

# Preserve timestamps of unchanged files for incremental builds, and remove
# old source files when the checked-out revision changes.
rsync -rl --checksum --delete \
  --exclude=/android-project/.gradle/ --exclude=/android-project/app/build/ \
  --exclude=/android-project/build/ \
  "$snapshot/source/" "$source_dir/"
cd "$source_dir"
export CMAKE_BUILD_PARALLEL_LEVEL="$jobs"

setup_local_sftp() {
  # Only an isolated, disposable local server inside this container.
  local server
  server="$(mktemp -d /tmp/dvl-sftp.XXXXXXXX)"
  chmod 755 "$server"
  mkdir -p /run/sshd
  ssh-keygen -q -t ed25519 -N '' -f "$server/host_key"
  useradd -m -s /bin/bash dvl-test
  export DVL_SFTP_TEST_PASSWORD
  DVL_SFTP_TEST_PASSWORD="$(openssl rand -hex 24)"
  printf '%s:%s\n' dvl-test "$DVL_SFTP_TEST_PASSWORD" | chpasswd
  # Exercise the optional SSH private-key authentication path as well.
  export DVL_SFTP_TEST_PRIVATE_KEY="$server/client_key"
  ssh-keygen -q -t ed25519 -N '' -f "$DVL_SFTP_TEST_PRIVATE_KEY"
  install -d -o dvl-test -g dvl-test -m 700 /home/dvl-test/.ssh
  install -o dvl-test -g dvl-test -m 600 "$DVL_SFTP_TEST_PRIVATE_KEY.pub" /home/dvl-test/.ssh/authorized_keys
  export DVL_SFTP_TEST_DIRECTORY="$server/devilutionx-sftp-test-$(openssl rand -hex 8)"
  install -d -o dvl-test -g dvl-test -m 700 "$DVL_SFTP_TEST_DIRECTORY"
  cat > "$server/sshd_config" <<EOF
Port 2222
ListenAddress 127.0.0.1
HostKey $server/host_key
PidFile $server/sshd.pid
PasswordAuthentication yes
PubkeyAuthentication yes
KbdInteractiveAuthentication no
PermitRootLogin no
UsePAM no
AllowUsers dvl-test
DisableForwarding yes
PermitTTY no
Subsystem sftp internal-sftp
ForceCommand internal-sftp
LogLevel ERROR
EOF
  /usr/sbin/sshd -t -f "$server/sshd_config"
  /usr/sbin/sshd -f "$server/sshd_config"
  export DVL_SFTP_TEST_HOST=127.0.0.1 DVL_SFTP_TEST_PORT=2222
  export DVL_SFTP_TEST_USER=dvl-test DVL_SFTP_TEST_ALLOW_WRITE=yes DVL_SFTP_TEST_LOCAL_DIRECTORY=yes
  export DVL_SFTP_TEST_HOST_KEY
  DVL_SFTP_TEST_HOST_KEY="$(awk '{print $2}' "$server/host_key.pub" | base64 -d | sha256sum | cut -d ' ' -f1)"
  echo "Disposable OpenSSH server ready on container loopback"
}

case "$mode" in
  linux-quick|linux-test|linux-nosync)
    export HOME=/tmp/dvl-test-home
    mkdir -p "$HOME"
    export XDG_DATA_HOME="$HOME/data" XDG_CONFIG_HOME="$HOME/config"
    export SDL_AUDIODRIVER=dummy SDL_VIDEODRIVER=dummy
    sftp=ON
    cmake_dir=/build/cmake
    junit=/out/linux-junit.xml
    if [ "$mode" = linux-nosync ]; then
      sftp=OFF
      cmake_dir=/build/cmake-nosync
      junit=/out/linux-nosync-junit.xml
    fi
    cmake -S . -B "$cmake_dir" -G Ninja \
      -DCMAKE_C_COMPILER=gcc-14 -DCMAKE_CXX_COMPILER=g++-14 \
      -DCMAKE_BUILD_TYPE=Debug -DGIT_COMMIT_HASH="$commit" \
      -DDEVILUTIONX_SFTP_SYNC="$sftp" -DBUILD_TESTING=ON \
      -DDEVILUTIONX_SYSTEM_BENCHMARK=OFF -DDISABLE_LTO=ON
    cd "$cmake_dir"
    if [ "$mode" = linux-quick ]; then
      cmake --build . --parallel "$jobs" --target save_sync_test save_sync_sftp_test
      setup_local_sftp
      ./save_sync_test --gtest_output=xml:/out/linux-quick-unit.xml
      ./save_sync_sftp_test --gtest_output=xml:/out/linux-quick-sftp.xml
    else
      if [ ! -s spawn.mpq ]; then
        curl -fL --retry 3 https://github.com/diasurgical/devilutionx-assets/releases/download/v2/spawn.mpq -o spawn.mpq.part
        mv spawn.mpq.part spawn.mpq
      fi
      cmake --build . --parallel "$jobs"
      if [ "$sftp" = ON ]; then
        setup_local_sftp
      fi
      ctest --output-on-failure --output-junit "$junit"
    fi
    ;;
  windows-x64)
    prefix=/usr/x86_64-w64-mingw32
    cmake -S . -B /build/cmake -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE=/build/source/CMake/platforms/mingwcc64.toolchain.cmake \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo -DGIT_COMMIT_HASH="$commit" \
      -DDEVILUTIONX_SFTP_SYNC=ON -DBUILD_TESTING=OFF -DCPACK=ON \
      -DDEVILUTIONX_SYSTEM_BZIP2=OFF -DDEVILUTIONX_STATIC_LIBSODIUM=ON \
      -DOPENSSL_ROOT_DIR="$prefix" -DOPENSSL_USE_STATIC_LIBS=TRUE \
      -DDISCORD_INTEGRATION=OFF -DSCREEN_READER_INTEGRATION=OFF -DDISABLE_LTO=ON
    cmake --build /build/cmake --parallel "$jobs" --target package
    test -s /build/cmake/devilutionx.zip
    # Reuse the upstream CPack layout, add the MinGW runtime (when present)
    # and SSH dependency notices, and verify that the result has an x64 EXE.
    package="$snapshot/windows-package"
    mkdir -p "$package"
    unzip -q /build/cmake/devilutionx.zip -d "$package"
    exe="$(find "$package" -type f -iname devilutionx.exe -print -quit)"
    test -n "$exe"
    file "$exe" | grep 'PE32+.*x86-64'
    exe_dir="$(dirname "$exe")"
    # The POSIX-threaded MinGW compiler may link winpthread dynamically.
    for dll in libwinpthread-1.dll libgcc_s_seh-1.dll libstdc++-6.dll; do
      runtime="$(x86_64-w64-mingw32-g++ -print-file-name="$dll")"
      if [ -f "$runtime" ]; then
        cp "$runtime" "$exe_dir/"
      fi
    done
    # CPack normally installs SDL2.dll. Fall back to the upstream MinGW
    # prefix's bin directory if its exported SDL2_EXEC_PREFIX did not match.
    if [ ! -f "$exe_dir/SDL2.dll" ]; then
      cp "$prefix/bin/SDL2.dll" "$exe_dir/"
    fi
    cp -r "$prefix/share/dvl-sftp-licenses" "$exe_dir/"
    x86_64-w64-mingw32-objdump -p "$exe" | grep 'DLL Name:'
    (cd "$package" && zip -qr "$snapshot/devilutionx-sftp-windows-x64.zip" .)
    cp "$snapshot/devilutionx-sftp-windows-x64.zip" /out/devilutionx-sftp-windows-x64.zip
    unzip -l /out/devilutionx-sftp-windows-x64.zip
    ;;
  android-arm64|android-arm32)
    if [ "$mode" = android-arm32 ]; then
      prefix=/opt/dvl-sftp-android-arm32
      abi=armeabi-v7a
      export DevilutionX_Android_StagingDirectory=/build/android-native-arm32
    else
      prefix=/opt/dvl-sftp-android
      abi=arm64-v8a
      export DevilutionX_Android_StagingDirectory=/build/android-native
    fi
    export GRADLE_USER_HOME=/build/gradle
    export HOME=/build/android-home
    export ANDROID_USER_HOME="$HOME/.android"
    export JAVA_TOOL_OPTIONS="-Duser.home=$HOME"
    mkdir -p "$ANDROID_USER_HOME"
    cd android-project
    mkdir -p app/src/main/assets/sftp-licenses
    cp "$prefix/share/dvl-sftp-licenses/"*.txt app/src/main/assets/sftp-licenses/
    bash gradlew --no-daemon --max-workers="$jobs" --console=plain \
      -PSFTP_SYNC "-PSFTP_ANDROID_ABI=$abi" "-PSFTP_CMAKE_PREFIX_PATH=$prefix" assembleDebug
    apk=app/build/outputs/apk/debug/app-debug.apk
    test -s "$apk"
    tools="$ANDROID_HOME/build-tools/35.0.0"
    "$tools/apksigner" verify --verbose "$apk"
    "$tools/aapt" dump badging "$apk" > "$snapshot/apk-badging.txt"
    grep "^package: name='org.diasurgical.devilutionx.dev'" "$snapshot/apk-badging.txt"
    grep "^native-code: '$abi'[[:space:]]*$" "$snapshot/apk-badging.txt"
    cp "$apk" "/out/devilutionx-sftp-$mode-debug.apk"
    unzip -l "$apk" | grep -E 'lib/|AndroidManifest.xml'
    ;;
esac
echo "Completed $mode successfully."
