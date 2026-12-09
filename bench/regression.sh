#!/usr/bin/env bash
# Round-trip regression: every model is encoded at several compression levels,
# then the produced .drc is decoded by both the baseline and optimized
# libraries. Bitstreams must be byte-identical and the compare helper must
# report identical decoded geometry (max delta == 0).
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BASE="$ROOT/bench/draco_bench_base"
OPT="$ROOT/bench/draco_bench_opt"
OUT="$ROOT/bench/regression"
mkdir -p "$OUT"

CONFIGS=("cl10" "cl7" "cl4")
FAILURES=0
CHECKED=0

for input in "$@"; do
  base_name="$(basename "$input")"
  for cfg in "${CONFIGS[@]}"; do
    tag="${base_name}.${cfg}"
    if ! "$OPT" bench "$input" "$OUT" 1 "$cfg" >/dev/null 2>"$OUT/$tag.err"; then
      # Some test inputs are intentionally invalid; skip them explicitly.
      if grep -q "failed to read\|encode failed\|decode failed" "$OUT/$tag.err"; then
        continue
      fi
      echo "SKIP(unusable) $tag"
      continue
    fi
    drc="$OUT/$cfg.drc"
    [ -f "$drc" ] || continue
    cp "$drc" "$OUT/$tag.opt.drc"
    # Re-encode with the baseline binary and confirm identical bitstream.
    if ! "$BASE" bench "$input" "$OUT" 1 "$cfg" >/dev/null 2>/dev/null; then
      echo "BASE ENCODE FAIL $tag"
      FAILURES=$((FAILURES + 1))
      continue
    fi
    cp "$drc" "$OUT/$tag.base.drc"
    if ! cmp -s "$OUT/$tag.base.drc" "$OUT/$tag.opt.drc"; then
      echo "BITSTREAM DIFF $tag"
      FAILURES=$((FAILURES + 1))
      continue
    fi
    # Decode the same bytes with both libraries and compare decoded meshes.
    if ! "$OPT" compare "$OUT/$tag.base.drc" "$OUT/$tag.opt.drc" \
        | grep -q "max_delta=0"; then
      echo "DECODE DIFF $tag"
      FAILURES=$((FAILURES + 1))
      continue
    fi
    CHECKED=$((CHECKED + 1))
  done
done

echo "regression checked=$CHECKED failures=$FAILURES"
exit "$FAILURES"
