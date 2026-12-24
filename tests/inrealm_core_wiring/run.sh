#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
BUILD_DIR="$(mktemp -d)"
trap 'rm -rf "$BUILD_DIR"' EXIT
g++ -std=c++17 -Wall -Wextra -Werror -O2 \
    "$ROOT/hybridworld/inrealm_mode/inrealm_parcel_filter.cpp" \
    "$DIR/test_pure_inrealm.cpp" -o "$BUILD_DIR/test_pure_inrealm"
"$BUILD_DIR/test_pure_inrealm"
python3 "$DIR/test_source_guards.py"
