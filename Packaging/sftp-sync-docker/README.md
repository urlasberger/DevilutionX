# Container-based SFTP development builds

These Compose services are intended for local development of the optional
SFTP feature on Docker Desktop (Linux containers, amd64) or Docker Engine.
No Windows compiler, Android SDK, SSH server, or extra application needs to be
installed on the host. They reuse the existing Linux, MinGW and Android build
configuration where possible.

## Run the development tasks in sequence

Once the Docker images have been set up as described below, run from Git Bash:

```bash
bash Packaging/sftp-sync-docker/build-all.sh
```

The script runs `linux-test` (the full game and SFTP test suite), `windows-x64`, `android-arm64`, and `android-arm32` in that
order, stopping if any step fails and reusing the existing Docker build caches.
`BUILD_JOBS` and other Compose environment variables still work as before.
For the first Android image build, the SDK license opt-in described below is
still required. The script does not automatically accept licenses or rebuild
the Docker images.
Each step additionally writes `build-sftp-docker/<service>-host.log`, including
errors from Compose or image builds before the container runner starts. To
run all targets the first time, after accepting the Android SDK terms, use
`ACCEPT_ANDROID_SDK_LICENSES=yes bash Packaging/sftp-sync-docker/build-all.sh`.

## Before opening a pull request

Run the final checks in Git Bash, after staging any newly added source files:

```bash
bash Packaging/sftp-sync-docker/pr-check.sh --builds
```

This rebuilds the Linux image, compares the changed C/C++ files against the
upstream merge base with clang-format 18, validates the translations, and runs
the entire Linux CTest suite with SFTP enabled and disabled. It then builds the
Windows x64 and both Android APKs using the existing images and `build-all.sh`.
Omit `--builds` to run only the formatting, translation and full Linux tests.
The script stops on the first failure. The default upstream base is the local
`origin/master` merge base; override it for a different PR base using the
`DVL_PR_BASE` container environment variable.

Formatting checks use a temporary Git repository inside the container. They
never format the actual host checkout directly. If a patch is generated, inspect
and apply it from Git Bash, then repeat the command:

```bash
git apply --stat build-sftp-docker/clang-format.patch
git apply --check build-sftp-docker/clang-format.patch
git apply build-sftp-docker/clang-format.patch
```

Only apply a nonempty patch after reviewing it. The additional
`linux-nosync` mode uses a separate CMake cache in the existing Linux volume
and does not start the test SFTP server. Both full test reports are retained.
No script commits, pushes or opens a pull request.

## Start here (Linux and real SFTP tests)

Run from the root of your local DevilutionX checkout, using Git Bash:

```bash
docker compose -f Packaging/sftp-sync-docker/compose.yml config

docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm --build linux-quick
```

The first run downloads the Ubuntu image, installs dependencies and fetches the
project's CMake dependencies. Subsequent runs reuse the image and a named volume
containing the build cache. The build jobs default to four. For example, on a
machine with ample RAM:

```bash
BUILD_JOBS=8 docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm linux-quick
```

If Ninja or the compiler is killed by the OOM killer, try `BUILD_JOBS=2` or
increase Docker Desktop's memory allowance.

`linux-quick` builds and runs both new SFTP test executables. In the container,
an isolated OpenSSH server starts on loopback with a freshly generated SSH
host key, password, client key and empty test directory. Both the simulated tests and real
SFTP integration test run automatically. No credentials or real saves are
required. The server has no published ports and disappears with the container.

After the quick tests pass, build the full Linux game and run all project tests:

```bash
docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm linux-test
```

This also downloads the same public demo MPQ fixture used by upstream Linux CI.
The tests do not require your commercial Diablo or Hellfire MPQs.

## Windows x64 cross-build

```bash
docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm --build windows-x64
```

The image uses Ubuntu 24.04's POSIX-threaded MinGW-w64 and the repository's
`Packaging/windows/mingw-prep.sh` (SDL2/libsodium). It builds libssh2 and OpenSSL
for Windows and links them statically. CPack creates the portable ZIP with the
game executable, assets, runtime DLLs and SSH dependency license notices. Discord
and screen reader integrations are disabled for this development build.
The runner examines the PE header and DLL imports; it does not execute the
Windows game. Extract the resulting ZIP into an empty test directory, separate
from your normal installation, and use only disposable test saves. From the
extracted directory containing `devilutionx.exe`, place your game data MPQ
there and explicitly isolate the config and save paths (Git Bash):

```bash
mkdir -p test-saves test-config
./devilutionx.exe --data-dir . --save-dir ./test-saves --config-dir ./test-config
```

Use a dedicated empty remote SFTP test directory, not the production one.

## Android ARM64 (including compatible Android TV devices)

The first Android image build is considerably larger than the other images.
It installs JDK 17, Android SDK 35, build tools 35.0.0, NDK
29.0.14206865 and CMake 3.31.0, matching the Gradle project. The Android SDK
licenses require an explicit opt-in. Read the
[Android SDK terms](https://developer.android.com/studio/terms) before running:

```bash
ACCEPT_ANDROID_SDK_LICENSES=yes docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm --build android-arm64
```

PowerShell equivalent:

```powershell
$env:ACCEPT_ANDROID_SDK_LICENSES = 'yes'
docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm --build android-arm64
```

The resulting debug APK is built with the existing `SFTP_SYNC` Gradle property.
libssh2 and OpenSSL are compiled statically for arm64-v8a (minimum API 21).
The runner checks the APK signature, package name and native ABI before
exporting it. The Android debug key lives in the persistent Android cache
volume; repeated builds with that volume should use the same signature.

The APK uses application ID `org.diasurgical.devilutionx.dev`, **not** the
regular release application ID. Install it alongside the official version on
a test device, not over it. If an existing .dev app uses a different signing
key, Android refuses the update. Do not uninstall it without independently
checking and backing up its data. A 64-bit ARM Android TV can use the same APK
if its OS supports the arm64-v8a ABI; a 32-bit-only OS cannot.

## Android ARM32 (including 32-bit Android TV)

For TVs supporting only `armeabi-v7a` (including Philips 2021/22 Android 11
models with a 32-bit OS), build the separate 32-bit APK. It uses the same
game/application ID and UI, different native binaries, and the same debug
signing key from the existing Android cache volume. The first build requires
the Android SDK license opt-in:

```bash
ACCEPT_ANDROID_SDK_LICENSES=yes docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm --build android-arm32
```

Subsequent builds can omit `--build` and the opt-in:

```bash
docker compose -f Packaging/sftp-sync-docker/compose.yml run --rm android-arm32
```

The runner verifies that the APK includes only `armeabi-v7a` native libraries.
The two Android services share the debug signing key and Gradle dependency
cache, but have separate native staging directories and source/build outputs.
Do not run them concurrently. Do not uninstall a previous app to resolve a
signature mismatch without independently backing up its data.

Do not point the debug build at your production SFTP account or existing
save directory until the development feature has been validated.

## Output

All commands write their outputs to the Git-ignored host directory
`build-sftp-docker/`:

| Service | Expected output |
| --- | --- |
| linux-quick | `linux-quick.log`, `linux-quick-unit.xml`, `linux-quick-sftp.xml` |
| linux-test | `linux-test.log`, `linux-junit.xml` |
| linux-nosync | `linux-nosync.log`, `linux-nosync-junit.xml` |
| linux-format | `linux-format.log`, `clang-format.patch` (empty if no changes needed) |
| windows-x64 | `windows-x64.log`, `devilutionx-sftp-windows-x64.zip` |
| android-arm64 | `android-arm64.log`, `devilutionx-sftp-android-arm64-debug.apk` |
| android-arm32 | `android-arm32.log`, `devilutionx-sftp-android-arm32-debug.apk` |

A container exits nonzero if a build or a test fails. The log of the most recent
run is overwritten. XML and package files only exist after their respective
steps complete; older outputs may remain after a failing run. Check the log
and command exit status, not just the presence of a ZIP or APK.

If an image fails to build before starting the runner, the output directory
may not have the service log yet. To capture the image build output separately
(use the desired service name):

```bash
mkdir -p build-sftp-docker
set -o pipefail
docker compose --progress plain -f Packaging/sftp-sync-docker/compose.yml build linux-quick 2>&1 | tee build-sftp-docker/linux-image.log
```

## Source isolation and caches

- The checkout is mounted read-only. The runner snapshots the checked-out
  commit with `git archive`, applies tracked staged and unstaged changes, and
  copies that snapshot into an internal Docker volume. It never copies
  arbitrary untracked files. Use `git add <new-file>` for any new source files
  that must be compiled; no commit is needed. The image build context is
  restricted by the Dockerfile-specific ignore file.
- A separate named volume is used for each platform's CMake/Gradle state. The
  Linux services share their cache, as do the Android services, so do not run
  services sharing a cache concurrently.
- Only `build-sftp-docker/` is writable on the host. Neither the host's user
  profile nor save directories outside the checkout are mounted.
- Internet access is needed for pulling images, package installations and
  CMake/Gradle dependencies on first use. OpenSSH used by the tests is local to
  the test container. The dependency versions for Windows/Android are
  explicit Git release tags (overridable via `OPENSSL_VERSION` and
  `LIBSSH2_VERSION`); image packages and upstream downloads do not constitute
  a fully hash-pinned reproducible build.
- The containers are intended to be run individually with `run --rm`.
  Do not invoke `up` for all services at once.

Inspect the named volumes with `docker volume ls`. To stop and remove any
remaining Compose containers/networks, use:

```bash
docker compose -f Packaging/sftp-sync-docker/compose.yml down
```

Do not add `-v` unless you deliberately want to discard all cached builds,
Gradle dependencies and the Android debug signing key. That can prevent an
update installation of APKs previously signed by this volume. No production
credentials are stored by these containers.

## Verification status

See [Validation in the feature documentation](../../docs/sftp-sync.md#validation)
for the tested versions, results and remaining checks. The final PR-check
script also tests the feature-disabled configuration and generates a formatting
patch for review when needed. Build artifacts, logs, test reports, debug
signing keys and credentials are not committed.
