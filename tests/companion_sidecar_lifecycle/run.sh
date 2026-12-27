#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$(mktemp -d)"
trap 'rm -rf "$BUILD_DIR"' EXIT
g++ -std=c++17 -Wall -Wextra -Werror -O2 "$DIR/test_launch_policy.cpp" -o "$BUILD_DIR/test_launch_policy"
"$BUILD_DIR/test_launch_policy"
python3 "$DIR/test_source_guards.py"
python3 "$DIR/test_manifest_packaging.py"
