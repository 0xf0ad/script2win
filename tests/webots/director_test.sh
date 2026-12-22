#!/bin/sh
# The director in Webots, from end to end: a short match recorded with
# s2w --match, a project written by s2w-webots, and Webots run on it, fast and
# without rendering, with the director in its checking mode. The director
# places every robot and marker round by round, with the sensor readings
# shown, reads them back from Webots, and quits with status 0 only if each
# one is where the replay says. The saboteur uses its abilities, so their
# markers must have been shown and checked too. Then the same match is
# written out again a line at a time, each line in two writes, while a
# director made with s2w-webots --follow checks each round as its line
# arrives; it must have seen the file grow. Following a file that holds a
# finished match must wait for a new one recorded over it. The match is
# recorded as an HTML5 animation, which must hold the whole match and no
# local path, and as an MP4 movie. The director must
# quit with status 2 given the replay of another match than its world's, or
# one with no rounds. Exits 77 (skipped) without Webots, QEMU or the example
# firmware.
#
#   director_test.sh S2W S2W-WEBOTS SOURCE-DIR QEMU BWRAP DIRECTOR
set -eu

s2w=$1
webots=$2
src=$3
qemu=$4
bwrap=$5
director=$6

if [ -z "$director" ]; then
    echo "SKIP: Webots was not found when this build was configured"
    exit 77
fi
if ! why=$("$src/webots/run-webots.sh" --check); then
    echo "SKIP: $why"
    exit 77
fi
for elf in saboteur explorer; do
    if [ ! -r "$src/firmware/examples/$elf/build/$elf.elf" ]; then
        echo "SKIP: $elf is not built; run scripts/build-firmware.sh"
        exit 77
    fi
done
if [ ! -x "$qemu" ]; then
    echo "SKIP: no QEMU at $qemu; run emulator/qemu/build.sh"
    exit 77
fi
sandbox=
if [ -z "$bwrap" ] || ! "$bwrap" --ro-bind / / true 2>/dev/null; then
    echo "note: running QEMU without the sandbox"
    sandbox=--no-sandbox
fi

dir=$(mktemp -d "${TMPDIR:-/tmp}/s2w-director-test-XXXXXX")
trap 'rm -rf "$dir"' EXIT

fail() {
    echo "FAIL: $*"
    exit 1
}

# Runs the world in DIR/PROJECT (default project) with the director checking, its
# output in DIR/webots.log.
play() {
    S2W_DIRECTOR_CHECK=1 timeout 300 "$src/webots/run-webots.sh" --batch --mode=fast \
        --no-rendering --minimize --stdout --stderr "$dir/${1:-project}/worlds/match.wbt" \
        > "$dir/webots.log" 2>&1
}

# Runs the world in DIR/$1 for its director to record, its output in DIR/webots.log;
# $2 is another Webots option, or "".
recording() {
    timeout 600 "$src/webots/run-webots.sh" --batch --mode=fast --minimize $2 --stdout --stderr \
        "$dir/$1/worlds/match.wbt" > "$dir/webots.log" 2>&1
}

# Writes the recorded match to DIR/live.jsonl as s2w --match would, but slowly:
# the header, then, once the director has started, each line in two writes.
feed() {
    head -n 1 "$dir/match.jsonl"
    waited=0
    until grep -q "s2w_director" "$dir/webots.log" 2> /dev/null; do
        waited=$((waited + 1))
        [ "$waited" -lt 1200 ] || return 1
        sleep 0.1
    done
    tail -n +2 "$dir/match.jsonl" | while IFS= read -r line; do
        printf '%s,' "${line%%,*}"
        sleep 0.01
        printf '%s\n' "${line#*,}"
        sleep 0.01
    done
}

printf '[simulation]\nmaximum_rounds = 150\n[maze]\nwidth = 7\nheight = 5\n' \
    > "$dir/small.toml"
"$s2w" --match --elf "$src/firmware/examples/saboteur/build/saboteur.elf" \
    --elf "$src/firmware/examples/explorer/build/explorer.elf" \
    --config "$dir/small.toml" --seed 3 $sandbox --record "$dir/match.jsonl" \
    > "$dir/match.log" 2>&1 || { cat "$dir/match.log"; fail "s2w --match did not finish"; }
rounds=$(grep -c '"round":' "$dir/match.jsonl")
[ "$rounds" -gt 20 ] || fail "the replay has only $rounds rounds"

"$webots" "$dir/match.jsonl" --out "$dir/project" > "$dir/webots-tool.log" 2>&1 ||
    { cat "$dir/webots-tool.log"; fail "s2w-webots failed"; }
[ -x "$dir/project/controllers/s2w_director/s2w_director" ] ||
    fail "the project has no director"

status=0
play || status=$?
[ "$status" -eq 0 ] || { cat "$dir/webots.log"; fail "Webots exited with status $status"; }
said=$(grep "all 2 robots were where the replay says, in all $rounds rounds" "$dir/webots.log") ||
    { cat "$dir/webots.log"; fail "the director did not check every round"; }
counts='s/.*markers: \([0-9]*\) for abilities, \([0-9]*\) for readings.*/\1 \2/p'
read -r effects sensed << COUNTS
$(echo "$said" | sed -n "$counts")
COUNTS
[ -n "$effects" ] && [ "$effects" -gt 0 ] && [ "$sensed" -gt 0 ] ||
    fail "no ability or reading markers were checked: $said"

# The same match again, followed as it is written.
rm -f "$dir/webots.log"
feed > "$dir/live.jsonl" &
feeder=$!
"$webots" --follow "$dir/live.jsonl" --out "$dir/live" > "$dir/webots-tool.log" 2>&1 ||
    { cat "$dir/webots-tool.log"; fail "s2w-webots --follow failed"; }
status=0
play live || status=$?
wait "$feeder" || fail "the feeder never saw the director start"
[ "$status" -eq 0 ] ||
    { cat "$dir/webots.log"; fail "following, Webots exited with status $status"; }
grep -q "all 2 robots were where the replay says, in all $rounds rounds" "$dir/webots.log" ||
    { cat "$dir/webots.log"; fail "following, the director did not check every round"; }
reads=$(sed -n 's/.*its rounds came in \([0-9]*\) read.*/\1/p' "$dir/webots.log")
[ -n "$reads" ] && [ "$reads" -gt 10 ] ||
    { cat "$dir/webots.log"; fail "the director did not see the replay grow: ${reads:-no} reads"; }
cmp -s "$dir/match.jsonl" "$dir/live.jsonl" || fail "the feeder did not copy the match"

# The match as an animation, made without rendering, then as a movie.
mkdir "$dir/film"
"$webots" "$dir/match.jsonl" --out "$dir/animated" --speed 100 --animation "$dir/film/m.html" \
    > "$dir/webots-tool.log" 2>&1 || { cat "$dir/webots-tool.log"; fail "s2w-webots --animation"; }
status=0
recording animated --no-rendering || status=$?
[ "$status" -eq 0 ] && grep -q "recorded $rounds rounds as $dir/film/m.html" "$dir/webots.log" ||
    { cat "$dir/webots.log"; fail "the animation was not recorded: status $status"; }
[ -s "$dir/film/m.html" ] && [ -s "$dir/film/m.json" ] || fail "the animation has no page or data"
# It holds the whole match: 1 s held at each end, and 10 ms a round between.
last=$(grep -o '"time": *[0-9]*' "$dir/film/m.json" | tail -n 1 | tr -dc '0-9')
[ "${last:-0}" -ge $(( (rounds - 1) * 10 + 2000 - 64 )) ] ||
    fail "the animation ends at ${last:-no} ms, before the match does"
! grep -q -e "$dir" -e "resources/fonts" "$dir"/film/m.* ||
    fail "the animation holds a local path"
"$webots" "$dir/match.jsonl" --out "$dir/filmed" --speed 100 --movie "$dir/film/m.mp4" \
    > "$dir/webots-tool.log" 2>&1 || { cat "$dir/webots-tool.log"; fail "s2w-webots --movie"; }
status=0
recording filmed "" || status=$?
[ "$status" -eq 0 ] && grep -q "recorded $rounds rounds as $dir/film/m.mp4" "$dir/webots.log" ||
    { cat "$dir/webots.log"; fail "the movie was not recorded: status $status"; }
[ "$(dd if="$dir/film/m.mp4" bs=1 skip=4 count=4 2> /dev/null)" = ftyp ] ||
    fail "the movie is not an MP4 file"

# Following a file that holds a finished match waits for the next one recorded over it.
cp "$dir/match.jsonl" "$dir/again.jsonl"
"$webots" --follow "$dir/again.jsonl" --out "$dir/again" > "$dir/again.log" 2>&1 &
waiter=$!
sleep 1
kill -0 "$waiter" 2> /dev/null ||
    { cat "$dir/again.log"; fail "s2w-webots --follow did not wait for a new match"; }
sed -n '1s/"seed":3/"seed":4/p' "$dir/match.jsonl" > "$dir/again.jsonl"
wait "$waiter" || { cat "$dir/again.log"; fail "s2w-webots --follow failed on a new match"; }
grep -q "holds a finished match" "$dir/again.log" || fail "s2w-webots did not say it was waiting"
old=$(sed -n '/"--header"/{n;p;}' "$dir/project/worlds/match.wbt")
new=$(sed -n '/"--header"/{n;p;}' "$dir/again/worlds/match.wbt")
[ -n "$new" ] && [ "$new" != "$old" ] ||
    fail "s2w-webots --follow made its world from the finished match"

# The world given the replay of another match, recorded over its own.
cp "$dir/match.jsonl" "$dir/kept.jsonl"
sed '1s/"seed":3/"seed":4/' "$dir/kept.jsonl" > "$dir/match.jsonl"
status=0
play || status=$?
[ "$status" -eq 2 ] ||
    { cat "$dir/webots.log"; fail "another match's replay gave status $status"; }
grep -q "another match" "$dir/webots.log" ||
    { cat "$dir/webots.log"; fail "the director did not say the replay is another match's"; }
mv "$dir/kept.jsonl" "$dir/match.jsonl"

# The same world, its replay cut to the header.
head -n 1 "$dir/match.jsonl" > "$dir/header.jsonl"
mv "$dir/header.jsonl" "$dir/match.jsonl"
status=0
play || status=$?
[ "$status" -eq 2 ] ||
    { cat "$dir/webots.log"; fail "a replay with no rounds gave status $status"; }
grep -q "the replay has no rounds" "$dir/webots.log" ||
    { cat "$dir/webots.log"; fail "the director did not say why it stopped"; }
echo "PASS: the director played $rounds rounds in Webots, every pose and marker as the" \
    "replay says ($effects ability and $sensed reading markers), and again following the" \
    "replay as it was written ($reads reads); it recorded an animation and a movie of it"
