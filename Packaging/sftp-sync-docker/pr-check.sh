#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -gt 1 ] || { [ "$#" -eq 1 ] && [ "$1" != --builds ]; }; then
    echo "Usage: $0 [--builds]" >&2
    exit 2
fi

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.."
compose=(docker compose -f Packaging/sftp-sync-docker/compose.yml)
mkdir -p build-sftp-docker

run_check() {
    local mode="$1"
    shift
    printf '\n=== %s ===\n' "$mode"
    "${compose[@]}" run --rm -T "$@" linux-test "$mode" 2>&1 | tee "build-sftp-docker/$mode-host.log"
}

# Rebuild the Linux image to include the current fixture and lint tools.
# Stop before compiling if clang-format or translation validation fails.
run_check linux-format --build
run_check linux-test
run_check linux-nosync

if [ "${1:-}" = --builds ]; then
    bash Packaging/sftp-sync-docker/build-all.sh
fi

echo 'All requested PR checks passed.'
