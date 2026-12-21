# Native SFTP save synchronization (experimental)

## Status and scope

This feature is optional at build time (`DEVILUTIONX_SFTP_SYNC=OFF` by default)
and disabled by default in the game. It uses SSH/SFTP directly from C++, without
a separate synchronization service, external client or changes to the game save
format. **Do not enable it for irreplaceable saves until the platform builds,
automated tests and a two-device test with disposable saves have passed.**

The implementation was prepared against DevilutionX `1.6.0-dev`, Git revision
`9c2c93887` (`1.5.1-1567-g9c2c93887`). The branch and commits could not be
created in the editing environment because the Git metadata was read-only.
The code was not compiled or run there; see [Validation](#validation).

### Architecture and integration plan

| Area | Existing implementation | Integration |
| --- | --- | --- |
| Save paths | `Source/utils/paths.cpp`: SDL preference directory, portable mode with local `diablo.ini`, explicit path overrides | Read the resolved `paths::PrefPath()`, not a guessed OS-specific directory. |
| Characters and stash | `Source/pfile.cpp`, `Source/loadsave.cpp`, MPQ reader/writer. The official Hellfire mod specifies `saveExtension=hsv`. | Capture complete, closed archives; validate expected hero or stash entries before upload and installation. |
| Startup | `Source/menu.cpp`, `mainmenu_select_hero_dialog` | Cancellable synchronization before character enumeration. |
| Settings | `Source/DiabloUI/settingsmenu.cpp` and the existing list, edit and progress dialogs | New Save synchronization category with localized UI strings. |
| Gameplay / exit | `SaveGame`, `pfile_update`, character creation, multiplayer game-loop exit, regular main-menu exit | Capture only after complete character/stash save boundaries. Background transfer, latest pending capture replaces older pending captures. |
| Android | Existing SDL Activity, Gradle and TV launcher; manifest already permits INTERNET | Shared C++ core; Android Keystore credential storage and password-class IME. |
| Networking | Asio for multiplayer TCP, ZeroTier for an alternate provider, libsodium for packet encryption; none is an SFTP implementation | Existing Asio for socket setup; libssh2 for SSH and SFTP; bundled PicoSHA2 for SHA-256. |
| Tests | CMake/CTest and GoogleTest | Backend-independent snapshot tests; optional real SFTP test. |

The save directory is selected by the same code as the game. Normally on Windows
it is the SDL preference path under the user's data directory, on Linux under
the user's XDG data directory, on macOS under Application Support, and on Android
the application's SDL-managed data directory. Portable installations and custom
save paths can differ. The app ID and platform storage permissions also affect
Android save access. Do not copy data based only on these example locations.

## Server requirements

Use an up-to-date SSH server with SFTP (e.g. OpenSSH), sufficient disk space for
multiple complete save generations, and a dedicated directory accessible only
to the synchronization user. It must support creating/removing directories,
reading/writing files, listing directory entries, and renaming a new file within
one filesystem. SFTP calls must not silently overwrite an existing destination
when an ordinary no-overwrite rename is requested. Do not share the directory
with a different synchronization tool or manually upload raw saves there.

### Example: restricted OpenSSH user on Linux

This example requires server administrator access. Adapt names and paths to your
distribution and hosting policy; a managed web host may already offer jailed
SFTP users. Keep an existing administrator session open while testing any SSH
configuration change.

1. Create a dedicated account (for example `dvl-sync`) with no interactive
   shell and a separate chroot. Set a strong unique password using the OS
   account management tool, or install an authorized SSH public key.
2. Keep the chroot and its parent directories owned by root and not writable by
   other users. Create a writable child directory, for example:

   ```sh
   sudo install -d -o root -g root -m 0755 /srv/dvl-sftp
   sudo install -d -o dvl-sync -g dvl-sync -m 0700 /srv/dvl-sftp/sync
   ```

3. In an appropriate OpenSSH server configuration file, append a user-specific
   restriction (do not duplicate the global SFTP subsystem declaration):

   ```text
   Match User dvl-sync
       ChrootDirectory /srv/dvl-sftp
       ForceCommand internal-sftp
       DisableForwarding yes
       PermitTTY no
       X11Forwarding no
   ```

   Use the server's authentication policy for passwords or public keys. If
   specifying an external `AuthorizedKeysFile`, make it readable by sshd and
   restrict write access to the administrator. The chroot must be separate from
   the public web root. See the [OpenSSH sshd_config manual](https://man.openbsd.org/sshd_config)
   for exact server configuration semantics.

4. Validate the server configuration with `sudo sshd -t`, then reload the SSH
   service using your distribution's documented procedure. Verify that the
   account can use SFTP only and sees `/sync` as a writable directory. Do not
   enable interactive shell access or forwarding simply to make synchronization
   work.

### Host key

The game requires a SHA-256 fingerprint of the **server host public key** (not
your user's SSH login key), expressed as 64 lowercase hexadecimal characters.
Obtain it via an already trusted administrative channel. For example, on the
server, if the negotiated host key is Ed25519:

```sh
awk '{print $2}' /etc/ssh/ssh_host_ed25519_key.pub | base64 -d | sha256sum
```

Use the hexadecimal digest, excluding whitespace and the final filename marker.
If the server negotiates a different host key algorithm, calculate the digest
for that actual public key. SSH negotiation may select an alternate host key
depending on libssh2's crypto backend. Never accept a newly presented key just
because the connection asks for one. The configured fingerprint must match
before any username/password or key-authentication request can be sent. A
changed key fails closed. Verify a legitimate server key rotation independently
before updating the field; the new pin also creates a new local baseline
namespace. See [libssh2's host-key API](https://libssh2.org/libssh2_session_hostkey.html).

## Configure in the game

Use **Settings → Save synchronization** in a build compiled with the feature.

1. Enter the SFTP server hostname, port (usually 22), username, server directory
   (e.g. `/sync`) and verified trusted host key.
2. Enter the password after the endpoint fields. For key authentication, enter
   the path to the device-local private key file and its passphrase (if any).
   Keep the private key in protected OS storage. Path and key format support
   depend on libssh2 and its crypto backend; do not copy private keys into the
   server sync directory. Key-file selection is a text field, not a file picker.
3. Choose Test connection. This checks SSH, the pin, authentication and directory
   listing without touching any game save or creating a server generation. A
   successful test does not prove write permissions.
4. Enable synchronization and select automatic download/upload. Synchronize now
   explicitly performs a full comparison even if automatic synchronization is
   disabled. The status and last-success entries display their details when
   selected.
5. On the first device with the authoritative saves, start with an **empty
   dedicated server directory** and use Synchronize now. With it finished,
   connect a second device using the same server directory, pin and user. If it
   has existing different saves, sync stops instead of overwriting them.

The menu uses the normal list navigation, SDL text input and cancelable progress
dialog. Mouse, keyboard and mapped controller navigation are supported by the
existing UI framework; Android uses its software keyboard including on TV if
the device provides one. A physical keyboard can make long fingerprints and
paths easier to enter. Controller and touch behaviour must still be validated on
actual devices. Password text is masked in-game, clipboard copy/cut is suppressed
in that field, and the Android IME is requested to use password input without
suggestions. As with other apps, the OS/input method is part of the trust boundary.

### Credentials and configuration

- Windows: Windows Credential Manager, machine-local generic credential for the
  logged-in user, keyed by the endpoint fingerprint.
- Android API 23+: AES-GCM encrypted values in private app preferences; the AES
  key is held in Android Keystore. If the Keystore is unavailable or the
  encryption fails, the password is session-only. Android 21–22, Linux and macOS
  currently also use session-only passwords/passphrases, with no plaintext disk
  fallback. An unencrypted private key remains a sensitive file under the user's
  control, not a credential stored by this feature.
- The nonsecret connection settings are stored in `.sftp-sync/settings` in the
  resolved local save directory. The credential value is not in this file, in
  `diablo.ini` or in synchronization snapshots. Endpoint changes load a
  credential only for the new endpoint. To clear a stored credential for an
  endpoint, enter an empty password/passphrase while that endpoint is selected.
- The server directory and username are settings, not secrets, but can reveal
  personal information. Do not publish your configuration or state directory.

## Save files and synchronization

The exact allowlist for packed saves is:

| Type | Filename(s), slot 0–98 |
| --- | --- |
| Diablo full | `single_<n>.sv`, `multi_<n>.sv` |
| Hellfire full | `single_<n>.hsv`, `multi_<n>.hsv` |
| Shareware | `spawn_<n>.sv`, `share_<n>.sv` (and corresponding official Hellfire namespace if present) |
| Shared stash | `stash.sv`, `stash.hsv`, `stash_spawn.sv`, `stash_spawn.hsv` |

The packed archive contains its own hero, game/level data, hotkeys and extended
item data as applicable. Stash archives can contain both singleplayer and
multiplayer stash entries. Files are transferred verbatim. MPQ game assets,
`diablo.ini`, arbitrary mod namespaces, demo reference files, temporary files,
logs and credentials are excluded. Unpacked save builds are not supported.

Before character selection, the enabled directions are evaluated in a background
worker. You can cancel or proceed locally after a network failure. During
gameplay the worker only uploads an immutable capture taken on the main thread
after the save writers close; downloads are never applied in an active game.
Completed character creation and the existing complete hero/stash save boundaries
schedule captures. Standalone level-transition/hero-only writes are included
at a later complete save boundary or next menu synchronization. The newest
waiting capture replaces older waiting captures. Regular game/menu exit waits
for outstanding work using a cancelable progress dialog.

If offline or the app is killed, game saves still use the normal local format.
The common baseline (not a timestamp) makes unsynchronized changes detectable
on the next synchronization. A killed app cannot guarantee a final upload;
Android power/lifecycle events can interrupt a transfer. Do not switch to a
second device until the first has completed synchronization if possible.

### Data safety / wire format

The local SHA-256 baseline is stored per server, port, user, directory and pinned
host key in `.sftp-sync/<endpoint-hash>.baseline`. A separate last-success
timestamp is display-only. Without a trusted baseline two different nonempty
collections conflict.

A complete server snapshot is an immutable file named
`snapshot-<16-digit-generation>-<64-hex-SHA256>`. It contains a fixed version
header and, for each allowlisted name, a size, per-file SHA-256 and exact bytes.
It is not a new game-save format; it is only the transport envelope. The whole
collection is treated as one unit because a character and stash may be related.
Temporary files are in `sync-lock/upload`. Sync first obtains an exclusive
directory lock (`sync-lock`), verifies the latest committed generation, writes
temporarily and reads back the uploaded bytes, and then renames to a new
generation without replacing old generations. A transfer interruption cannot
publish incomplete bytes; previous generations remain untouched.

For downloads, all bytes are bounded and checked before installing. Every
original is backed up as a separate file under
`.sftp-sync/backups/<timestamp>-<suffix>/`. Incoming files are staged and
checked in its `incoming` subdirectory. A durable recovery marker in
`.sftp-sync/transaction/` is written before replacing any local saves. The game
uses atomic per-file replacement and attempts file/directory flushes as supported
by the OS; the complete multi-file set is not a single filesystem operation.
The marker blocks subsequent character selection if an interruption leaves a
partially installed set. The user must restore the backup before proceeding.

A server lock can remain if a client crashes or connection cleanup fails. There
is no unattended lock expiration: another device must never steal a potentially
live writer's lock.

## Conflict management

Automatic overwrites are prevented when:

- both local and remote sets changed relative to the common baseline;
- both devices already contain different saves on initial setup;
- a previously synchronized filename is absent (deletion is not propagated);
- the server generation rolled back or has inconsistent metadata;
- local files changed again while a download was being prepared.

Even changes in different characters stop as a collection-level conflict,
rather than risking duplicated/lost stash items. The current version displays
an explanatory conflict status and preserves both endpoints. There is deliberately
no one-click conflict-resolution dialog or force-overwrite button.

To resolve safely:

1. Stop play and synchronization on **all** devices. Make independent copies of
   every local save directory and retain all server generations.
2. Compare the complete local and server sets. Extract a server generation using
   the recovery tool below. Decide which set is authoritative; where necessary
   keep both as complete backups rather than manually mixing character slots and
   stash files.
3. If keeping the server set, while the game is closed on the other device
   archive its local allowlisted files separately and copy the verified complete
   server set in their place. If needed, archive that endpoint's local baseline
   (not the actual saves), so the next sync can establish a fresh baseline.
4. If keeping the local set instead, the safest route is a **new empty dedicated
   server subdirectory**, with the original generations retained. Upload the
   chosen complete set there, and configure other devices only after backing
   them up. This avoids destructive remote history edits.

A deliberate game-side deletion is not synchronized automatically. To propagate
a chosen deletion, use the same explicit fresh-directory procedure once all
devices' saves are independently backed up.

## Recovery

### Local installation interrupted

1. Close the game on all devices. Do not continue playing a partially replaced
   collection, and do not manually delete the recovery marker first.
2. Copy the full local save directory and `.sftp-sync` to a separate safe place.
3. Read `.sftp-sync/transaction/backup.txt` to identify the original backup
   directory in `.sftp-sync/backups`. If the marker was created without the
   reference, investigate the most recent backup folders rather than guessing.
4. Compare the original backup's allowlisted files with those currently present.
   Move the currently installed allowlisted files to a separate archive
   directory, and restore the **complete original set** from the backup root
   (not `incoming`). New files introduced by the failed installation should
   not remain in the restored set. Check the original set on a disposable copy.
5. Only once restored and backed up, move the `transaction` directory out of
   `.sftp-sync`. The next synchronization will compare the restored files with
   the baseline. Do not erase the only copy of a save.

### Restore from server history

Download a chosen committed `snapshot-...` file from the server with an
administrator's normal file transfer mechanism. The optional offline recovery
script uses Python 3 to verify the generation's hash and all individual save
hashes, then extract **only** allowlisted saves to a new output directory:

```sh
python tools/extract_sftp_snapshot.py /path/to/snapshot-0000000000000001-<hash> /path/to/new-recovery-directory
```

Replace the example placeholder with the actual filename. The recovery script
refuses an existing output directory and never writes to the game saves by
itself. Verify the extracted set using a test installation before following
the explicit local/server conflict-resolution procedure above. Do not rename
a historical generation to a newer generation: its name and hash are part of
the protocol. Keep independent server backups outside the writable SFTP account.

## Build and installation

See [building.md](building.md) for the project's usual dependencies and
platform instructions. Build requires CMake >= 3.22, a suitable C++23 compiler,
the platform-specific existing DevilutionX dependencies, libssh2 >= 1.10
(prefer a maintained release with OpenSSL or another supported crypto backend)
and the existing Asio dependency. Use SDL2/SDL3, packed saves and network support.

### Windows x64

Install Visual Studio 2022 with Desktop development with C++, Windows SDK,
CMake, Ninja, Git and vcpkg. In the x64 developer prompt set `VCPKG_ROOT` to
the vcpkg checkout used for the manifest, then:

```powershell
cmake --preset msvc-x64-Release -DDEVILUTIONX_SFTP_SYNC=ON -DDISCORD_INTEGRATION=OFF -DUSE_GETTEXT_FROM_VCPKG=ON
cmake --build --preset msvc-x64-Release
ctest --test-dir build/msvc-x64-Release --output-on-failure -C Release
```

The manifest enables the `sftp-sync` dependency feature and libssh2's OpenSSL
backend. Run the resulting game executable from the build directory with its
usual runtime libraries and assets. Use a separate test preference/save path
or a disposable portable directory; do not launch first tests against your
existing Windows saves. A build without this feature is unchanged:
`-DDEVILUTIONX_SFTP_SYNC=OFF`.

### Android ARM64 / Android TV

Use Android Studio (or JDK 17+ and the Gradle wrapper), SDK platform 35,
NDK `29.0.14206865`, CMake 3.31 or newer and the other standard dependencies.
Cross-compile/install libssh2 and its crypto dependencies for `arm64-v8a`
with the same NDK/minimum API, preferably static libraries with PIC. Point
CMake at the Android package prefix, never at the Windows/Linux desktop
library. For instance, a suitable vcpkg `arm64-android` installation containing
libssh2 and OpenSSL can be used if built with the required NDK/API. Exact
cross-package discovery is toolchain-dependent and has not been validated.

From `android-project`, build the debug variant using the feature-specific
Gradle properties (Windows PowerShell example):

```powershell
.\gradlew.bat :app:assembleDebug -PSFTP_SYNC "-PSFTP_CMAKE_PREFIX_PATH=C:/path/to/arm64-android/prefix"
```

The flag selects ARM64 and disables native tests for the APK. The regular debug
APK package ID ends in `.dev` and is a separate application from the official
release. This is preferred for test saves and Android TV testing. Install the
debug APK with Android Studio or ADB on an authorized device; the existing
Leanback launcher configuration is retained. The official release and a
self-signed release generally cannot update one another when signing keys
differ. **Do not uninstall the official app to bypass a signature mismatch.**
First export/backup its saves using supported Android/device mechanisms and
test the separate debug installation. Android app signing and package-specific
storage are not handled by SFTP sync itself.

### Linux / macOS

Use the usual build instructions and an installed libssh2 development package
(or a CMake/vcpkg package) for that platform. For example:

```sh
cmake -S . -B build/sftp -DCMAKE_BUILD_TYPE=Release -DDEVILUTIONX_SFTP_SYNC=ON
cmake --build build/sftp --parallel
ctest --test-dir build/sftp --output-on-failure
```

Other platforms, SDL1, `NONET` and `UNPACKED_SAVES` are explicitly unavailable
with the feature enabled.

## Validation

Automated tests in `test/save_sync_test.cpp` use only simulated data in an
in-memory backend and unique disposable operating-system temporary directories.
They exercise first upload/download, Diablo/Hellfire and shared stash capture,
offline retry, independent and simultaneous changes, lock contention, interrupted
and corrupted transfers, preservation of generations, deletion prevention,
cancellation/failure statuses, persistent baseline, local backup and recovery
marker. The mock authentication/host-key cases test failure propagation, not
libssh2 authentication itself.

The editing environment did not contain accessible CMake, Ninja, C++ compiler,
vcpkg, or the required Android SDK/NDK. The available JDK was version 15,
which is too old for the current Android Gradle Plugin. WSL and Docker were inaccessible.
Consequently no C++ tests, existing regression tests, local-SFTP integration
tests, Windows executable or Android APK could be run or produced. No real save
files or real credentials were used, and no server was accessed. The source,
translation catalog and line endings were checked statically only. Before
upstream submission, compile both feature-enabled and feature-disabled builds,
run all CTest tests, and exercise Android ARM64/TV on actual devices.

The integration test in `test/save_sync_sftp_test.cpp` is opt-in. It refuses
non-loopback hosts and requires a disposable username starting with `dvl-test`,
an empty remote directory whose final component starts with
`devilutionx-sftp-test-`, and the following environment variables:

- `DVL_SFTP_TEST_ALLOW_WRITE=yes`
- `DVL_SFTP_TEST_HOST` (127.0.0.1, ::1 or localhost), `DVL_SFTP_TEST_PORT`
- `DVL_SFTP_TEST_USER`, `DVL_SFTP_TEST_DIRECTORY`, `DVL_SFTP_TEST_HOST_KEY`,
  `DVL_SFTP_TEST_PASSWORD` (disposable credentials only)

Execute `ctest -R SaveSyncSftp --output-on-failure` in the build directory.
It checks the actual login, pin mismatch, login rejection, cancellation, upload,
download and concurrent-change detection, and leaves committed test generations
for inspection. It is skipped by default.

A real local OpenSSH test should use a new disposable user and empty directory;
test first upload and second-device download, wrong password, rotated host key,
interrupted transfer/connection, force-stop Android, and manual recovery of a
stale lock. Include a stash-to-character item transfer and previously existing
different saves on both devices. Never use your real characters for this test.

## Troubleshooting and known limitations

| Status or problem | Safest next step |
| --- | --- |
| Host key mismatch | Verify the server's actual host public key independently. Do not disable verification. |
| Authentication failed | Check username, password/key path, passphrase and server policy. Set endpoint details before password. |
| Connection or transfer failed | Check hostname/port, SFTP access and firewall. Continue offline if needed. |
| Locked or not writable | Check permissions. If a stale `sync-lock` exists, confirm all clients are closed and back up the remote directory before removing **only** that abandoned lock and its temporary file. |
| Hash integrity failure | Retain all generations; inspect storage/disk errors and use a verified previous generation. |
| Local data error | Check access, free disk space, valid packed MPQ archives, or leftover `.new` state files. Never delete saves to fix this. |
| Recovery required | Follow the local recovery procedure before character selection. |
| Conflicting files or deletion | Both copies remain protected. Follow explicit conflict management. |
| No password persisted | Secure credential storage may be unavailable; re-enter it for this session. |
| Slow sync | The implementation currently transfers complete snapshots, not deltas; no automatic server-history pruning. |

The worker uses a 10-second connection setup deadline and a 120-second operation
deadline, with cooperative cancellation and a short cleanup attempt; platform
DNS resolution and OS shutdown can outlast the nominal timeout. Local capture,
hashing/verification for installation and disk replacement involve bounded
local disk/CPU work; very large save collections may briefly affect frame times
or consume substantial memory. Each archive is capped at 64 MiB and each
snapshot at 256 MiB. No automatic compression, retention or delta transfer.
Use independent backups and monitor server disk usage. The protocol coordinates
clients using this feature on different devices; running multiple game processes
against the same local save directory is unsupported. Remote history provides
logical versioning, not a substitute for independent backups or protection
against a compromised server/admin. Sudden hardware/power failure durability
depends on the server and local filesystem.

A full conflict-choice dialog, automatic recovery/rollback, Linux/macOS secret
stores, a private-key file picker, robust background Android lifecycle
integration, hardened resource limits and a validated release build are future
work. The implemented safety fallback is to stop rather than guess which
version to overwrite.
