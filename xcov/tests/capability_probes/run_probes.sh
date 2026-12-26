#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
cd "$ROOT"

PYTHON="$ROOT/.conda-xverif/bin/python"
PROBE_DIR="$ROOT/xcov/tests/capability_probes"
BUILD_DIR="$PROBE_DIR/build"
RESULT_DIR="$PROBE_DIR/results/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$BUILD_DIR" "$RESULT_DIR"

make -C xcov >/dev/null

g++ -std=c++17 -Ixcov/src \
  -o "$BUILD_DIR/probe_ucapi_abi" \
  "$PROBE_DIR/probe_ucapi_abi.cpp" \
  "$ROOT/xcov/build/src/coverage/ucapi_loader.o" \
  "$ROOT/xcov/build/src/core/errors.o" -ldl

VDB_COMPREHENSIVE=$("$PYTHON" - "$ROOT" <<'PY'
import glob, os, sys
root = sys.argv[1]
matches = glob.glob(os.path.join(
    root, ".xverif-test-cache", "fixtures", "xcov.comprehensive",
    "versions", "*", "resources", "comprehensive.vdb"))
print(os.path.realpath(sorted(matches)[-1]))
PY
)

for run in 1 2; do
  for mode in alliter instance functional regions; do
    "$BUILD_DIR/probe_ucapi_abi" "$mode" "$VDB_COMPREHENSIVE" \
      "$RESULT_DIR/abi-${mode}-${run}" >"$RESULT_DIR/abi-${mode}-${run}.txt" 2>&1
  done
  "$PYTHON" "$PROBE_DIR/probe_backend.py" \
    >"$RESULT_DIR/backend-${run}.json" 2>"$RESULT_DIR/backend-${run}.err"
  "$PYTHON" "$PROBE_DIR/probe_policy.py" \
    >"$RESULT_DIR/policy-${run}.json" 2>"$RESULT_DIR/policy-${run}.err"
  "$PYTHON" "$PROBE_DIR/probe_roundtrip.py" \
    >"$RESULT_DIR/roundtrip-${run}.json" 2>"$RESULT_DIR/roundtrip-${run}.err"
  "$PYTHON" "$PROBE_DIR/probe_exports.py" \
    >"$RESULT_DIR/exports-${run}.json" 2>"$RESULT_DIR/exports-${run}.err"
done

(cd "$RESULT_DIR" && sha256sum abi-*.txt backend-*.json > SHA256SUMS)
printf 'probe results: %s\n' "$RESULT_DIR"
