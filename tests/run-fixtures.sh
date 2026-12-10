#!/bin/bash
# Run every hang fixture on the QNX target and assert what xray reports.
# Needs: a booted target (tools/run-qnx.sh), binaries pushed (tools/qnx-push build/x86_64/*), jq on the host.
# Writes the raw target output to evidence/<fixture>.log.
set -u
cd "$(dirname "$0")/.."
SSH=tools/qnx-ssh
EVIDENCE=${EVIDENCE:-evidence}
mkdir -p "$EVIDENCE"
$SSH "slay -f -Q abba sendcycle inversion >/dev/null 2>&1; sleep 1; true"   # clear leftovers
pass=0 fail=0

ok()   { echo "PASS $1"; pass=$((pass + 1)); }
bad()  { echo "FAIL $1: $2"; fail=$((fail + 1)); }

# run_case <name> <fixture command> <xray query>; prints "READY..." line then the query JSON
run_case() {
    $SSH "cd /tmp; $2 > /tmp/$1.ready 2>&1 & sleep 2; cat /tmp/$1.ready; echo '--- xray summary'; ./xray summary; echo '--- xray $3'; ./xray $3; slay -f -Q $(basename ${2%% *}) >/dev/null 2>&1; sleep 1; true" \
        | tee "$EVIDENCE/$1.log"
}

json_of() { sed -n '/^--- xray [a-z]*$/,$p' "$EVIDENCE/$1.log" | tail -n +2 | grep -v '^--- ' | tail -1; }

# 1. AB-BA mutex deadlock: exactly one cycle, the fixture's two threads
run_case abba "./abba 30" cycles >/dev/null
ready=$(grep READY "$EVIDENCE/abba.log")
pid=$(sed -n 's/.*pid=\([0-9]*\).*/\1/p' <<<"$ready")
tids=$(sed -n 's/.*tids=\([0-9,]*\).*/\1/p' <<<"$ready")
got=$(json_of abba | jq -r --argjson p "$pid" '[.cycles[] | select(any(.threads[]; .pid==$p)) | .threads[] | .tid] | sort | join(",")')
n=$(json_of abba | jq --argjson p "$pid" '[.cycles[] | select(any(.threads[]; .pid==$p))] | length')
[ "$got" = "$(tr , '\n' <<<"$tids" | sort -n | paste -sd,)" ] && [ "$n" = 1 ] && ok "abba cycle = tids $got" || bad abba "expected tids $tids in one cycle, got '$got' in $n"

# 2. Two-process SEND cycle: one cycle containing exactly both pids
run_case sendcycle "./sendcycle 30" cycles >/dev/null
pids=$(sed -n 's/.*pids=\([0-9,]*\).*/\1/p' "$EVIDENCE/sendcycle.log")
p1=${pids%,*}
got=$(json_of sendcycle | jq -r --argjson p "$p1" '[.cycles[] | select(any(.threads[]; .pid==$p)) | .threads[] | .pid] | sort | join(",")')
[ "$got" = "$(tr , '\n' <<<"$pids" | sort -n | paste -sd,)" ] && ok "sendcycle cycle = pids $got" || bad sendcycle "expected pids $pids, got '$got'"

# 3. Priority inversion without inheritance: high waits on low, starved by med
run_case inversion-none "./inversion none 10" inversions >/dev/null
r=$(grep READY "$EVIDENCE/inversion-none.log")
pid=$(sed -n 's/.*pid=\([0-9]*\).*/\1/p' <<<"$r"); low=$(sed -n 's/.*low=\([0-9]*\).*/\1/p' <<<"$r")
high=$(sed -n 's/.*high=\([0-9]*\).*/\1/p' <<<"$r"); med=$(sed -n 's/.*med=\([0-9]*\).*/\1/p' <<<"$r")
got=$(json_of inversion-none | jq -r --argjson p "$pid" '[.inversions[] | select(.waiter.pid==$p) | "\(.waiter.tid)/\(.holder.tid)/\(.starved_by.tid)/\(.active)"] | join(" ")')
[ "$got" = "$high/$low/$med/true" ] && ok "inversion waiter=$high holder=$low starved_by=$med" || bad inversion-none "expected $high/$low/$med/true, got '$got'"

# 4. Same scenario with priority inheritance: QNX boosts the holder, nothing to report
run_case inversion-inherit "./inversion inherit 10" inversions >/dev/null
pid=$(sed -n 's/.*pid=\([0-9]*\).*/\1/p' "$EVIDENCE/inversion-inherit.log")
got=$(json_of inversion-inherit | jq --argjson p "$pid" '[.inversions[] | select(.waiter.pid==$p or .holder.pid==$p)] | length')
[ "$got" = 0 ] && ok "inherit: no inversion reported" || bad inversion-inherit "expected 0 inversions, got $got"

# 5. Idle system: no findings at all
$SSH 'cd /tmp; ./xray summary; echo "--- xray graph"; ./xray graph' > "$EVIDENCE/idle.log"
got=$(json_of idle | jq '(.cycles|length) + (.inversions|length)')
[ "$got" = 0 ] && ok "idle system: no cycles, no inversions" || bad idle "expected 0 findings, got $got"

# 6. Resource manager: /dev/xray/cycles reports the same AB-BA cycle as the CLI
$SSH 'cd /tmp; pidin -f an | grep -q xrayd || ./xrayd; sleep 1; ./abba 30 > /tmp/rm.ready & sleep 2; cat /tmp/rm.ready; echo "--- ls"; ls /dev/xray; echo "--- xray cycles"; cat /dev/xray/cycles; slay -f -Q abba; true' > "$EVIDENCE/resmgr.log"
pid=$(sed -n 's/.*pid=\([0-9]*\).*/\1/p' "$EVIDENCE/resmgr.log")
files=$(sed -n '/^--- ls$/,/^--- xray/p' "$EVIDENCE/resmgr.log" | grep -vc '^---')
got=$(json_of resmgr | jq -r --argjson p "$pid" '[.cycles[] | select(any(.threads[]; .pid==$p)) | .threads[] | .tid] | sort | join(",")')
[ "$files" = 4 ] && [ "$got" = "2,3" ] && ok "/dev/xray: 4 files, cycles = tids $got" || bad resmgr "expected 4 files and tids 2,3, got $files files and '$got'"

# 7. Resource manager under churn: 100 reads while fixtures start and die, daemon stays up
$SSH 'cd /tmp; i=0; bad=0; while [ $i -lt 100 ]; do if [ $((i % 10)) = 0 ]; then ./abba 2 >/dev/null & ./sendcycle 2 >/dev/null & fi; cat /dev/xray/graph >/dev/null || bad=$((bad+1)); i=$((i+1)); done; echo "reads=$i failed=$bad alive=$(pidin -f an | grep -c xrayd)"' > "$EVIDENCE/resmgr-stress.log"
grep -q 'reads=100 failed=0 alive=1' "$EVIDENCE/resmgr-stress.log" && ok "/dev/xray stress: 100 reads, 0 failures, daemon alive" || bad resmgr-stress "$(cat "$EVIDENCE/resmgr-stress.log")"

echo "passed $pass, failed $fail"
[ "$fail" = 0 ]
