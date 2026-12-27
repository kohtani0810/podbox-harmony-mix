#!/bin/sh
set -eu

playlist_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
firmware_dir=$(CDPATH= cd -- "$playlist_dir/../../firmware" && pwd)
test_dir=$(mktemp -d)
trap 'rm -rf -- "$test_dir"' EXIT
touch "$test_dir/config.h"

"${CC:-cc}" -std=c11 -Wall -Wextra -Werror "$@" \
    -iquote "$test_dir" -iquote "$playlist_dir" -iquote "$firmware_dir/include" \
    "$playlist_dir/instantmix_recovery.c" \
    "$firmware_dir/common/crc32.c" \
    "$playlist_dir/tests/instantmix_recovery_test.c" \
    -Wl,--wrap=write -Wl,--wrap=fsync -o "$test_dir/recovery-test"
cd "$test_dir"
./recovery-test
