#!/usr/bin/env bash
# Temporary: assemble the core as scripts/install.sh does and repeat named tests.
# Usage: stress.sh MODE OUT_DIR   (MODE: receipt-none | receipt-cpu | voice-forced)
set -uo pipefail
mode=$1 out=$2
export LC_ALL=C.UTF-8 PATH=/usr/sbin:/usr/bin:/sbin:/bin
umask 022
apps=$PWD
work=$HOME/stress
mkdir -p "$work" "$out"
fetch() {
    git init -q "$work/$1"
    git -C "$work/$1" fetch -q --depth=1 "https://github.com/Alex-Pennington/$1.git" "$2"
    git -C "$work/$1" checkout -q FETCH_HEAD
}
fetch mARScom main
pin() { awk -v r="$1" '$1 == r {print $2}' "$work/mARScom/station-pins.txt"; }
fetch mARScom-network "$(pin mARScom-network)"
fetch mARScom-contracts "$(pin mARScom-contracts)"
build() { # NAME SOURCE_TREE TARGET...
    local name=$1 src=$2
    shift 2
    python3 -IB "$src/assemble.py" "$work/mARScom-network" "$work/mARScom-contracts" "$work/core-$name" || exit 1
    cmake -S "$work/core-$name" -B "$work/build-$name" -DCMAKE_BUILD_TYPE=Release >/dev/null || exit 1
    cmake --build "$work/build-$name" -j "$(nproc)" --target "$@" >"$out/build-$name.log" 2>&1 ||
        { tail -50 "$out/build-$name.log"; exit 1; }
}
# Runs BINARY for up to SECONDS, COPIES at a time; keeps the output of failures.
repeat() { # BINARY SECONDS COPIES
    local end=$((SECONDS + $2)) runs=0 bad=0 i
    while ((SECONDS < end)); do
        for i in $(seq "$3"); do timeout 300 "$1" >"$out/slot-$i.log" 2>&1 & done
        for i in $(seq "$3"); do
            runs=$((runs + 1))
            wait -n || true
        done
        for i in $(seq "$3"); do
            if grep -q 'CHECK failed\|check(s) failed' "$out/slot-$i.log"; then
                bad=$((bad + 1))
                grep -v '^$' "$out/slot-$i.log" | tail -60
                cp "$out/slot-$i.log" "$out/fail-$bad.log"
            fi
        done
        ((bad >= 5)) && break
    done
    echo "RESULT $(basename "$1") failed=$bad of $runs"
}
case $mode in
receipt-*)
    build fixed "$apps" test_receipt_back
    if [ "$mode" = receipt-cpu ]; then
        for _ in $(seq "$(nproc)"); do (while :; do :; done) & done
        trap 'jobs -p | xargs -r kill 2>/dev/null' EXIT
    fi
    repeat "$work/build-fixed/test_receipt_back" 480 "$(nproc)"
    ;;
voice-forced)
    # The core's first status read, held back: before the fix and after it.
    git -C "$apps" config --global --add safe.directory "$apps"
    git -C "$apps" worktree add -q "$work/before" origin/main 2>/dev/null ||
        { git init -q "$work/before" && git -C "$work/before" fetch -q --depth=1 https://github.com/Alex-Pennington/mARScom-apps.git main && git -C "$work/before" checkout -q FETCH_HEAD; }
    cp -r "$apps" "$work/after"
    for t in before after; do
        sed -i '/if (cmd != "status") return R"({"ok":false/i\        std::this_thread::sleep_for(std::chrono::milliseconds(500));' \
            "$work/$t/appliance/tests/test_voice_no_decoder.cpp"
        grep -c 'milliseconds(500)' "$work/$t/appliance/tests/test_voice_no_decoder.cpp"
        build "$t" "$work/$t" test_voice_no_decoder
        for _ in $(seq 5); do "$work/build-$t/test_voice_no_decoder" 2>&1 | grep 'CHECK failed\|test_voice' ; echo "$t exit ${PIPESTATUS[0]}"; done
    done
    ;;
esac
