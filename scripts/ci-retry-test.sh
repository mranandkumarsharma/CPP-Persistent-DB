#!/bin/sh
# Tests ci-retry.sh: CI is started again only when GitHub had no machine for a
# job, never when one ran and failed, and never over a newer push.
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failures=0

# A stand-in for gh: each question about the run takes the next answer. It stops
# answering after 30 questions, so a script that never ends fails here.
cat > "$work/gh" <<'GH'
#!/bin/sh
echo call >> "$STATE/calls"
[ "$(wc -l < "$STATE/calls")" -le 30 ] || exit 1
case "$*" in
*rerun*) echo rerun >> "$STATE/reruns" ;;
*/jobs*) cat "$STATE/ran" ;;
*workflows*) cat "$STATE/newest" ;;
*) head -1 "$STATE/runs"
   if [ "$(wc -l < "$STATE/runs")" -gt 1 ]; then sed 1d "$STATE/runs" > "$STATE/next"; mv "$STATE/next" "$STATE/runs"; fi ;;
esac
GH
chmod +x "$work/gh"

# check NAME JOBS_THAT_RAN NEWEST_RUN RERUNS MESSAGE RUN...
check() {
    name=$1 want=$4 says=$5
    echo "$2" > "$work/ran"
    echo "$3" > "$work/newest"
    : > "$work/reruns"
    : > "$work/calls"
    shift 5
    printf '%s\n' "$@" > "$work/runs"
    out=$(PATH="$work:$PATH" STATE="$work" PAUSE=0 ./ci-retry.sh 77 2>&1) || out="exit $?: $out"
    got=$(wc -l < "$work/reruns" | tr -d ' ')
    case "$got $out" in
    "$want "*"$says"*) echo "ok   $name" ;;
    *) echo "FAIL $name: started again $got times, want $want: $out"; failures=$((failures + 1)) ;;
    esac
}

first='completed failure 1 9 main'
second='completed failure 2 9 main'
check 'no machine, then passes' 0 77 1 'try 2 ended: success' \
    "$first" 'queued none 2 9 main' 'in_progress none 2 9 main' 'completed success 2 9 main'
check 'no machine, twice' 0 77 2 'try 3 ended: success' "$first" "$second" 'completed success 3 9 main'
check 'never a machine' 0 77 3 'giving up' \
    "$first" "$second" 'completed failure 3 9 main' 'completed failure 4 9 main'
check 'a test failed' 1 77 0 'a person should look' "$first"
check 'a newer push' 0 78 0 'run 78 is newer' "$first"
check 'cancelled by a newer one' 0 78 0 'ended: cancelled' 'completed cancelled 1 9 main'
check 'replaced while waiting' 0 77 1 'try 2 ended: cancelled' \
    "$first" 'queued none 2 9 main' 'completed cancelled 2 9 main'
exit "$failures"
