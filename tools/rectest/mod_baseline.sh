#!/bin/sh
# Runs test_addon / test_relay18 over the reference captures with --dump, into OUT (default build/baseline).
# Used to check the MOD API refactor for identical output: run before and after, then `diff -r`.
# Usage: sh tools/rectest/mod_baseline.sh [OUT] [TEST_ADDON_EXE] [TEST_RELAY18_EXE]
OUT=${1:-build/baseline}; TA=${2:-build/test_addon.exe}; TR=${3:-build/test_relay18_new.exe}
C=build/captures
A211=$C/session_20261213_211258_679.swcap; A202=$C/session_20261213_202807.swcap
A001=build/t18dense3/captures/session_20261213_001227_459.swcap
mkdir -p "$OUT"
ta() { name=$1; shift; "$TA" "$@" --dump "$OUT/addon_$name.dump" > "$OUT/addon_$name.txt" 2>&1; echo "addon_$name: $(tail -1 "$OUT/addon_$name.txt")"; }
ta 211 "$A211"; ta 202 "$A202"; ta 001 "$A001"; ta 001_corrupt "$A001" --corrupt; ta 001_fl1 "$A001" --fl1
ta 211_off "$A211" --off-at 210000; ta 202_off "$A202" --off-at 100000
ta 211_stop "$A211" --stop-at 210000; ta 202_stop "$A202" --stop-at 100000
ta 211_badquat "$A211" --badquat; ta 211_other0 "$A211" --other0
for cap in 211258_679 202807 120251 225156; do
  f=$C/session_20261213_$cap.swcap; [ -f "$f" ] || f=$C/session_20261210_$cap.swcap; [ -f "$f" ] || f=$C/session_20261212_$cap.swcap
  for m in on off; do
    if [ $m = off ]; then x=--off; else x=; fi
    "$TR" "$f" $x --dump "$OUT/relay_${cap}_$m.dump" > "$OUT/relay_${cap}_$m.txt" 2>&1
    echo "relay_${cap}_$m: $(tail -1 "$OUT/relay_${cap}_$m.txt")"
  done
done
