#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 2 || $# -gt 4 ]]; then
  echo "Usage: $0 NATIVE_BIN_DIR SWIFT_GENERATOR [OUTPUT_DIR] [TRIALS]" >&2
  exit 2
fi

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
native=$(cd "$1" && pwd)
swift_generator="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
output=${3:-"$repo/build/view-index-workloads"}
trials=${4:-3}
mkdir -p "$output/generated/bebop" "$output/pairs"
output=$(cd "$output" && pwd)
cd "$repo"

"$native/bebopc" build -I bebop/schemas "$here/workloads.bop" bebop/schemas/bebop/any.bop \
  --plugin="swift=$swift_generator" --c_out="$output/generated" --cpp_out="$output/generated" \
  --swift_out="$output/generated" --typescript_out="$output/generated" -q
cp "$output/generated/any.bb.h" "$output/generated/bebop/"
cp "$here"/{fixtures,bench}.ts "$output/"
ln -sfn "$repo/plugins/typescript/packages/generator/node_modules" "$output/node_modules"
for entry in fixtures bench; do
  bun build "$output/$entry.ts" --target node --outfile "$output/$entry.mjs"
done
node "$output/fixtures.mjs" "$output/data"

cc=${CC:-clang}
cxx=${CXX:-clang++}
for schema in any workloads; do
  "$cc" -std=c23 -O3 -DNDEBUG -I bebop/include \
    -c "$output/generated/$schema.bb.c" -o "$output/$schema.bb.o"
done
"$cxx" -std=c++23 -O3 -DNDEBUG -Wall -Wextra -Werror -Wno-c99-extensions -Wno-c11-extensions \
  -I "$output/generated" -I plugins/cpp/include -I bebop/include "$here/native.cc" \
  "$output/workloads.bb.o" "$output/any.bb.o" "$native/../lib/libbebop.a" -o "$output/native"

cbfloat=plugins/swift/Sources/CBFloat16
mkdir -p "$output/swift-module-cache" "$output/CBFloat16"
cp "$cbfloat/include/cbfloat16.h" "$output/CBFloat16/"
cat > "$output/CBFloat16/module.modulemap" <<'MODULE'
module CBFloat16 {
  header "cbfloat16.h"
  export *
}
MODULE
"$cc" -O3 -mmacosx-version-min=26.0 -I "$cbfloat/include" \
  -c "$cbfloat/CBFloat16.c" -o "$output/CBFloat16.o"
swift_flags=(-disable-sandbox -O -whole-module-optimization -target "$(uname -m)-apple-macosx26.0"
  -module-cache-path "$output/swift-module-cache" -I "$output/CBFloat16")
find plugins/swift/Sources/SwiftBebop -name '*.swift' -print0 | \
  xargs -0 xcrun swiftc "${swift_flags[@]}" -emit-library -emit-module -parse-as-library \
    -module-name SwiftBebop -emit-module-path "$output/SwiftBebop.swiftmodule" \
    -o "$output/libSwiftBebop.dylib" "$output/CBFloat16.o"
xcrun swiftc "${swift_flags[@]}" -I "$output" -L "$output" -lSwiftBebop \
  -Xlinker -rpath -Xlinker "$output" "$here/Bench.swift" "$output/generated/workloads.bb.swift" \
  -o "$output/bench-swift"

for ((trial = 1; trial <= trials; ++trial)); do
  languages=(c cpp swift ts)
  if ((trial % 2 == 0)); then
    languages=(ts swift cpp c)
  fi
  : > "$output/trial-$trial.csv"
  while IFS=$'\t' read -r kind fixture; do
    for language in "${languages[@]}"; do
      case "$language" in
        swift) command=("$output/bench-swift") ;;
        ts) command=(node "$output/bench.mjs") ;;
        *) command=("$output/native" "$language") ;;
      esac
      "${command[@]}" "$fixture" "$output/data" "$output/pairs" >> "$output/trial-$trial.csv"
    done
  done < "$output/data/cases.tsv"
done
python3 "$here/results.py" "$output" "$trials"
