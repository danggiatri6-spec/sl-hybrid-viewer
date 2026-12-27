#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
BUILD_DIR="$(mktemp -d)"
trap 'rm -rf "$BUILD_DIR"' EXIT

"${CXX:-g++}" -std=c++17 -Wall -Wextra -Werror \
    -I"$REPO_ROOT/hybridworld/inrealm_mode" \
    "$SCRIPT_DIR/test_scene_pack_policy.cpp" -o "$BUILD_DIR/test_policy"
"$BUILD_DIR/test_policy"
python3 "$SCRIPT_DIR/test_source_publish.py"
echo "Scene publish guard tests passed."
