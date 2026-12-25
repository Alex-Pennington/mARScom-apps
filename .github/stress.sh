#!/usr/bin/env bash
# Temporary: assemble the core as scripts/install.sh does, build once, run ctest RUNS times.
# Usage: stress.sh LOAD(none|cpu) RUNS OUT_DIR
set -uo pipefail
load=$1 runs=$2 out=$3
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
python3 -IB "$apps/assemble.py" "$work/mARScom-network" "$work/mARScom-contracts" "$work/core" || exit 1
cmake -S "$work/core" -B "$work/build" -DCMAKE_BUILD_TYPE=Release >"$out/configure.log" || exit 1
cmake --build "$work/build" -j "$(nproc)" >"$out/build.log" 2>&1 || { tail -50 "$out/build.log"; exit 1; }
if [ "$load" = cpu ]; then
    for _ in $(seq $(($(nproc) * 2))); do (while :; do :; done) & done
fi
trap 'jobs -p | xargs -r kill' EXIT
bad=0
cd "$work/build" || exit 1
for i in $(seq "$runs"); do
    if ctest --output-on-failure >"$out/run-$i.log" 2>&1; then
        echo "run $i pass $(grep 'Total Test time' "$out/run-$i.log")"
    else
        bad=$((bad + 1))
        echo "run $i FAIL"
        sed -n '/tests passed\|The following tests FAILED/,$p' "$out/run-$i.log"
    fi
done
echo "RESULT load=$load failed=$bad of $runs"
[ "$bad" = 0 ]
