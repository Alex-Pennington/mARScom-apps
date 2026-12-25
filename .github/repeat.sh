#!/usr/bin/env bash
# Temporary. MODE: redgreen | receipt | coreapi
set -uo pipefail
mode=$1
export LC_ALL=C.UTF-8 PATH=/usr/sbin:/usr/bin:/sbin:/bin
work=$HOME/stress
bash .github/stress.sh assemble || exit 1
build() { # SOURCE BUILD TARGET
    cmake -S "$1" -B "$2" -DCMAKE_BUILD_TYPE=Release >/dev/null &&
        cmake --build "$2" -j "$(nproc)" --target "$3" >"$work/build.log" 2>&1 || { tail -30 "$work/build.log"; exit 1; }
}
if [ "$mode" = redgreen ]; then
    cp -r "$work/core" "$work/before"
    git fetch -q --depth=1 https://github.com/Alex-Pennington/mARScom-apps.git main
    git show FETCH_HEAD:appliance/src/compose.cpp >"$work/before/src/compose.cpp"
    for t in before core; do
        build "$work/$t" "$work/build-$t" test_compose
        "$work/build-$t/test_compose" 2>&1 | grep 'CHECK failed\|check(s)\|passed'
        echo "$t exit ${PIPESTATUS[0]}"
    done
    exit 0
fi
name=test_receipt_back
[ "$mode" = coreapi ] && name=test_core_api
# On a failed wait, print every core's log tail: what the message did.
if [ "$name" = test_receipt_back ]; then
    sed -i 's|^\(\s*\)CHECK(wait_for(\[\&\] { auto m = b.get(id); return m \&\& m->state == "received"; }));$|\1if (!wait_for([\&] { auto m = b.get(id); return m \&\& m->state == "received"; })) { for (Core* x : {a.get(), \&b, \&c}) { auto ev = x->events(0, 100000); std::cerr << "  core " << x->station() << " events " << ev.size() << "\\n"; for (size_t k = ev.size() > 60 ? ev.size() - 60 : 0; k < ev.size(); ++k) std::cerr << "    " << ev[k].msg_id << ": " << ev[k].text << "\\n"; } auto m = a->get(id); std::cerr << "  A row " << id << " " << (m ? m->state : "none") << " sends " << (m ? m->sends : -1) << "\\n"; CHECK(false); }|' "$work/core/tests/test_receipt_back.cpp"
    grep -c 'core " << x->station' "$work/core/tests/test_receipt_back.cpp"
fi
if [ "$name" = test_core_api ]; then
    awk '{ print } f { print "    for (Core* x : {&a, &b}) for (auto& ev : x->events(0, 100000)) std::cerr << \"  \" << (x == &a ? \"a \" : \"b \") << ev.msg_id << \": \" << ev.text << \"\\n\";"; f = 0 } /r && r->type == JsonValue::Type::Bool && r->b;$/ { f = 1 }' \
        "$work/core/tests/test_core_api.cpp" >"$work/api.cpp" && cp "$work/api.cpp" "$work/core/tests/test_core_api.cpp"
    grep -c 'x->events(0, 100000)' "$work/core/tests/test_core_api.cpp"
fi
build "$work/core" "$work/build" "$name"
end=$((SECONDS + 540))
runs=0 bad=0
while ((SECONDS < end && bad < 3)); do
    for i in $(seq 12); do timeout 120 "$work/build/$name" >"$work/slot-$i.log" 2>&1 & done
    wait
    for i in $(seq 12); do
        runs=$((runs + 1))
        if grep -q 'CHECK failed\|check(s) failed' "$work/slot-$i.log"; then
            bad=$((bad + 1))
            tail -200 "$work/slot-$i.log" | cut -c1-300
        fi
    done
done
echo "RESULT $name failed=$bad of $runs"
