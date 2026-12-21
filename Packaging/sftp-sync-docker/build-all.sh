#!/usr/bin/env bash
set -euo pipefail

# Resolve paths relative to this script, regardless of the current directory.
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."

compose=(docker compose -f Packaging/sftp-sync-docker/compose.yml)
mkdir -p build-sftp-docker

run_step() {
    local step="$1" service="$2"
    local log="build-sftp-docker/$service-host.log"
    printf '\n=== [%s/4] %s ===\n' "$step" "$service"
    # Also capture Compose/image-build errors that occur before the
    # container runner can create its own service log.
    if "${compose[@]}" run --rm -T "$service" 2>&1 | tee "$log"; then
        printf 'Finished: %s\n' "$service"
    else
        local status=$?
        printf '\nFailed: %s (exit code %s). See %s. Remaining steps skipped.\n' "$service" "$status" "$log" >&2
        exit "$status"
    fi
}

run_step 1 linux-quick
run_step 2 windows-x64
run_step 3 android-arm64
run_step 4 android-arm32

printf '\nAll tests and builds completed successfully.\n'
printf 'Windows: build-sftp-docker/devilutionx-sftp-windows-x64.zip\n'
printf 'Android: build-sftp-docker/devilutionx-sftp-android-arm64-debug.apk\n'
printf 'Android ARM32 / TV: build-sftp-docker/devilutionx-sftp-android-arm32-debug.apk\n'
