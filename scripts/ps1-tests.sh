#!/bin/bash
# Run the self-checking arms of ps1spu_test. Start it from the top of the tree:
#   cmake --build <dir> --target ps1spu_test && scripts/ps1-tests.sh <dir>/ps1spu_test
# Every arm prints its measurements; an arm passes when it exits with 0 within the time limit.
# Logs go to $PS1_TEST_LOGS (default: a new temporary directory).

bin=${1:?usage: scripts/ps1-tests.sh <path to ps1spu_test>}
logs=${PS1_TEST_LOGS:-$(mktemp -d)}
limit=${PS1_TEST_LIMIT:-600}
mkdir -p "$logs/spu" "$logs/sfz" "$logs/damaged" || exit 2
[ -x "$bin" ] || { echo "no such binary: $bin"; exit 2; }
[ -f papers/ps1-examples/keynote.fur ] || { echo "run this from the top of the tree"; exit 2; }

arms="alignloop clock damaged dawedit dawlen dawmap dawnotes envlen envoff fmt formats fxsong fxtoggle hints
  noise osc pmod ps2 ps2ram ramhigh reverb rvbnames rvbregs sfz slides special spu sweep
  xmedge xmp xmrel"

ran=0
failed=""
for arm in $arms; do
  args=()
  if [ "$arm" = spu ] || [ "$arm" = sfz ] || [ "$arm" = damaged ]; then args=("$logs/$arm"); fi
  start=$SECONDS
  timeout "$limit" "$bin" "$arm" "${args[@]}" > "$logs/$arm.log" 2>&1
  rc=$?
  ran=$((ran+1))
  if [ $rc -eq 0 ]; then
    echo "ok    $arm ($((SECONDS-start)) s)"
  else
    echo "FAIL  $arm (exit $rc, $((SECONDS-start)) s)"
    tail -n 40 "$logs/$arm.log" | cut -c1-300 | sed 's/^/      | /'
    failed="$failed $arm"
  fi
done

echo "$ran arms run, failed:${failed:- none}. Logs: $logs"
[ -z "$failed" ]
