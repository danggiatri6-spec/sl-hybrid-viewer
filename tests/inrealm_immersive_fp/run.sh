#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$DIR/../.." && pwd)"
BUILD_DIR="$(mktemp -d)"
trap 'rm -rf "$BUILD_DIR"' EXIT
g++ -std=c++17 -Wall -Wextra -Werror -O2 \
    -I"$ROOT/hybridworld/inrealm_mode" \
    "$ROOT/hybridworld/inrealm_mode/inrealm_immersive_fp.cpp" \
    "$DIR/test_immersive_fp.cpp" -o "$BUILD_DIR/test_immersive_fp"
"$BUILD_DIR/test_immersive_fp"
python3 "$DIR/test_source_guards.py"
