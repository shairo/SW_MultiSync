#!/bin/sh
# Runs test_relay18 over the reference captures with --dump, into OUT, and compares the dumps with relay_baseline.sha256.
# Then runs test_relay18_ext (an external source, as a plug-in's put_external, for every moving vehicle) over the same
# captures and session_20261218_021929_119 (a missile launched beside its only player), and compares those dumps too.
# Usage: sh tools/rectest/relay_baseline.sh [OUT] [TEST_RELAY18_EXE] [CAPTURE_DIR] [TEST_RELAY18_EXT_EXE]
OUT=${1:-build/baseline}; TR=${2:-build/test_relay18.exe}; C=${3:-build/captures}; TE=${4:-$(dirname "$TR")/test_relay18_ext.exe}
mkdir -p "$OUT"
fail=0
for cap in 211258_679 202807 120251 225156; do
  f=$C/session_20261213_$cap.swcap; [ -f "$f" ] || f=$C/session_20261210_$cap.swcap; [ -f "$f" ] || f=$C/session_20261212_$cap.swcap
  [ -f "$f" ] || { echo "relay_$cap: capture missing"; fail=1; continue; }
  for m in on off; do
    if [ $m = off ]; then x=--off; else x=; fi
    "$TR" "$f" $x --dump "$OUT/relay_${cap}_$m.dump" > "$OUT/relay_${cap}_$m.txt" 2>&1 || { echo "relay_${cap}_$m: exit $?"; fail=1; }
    echo "relay_${cap}_$m: $(tail -1 "$OUT/relay_${cap}_$m.txt")"
  done
done
# (not 20261212_225156: no vehicle in it moves, so the external replay would feed nothing)
for f in $C/session_20261213_211258_679.swcap $C/session_20261213_202807.swcap $C/session_20261210_120251.swcap \
         $C/session_20261218_021929_119.swcap; do
  cap=$(basename "$f" .swcap); cap=${cap#session_}
  [ -f "$f" ] || { echo "ext_$cap: capture missing"; fail=1; continue; }
  "$TE" "$f" --dump "$OUT/relay_ext_$cap.dump" > "$OUT/relay_ext_$cap.txt" 2>&1 || { echo "ext_$cap: exit $?"; fail=1; }
  echo "ext_$cap: $(tail -1 "$OUT/relay_ext_$cap.txt")"
done
# The list may be checked out with CRLF (core.autocrlf): strip CR before sha256sum reads it.
tr -d '\r' < tools/rectest/relay_baseline.sha256 > "$OUT/relay_baseline.sha256"
(cd "$OUT" && sha256sum -c relay_baseline.sha256) || fail=1
[ $fail = 0 ] && echo "RESULT: ok" || { echo "RESULT: FAIL"; exit 1; }
