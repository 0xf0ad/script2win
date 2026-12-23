#!/bin/sh
# s2w from end to end (docs/competition.md): a tournament
# played twice, with different numbers of matches at once, gives the same
# files; one stopped part way through and resumed gives them too; links in the
# folder are replaced, not written through; and the standings come out the
# same when ranked again from results.jsonl.
# --balence reads the replays, and those of several folders together, such
# as the same maze with an ability switched off. The same --seed draws the
# same mazes, another --seed other ones, and an old folder, with consecutive
# seeds, still resumes. A single match writes its replay and page, and
# --viewer the viewer alone. Exits 77 (skipped) without QEMU or the example firmware.
#
#   s2w_test.sh S2W SOURCE-DIR QEMU BWRAP
set -eu

tool=$1
src=$2
qemu=$3
bwrap=$4

for elf in saboteur explorer wall_follower; do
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

dir=$(mktemp -d "${TMPDIR:-/tmp}/s2w-test-XXXXXX")
trap 'rm -rf "$dir"' EXIT

fail() {
    echo "FAIL: $*"
    exit 1
}

cat > "$dir/settings.toml" <<TOML
[simulation]
maximum_rounds = 300
[maze]
width = 9
height = 9
TOML
cat > "$dir/robots.txt" <<ROBOTS
# three of the examples
saboteur  $src/firmware/examples/saboteur/build/saboteur.elf
explorer  $src/firmware/examples/explorer/build/explorer.elf
wall      $src/firmware/examples/wall_follower/build/wall_follower.elf
ROBOTS

play() {
    out=$1
    shift
    "$tool" "$dir/robots.txt" --out "$dir/$out" --config "$dir/settings.toml" --allerretour 2 \
        --seed 4 $sandbox "$@" > "$dir/$out.log" 2>&1 || {
        cat "$dir/$out.log"
        fail "the tournament in $out did not finish"
    }
}

play a --jobs 1
[ "$(wc -l < "$dir/a/results.jsonl")" -eq 12 ] || fail "a has not 12 results"
[ "$(ls "$dir/a/matches" | grep -c '\.jsonl$')" -eq 12 ] || fail "a has not 12 replays"
[ "$(ls "$dir/a/matches" | grep -c '\.html$')" -eq 12 ] || fail "a has not 12 match pages"
grep -q '^    1  ' "$dir/a/standings.txt" || fail "a has no standings"
grep -q 'data-kind="tournament">{"format":"s2w-tournament"' "$dir/a/index.html" ||
    fail "a/index.html holds no tournament"
grep -q '^# The seeds were drawn with --seed 4\.$' "$dir/a/tournament.txt" ||
    fail "a/tournament.txt does not say where its seeds came from"

# Two different seeds, each match on its own: match 7 is the first on the second.
first=$(sed -n 's/^seed = //p' "$dir/a/tournament.txt" | sed -n 1p)
second=$(sed -n 's/^seed = //p' "$dir/a/tournament.txt" | sed -n 2p)
[ -n "$second" ] && [ "$first" != "$second" ] || fail "a has not two different seeds"
head -n 1 "$dir"/a/matches/0007-*.jsonl | grep -q "\"seed\":$second," ||
    fail "match 7 is not on seed $second"
grep -q "\"match\":7,\"seed\":$second," "$dir/a/results.jsonl" ||
    fail "results.jsonl has match 7 off seed $second"

play b --jobs 4
diff -r "$dir/a" "$dir/b" || fail "the same tournament came out different"

# Stopped after five matches, with the sixth line half written.
cp -r "$dir/a" "$dir/c"
head -n 5 "$dir/a/results.jsonl" > "$dir/c/results.jsonl"
sed -n 6p "$dir/a/results.jsonl" | cut -c 1-40 | tr -d '\n' >> "$dir/c/results.jsonl"
rm "$dir/c/standings.txt" "$dir/c/index.html" "$dir/c"/matches/0009-*
play c --jobs 2
grep -q '5 played already, 7 to play' "$dir/c.log" || fail "c did not resume after 5 matches"
diff -r "$dir/a" "$dir/c" || fail "the resumed tournament came out different"

# Links in the folder are replaced, and the files they lead to left as they were.
cp -r "$dir/a" "$dir/l"
echo mine > "$dir/mine"
head -n 11 "$dir/a/results.jsonl" > "$dir/moved"
printf 'half a line' >> "$dir/moved"
cp "$dir/moved" "$dir/moved-before"
ln -sf "$dir/moved" "$dir/l/results.jsonl"
for file in "$dir/l/standings.txt" "$dir/l/index.html" "$dir"/l/matches/0012-*; do
    ln -s "$dir/mine" "$file.part"
done
play l --jobs 2
grep -q '11 played already, 1 to play' "$dir/l.log" || fail "l did not resume after 11 matches"
[ "$(cat "$dir/mine")" = mine ] || fail "a file was written through a link"
cmp "$dir/moved-before" "$dir/moved" || fail "a linked results.jsonl was changed"
[ -z "$(find "$dir/l" -type l)" ] || fail "links are left: $(find "$dir/l" -type l)"
diff -r "$dir/a" "$dir/l" || fail "the tournament with links came out different"

# --out alone ranks again from results.jsonl; --balence reads every replay once.
cp "$dir/a/standings.txt" "$dir/standings.txt"
cp "$dir/a/index.html" "$dir/index.html"
"$tool" --out "$dir/a" --balence > "$dir/again.log" 2>&1 || {
    cat "$dir/again.log"
    fail "--out alone failed"
}
grep -q '12 played already, 0 to play' "$dir/again.log" || fail "--out alone played again"
cmp "$dir/standings.txt" "$dir/a/standings.txt" || fail "--out alone ranked differently"
cmp "$dir/index.html" "$dir/a/index.html" || fail "--out alone wrote another page"
grep -q '^Abilities: 12 matches\.$' "$dir/again.log" ||
    fail "--balence did not read 12 matches: $(grep '^Abilities' "$dir/again.log")"
grep -q '^24 robots. matches, in matches of 2 robots\.$' "$dir/again.log" ||
    fail "--balence did not read two robots a match"
grep -q '^ability ' "$dir/again.log" || fail "--balence printed no table"

# Other seeds are another tournament: refused, and a is left alone.
if "$tool" "$dir/robots.txt" --out "$dir/a" --config "$dir/settings.toml" --allerretour 3 \
    --seed 4 $sandbox > "$dir/d.log" 2>&1; then
    fail "a tournament with other seeds was added to a"
fi
grep -q 'holds a different tournament' "$dir/d.log" || fail "no reason given for refusing"
diff -r "$dir/a" "$dir/b" || fail "a refused tournament changed a"

# Another --seed draws other mazes; none draws from the time. Both are kept by the folder.
lone() {
    out=$1
    shift
    "$tool" "$dir/two.txt" --out "$dir/$out" --config "$dir/settings.toml" --allerretour 1 \
        $sandbox "$@" > "$dir/$out.log" 2>&1 || {
        cat "$dir/$out.log"
        fail "the tournament in $out did not finish"
    }
}
grep -v '^saboteur' "$dir/robots.txt" > "$dir/two.txt"
lone r1 --seed 5
lone r2
grep -q '^# The seeds were drawn with --seed [0-9][0-9]*\.$' "$dir/r2/tournament.txt" ||
    fail "r2 does not say which seed its mazes came from"
s1=$(sed -n 's/^seed = //p' "$dir/r1/tournament.txt")
s2=$(sed -n 's/^seed = //p' "$dir/r2/tournament.txt")
[ -n "$s1" ] && [ -n "$s2" ] && [ "$s1" != "$s2" ] || fail "r1 and r2 are on the same maze"
[ "$(grep -c "\"seed\":$s1," "$dir/r1/results.jsonl")" -eq 2 ] ||
    fail "r1 did not play seed $s1 twice"
cp -r "$dir/r1" "$dir/r1-before"
head -n 1 "$dir/r1-before/results.jsonl" > "$dir/r1/results.jsonl"
lone r1
grep -q '1 played already, 1 to play' "$dir/r1.log" || fail "r1 did not go on with its seed"
diff -r "$dir/r1-before" "$dir/r1" || fail "r1 came out different on its own seed"

# A folder from before seeds were drawn gives their number and the first one.
sed -i "s/^seed = $s1\$/seeds = 1\nfirst_seed = $s1/" "$dir/r1/tournament.txt"
grep -q "^first_seed = $s1\$" "$dir/r1/tournament.txt" || fail "r1 was not made an old folder"
lone r1
grep -q '2 played already, 0 to play' "$dir/r1.log" || fail "an old folder was not recognised"
cmp "$dir/r1-before/index.html" "$dir/r1/index.html" || fail "an old folder gave another page"

# With and without: the same maze with the jammer switched off, both read together.
{ cat "$dir/settings.toml"; printf '[jammer]\nenabled = false\n'; } > "$dir/jammer-off.toml"
"$tool" "$dir/two.txt" --out "$dir/r1-off" --config "$dir/jammer-off.toml" --allerretour 1 \
    --seed 5 $sandbox > "$dir/r1-off.log" 2>&1 || {
    cat "$dir/r1-off.log"
    fail "the tournament without the jammer did not finish"
}
[ "$(sed -n 's/^seed = //p' "$dir/r1-off/tournament.txt")" = "$s1" ] ||
    fail "the same --seed drew another maze"
"$tool" --out "$dir/r1" --out "$dir/r1-off" --out "$dir/r1" --balence > "$dir/both.log" 2>&1 || {
    cat "$dir/both.log"
    fail "--balence over three folders failed"
}
grep -q '^Abilities: 4 matches from 3 tournaments, and 2 read again and counted once\.$' \
    "$dir/both.log" ||
    fail "--balence did not read the folders together: $(grep '^Abilities' "$dir/both.log")"
grep -q '^jammer  *4  ' "$dir/both.log" ||
    fail "--balence did not count the matches with the jammer off"

# One match: its replay and its page, the same twice from the same seed.
single() {
    "$tool" --match --elf "$src/firmware/examples/saboteur/build/saboteur.elf" \
        --elf "$src/firmware/examples/explorer/build/explorer.elf" \
        --config "$dir/settings.toml" --seed 6 $sandbox "$@" > "$dir/match.log" 2>&1 || {
        cat "$dir/match.log"
        fail "the match did not finish"
    }
}
single --record "$dir/m.jsonl" --html "$dir/m.html"
grep -q '^seed 6, 9x9' "$dir/match.log" || fail "the match was not on seed 6"
grep -q '^{"end":' "$dir/m.jsonl" || fail "the match's replay has no end"
grep -q 'data-kind="replay">{"format":"s2w-replay"' "$dir/m.html" ||
    fail "the match's page holds no replay"
single --html "$dir/m2.html"
cmp "$dir/m.html" "$dir/m2.html" || fail "the same match gave another page"
"$tool" --viewer "$dir/viewer.html" > /dev/null || fail "--viewer failed"
grep -q 'id="s2w-data" data-kind="none"' "$dir/viewer.html" || fail "--viewer wrote no viewer"
echo "PASS s2w"
