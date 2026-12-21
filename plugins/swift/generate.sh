#!/bin/bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SWIFT_DIR="$REPO_ROOT/plugins/swift"
SCHEMAS="bebop/schemas"
BEBOPC="${BEBOPC:-$REPO_ROOT/build/cmake/bin/bebopc}"
SWIFT="${SWIFT:-swift}"

if [ ! -x "$BEBOPC" ]; then
  echo "error: bebopc not found at $BEBOPC"
  echo "       run 'make' from repo root first"
  exit 1
fi

echo "Building bebopc-gen-swift..."
cd "$REPO_ROOT"
SWIFT_SCRATCH="${SWIFT_SCRATCH:-$REPO_ROOT/build/swift}"
"$SWIFT" build --scratch-path "$SWIFT_SCRATCH" --product bebopc-gen-swift -q
PLUGIN="$SWIFT_SCRATCH/debug/bebopc-gen-swift"

TMPDIR=$(mktemp -d)
trap "rm -rf $TMPDIR" EXIT


echo "Generating descriptor.bb.swift + plugin.bb.swift..."
"$BEBOPC" build \
  "$SCHEMAS/bebop/descriptor.bop" \
  "$SCHEMAS/bebop/plugin.bop" \
  -I "$SCHEMAS" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/plugin" \
  -q 2>/dev/null
cp "$TMPDIR/plugin/descriptor.bb.swift" "$SWIFT_DIR/Sources/BebopPlugin/Generated/"
cp "$TMPDIR/plugin/plugin.bb.swift" "$SWIFT_DIR/Sources/BebopPlugin/Generated/"


echo "Generating json.bb.swift..."
"$BEBOPC" build \
  "$SCHEMAS/bebop/json.bop" \
  -I "$SCHEMAS" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/json" \
  -q 2>/dev/null
sed '/^import SwiftBebop$/d' "$TMPDIR/json/json.bb.swift" > "$SWIFT_DIR/Sources/SwiftBebop/json.bb.swift"

echo "Generating view_index.bb.swift..."
"$BEBOPC" build \
  "$SCHEMAS/bebop/view_index.bop" \
  -I "$SCHEMAS" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/view_index" \
  -q 2>/dev/null
sed '/^import SwiftBebop$/d' "$TMPDIR/view_index/view_index.bb.swift" > "$SWIFT_DIR/Sources/SwiftBebop/view_index.bb.swift"

echo "Generating rpc.bb.swift..."
"$BEBOPC" build \
  "$SCHEMAS/bebop/rpc.bop" \
  -I "$SCHEMAS" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/rpc" \
  -q 2>/dev/null
sed '/^import SwiftBebop$/d' "$TMPDIR/rpc/rpc.bb.swift" > "$SWIFT_DIR/Sources/SwiftBebop/RPC/rpc.bb.swift"

echo "Generating test_service.bb.swift..."
"$BEBOPC" build \
  "plugins/swift/Tests/SwiftBebopTests/test_service.bop" \
  -I "$SCHEMAS" \
  --plugin=swift="$PLUGIN" \
  -D Services=both \
  --swift_out="$TMPDIR/test" \
  -q 2>/dev/null
cp "$TMPDIR/test/test_service.bb.swift" "$SWIFT_DIR/Tests/SwiftBebopTests/"

"$BEBOPC" build \
  "tests/schemas/deprecated_fields.bop" \
  -I "$SCHEMAS" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/test" \
  -q 2>/dev/null
cp "$TMPDIR/test/deprecated_fields.bb.swift" "$SWIFT_DIR/Tests/SwiftBebopTests/"

"$BEBOPC" build \
  "tests/schemas/literals.bop" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/test" \
  -q 2>/dev/null
cp "$TMPDIR/test/literals.bb.swift" "$SWIFT_DIR/Tests/SwiftBebopTests/"

"$BEBOPC" build \
  "tests/schemas/reflection.bop" \
  -I "$SCHEMAS" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/test" \
  -q 2>/dev/null
cp "$TMPDIR/test/reflection.bb.swift" "$SWIFT_DIR/Tests/SwiftBebopTests/"

"$BEBOPC" build \
  "tests/schemas/nested_collections.bop" \
  --plugin=swift="$PLUGIN" \
  --swift_out="$TMPDIR/test" \
  -q 2>/dev/null
cp "$TMPDIR/test/nested_collections.bb.swift" "$SWIFT_DIR/Tests/SwiftBebopTests/"

echo "Done."
