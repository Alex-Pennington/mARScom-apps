#!/usr/bin/env bash
# Temporary: assemble the core as scripts/install.sh does and build it in ~/stress.
# Usage: stress.sh [break]   (break: assemble only, with one test made to fail)
set -euo pipefail
export LC_ALL=C.UTF-8 PATH=/usr/sbin:/usr/bin:/sbin:/bin
umask 022
apps=$PWD
work=$HOME/stress
mkdir -p "$work"
fetch() {
    git init -q "$work/$1"
    git -C "$work/$1" fetch -q --depth=1 "https://github.com/Alex-Pennington/$1.git" "$2"
    git -C "$work/$1" checkout -q FETCH_HEAD
}
fetch mARScom main
pin() { awk -v r="$1" '$1 == r {print $2}' "$work/mARScom/station-pins.txt"; }
fetch mARScom-network "$(pin mARScom-network)"
fetch mARScom-contracts "$(pin mARScom-contracts)"
python3 -IB "$apps/assemble.py" "$work/mARScom-network" "$work/mARScom-contracts" "$work/core"
if [ "${1-}" = break ]; then
    echo >>"$work/core/tests/fixtures/services/amateur.json"
    exit 0
fi
[ "${1-}" = assemble ] && exit 0
cmake -S "$work/core" -B "$work/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$work/build" -j "$(nproc)" >"$work/build.log" 2>&1 || { tail -50 "$work/build.log"; exit 1; }
