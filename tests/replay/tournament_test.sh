#!/bin/sh
# s2w-tournament from end to end (docs/tournament.md): a tournament played
# twice, with different numbers of matches at once, gives the same files; one
# stopped part way through and resumed gives them too; and the standings come
# out the same when ranked again from results.jsonl. s2w-abilities reads the
# replays of both copies and counts each match once. Without --first-seed the
# seeds are random, and kept by the folder. Exits 77 (skipped) without QEMU or
# the example firmware.
#
#   tournament_test.sh S2W-TOURNAMENT SOURCE-DIR QEMU BWRAP S2W-ABILITIES
set -eu

tool=$1
src=$2
qemu=$3
bwrap=$4
abilities=$5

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

dir=$(mktemp -d "${TMPDIR:-/tmp}/s2w-tournament-test-XXXXXX")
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
    "$tool" "$dir/robots.txt" --out "$dir/$out" --config "$dir/settings.toml" --seeds 2 \
        --first-seed 4 $sandbox "$@" > "$dir/$out.log" 2>&1 || {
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

# Each match on its own seed: match 7 is the first on seed 5.
head -n 1 "$dir"/a/matches/0007-*.jsonl | grep -q '"seed":5,' || fail "match 7 is not on seed 5"
grep -q '"match":7,"seed":5,' "$dir/a/results.jsonl" || fail "results.jsonl has match 7 off seed 5"

play b --jobs 4
diff -r "$dir/a" "$dir/b" || fail "the same tournament came out different"

# The same matches twice over, and results.jsonl, which is no replay, left alone.
"$abilities" "$dir/a" "$dir/b" > "$dir/abilities.txt" 2>&1 || {
    cat "$dir/abilities.txt"
    fail "s2w-abilities failed"
}
grep -q '^12 matches, and 12 read again and counted once\.$' "$dir/abilities.txt" ||
    fail "s2w-abilities did not count each match once: $(head -n 1 "$dir/abilities.txt")"
grep -q '^24 robots. matches, in matches of 2 robots\.$' "$dir/abilities.txt" ||
    fail "s2w-abilities did not read two robots a match"

# Stopped after five matches, with the sixth line half written.
cp -r "$dir/a" "$dir/c"
head -n 5 "$dir/a/results.jsonl" > "$dir/c/results.jsonl"
sed -n 6p "$dir/a/results.jsonl" | cut -c 1-40 | tr -d '\n' >> "$dir/c/results.jsonl"
rm "$dir/c/standings.txt" "$dir/c/index.html" "$dir/c"/matches/0009-*
play c --jobs 2
grep -q '5 played already, 7 to play' "$dir/c.log" || fail "c did not resume after 5 matches"
diff -r "$dir/a" "$dir/c" || fail "the resumed tournament came out different"

cp "$dir/a/standings.txt" "$dir/standings.txt"
cp "$dir/a/index.html" "$dir/index.html"
"$tool" --standings "$dir/a" > /dev/null || fail "--standings failed"
cmp "$dir/standings.txt" "$dir/a/standings.txt" || fail "--standings ranked differently"
cmp "$dir/index.html" "$dir/a/index.html" || fail "--standings wrote another page"

# Other seeds are another tournament: refused, and a is left alone.
if "$tool" "$dir/robots.txt" --out "$dir/a" --config "$dir/settings.toml" --seeds 3 \
    --first-seed 4 $sandbox > "$dir/d.log" 2>&1; then
    fail "a tournament with other seeds was added to a"
fi
grep -q 'holds a different tournament' "$dir/d.log" || fail "no reason given for refusing"
diff -r "$dir/a" "$dir/b" || fail "a refused tournament changed a"

# A folder from before seeds were random gives their number and the first one.
sed -i -e '/^seed = 5$/d' -e 's/^seed = 4$/seeds = 2\nfirst_seed = 4/' "$dir/b/tournament.txt"
grep -q '^first_seed = 4$' "$dir/b/tournament.txt" || fail "b was not made an old folder"
play b
grep -q '12 played already, 0 to play' "$dir/b.log" || fail "an old folder was not recognised"
cmp "$dir/a/index.html" "$dir/b/index.html" || fail "an old folder gave another page"

# Without --first-seed: random seeds, different ones each time, kept by the folder.
random() {
    out=$1
    "$tool" "$dir/two.txt" --out "$dir/$out" --config "$dir/settings.toml" --seeds 2 \
        --no-verify $sandbox > "$dir/$out.log" 2>&1 || {
        cat "$dir/$out.log"
        fail "the tournament on random seeds in $out did not finish"
    }
}
grep -v '^saboteur' "$dir/robots.txt" > "$dir/two.txt"
random r1
random r2
cat "$dir/r1/tournament.txt" "$dir/r2/tournament.txt" | grep '^seed = ' > "$dir/seeds.txt"
[ "$(wc -l < "$dir/seeds.txt")" -eq 4 ] || fail "r1 and r2 have not two seeds each"
[ "$(sort -u "$dir/seeds.txt" | wc -l)" -eq 4 ] || fail "r1 and r2 share a seed"
for k in 1 2; do
    seed=$(sed -n "${k}s/^seed = //p" "$dir/seeds.txt")
    [ "$(grep -c "\"seed\":$seed," "$dir/r1/results.jsonl")" -eq 2 ] ||
        fail "r1 did not play seed $seed twice"
done
cp -r "$dir/r1" "$dir/r1-before"
head -n 1 "$dir/r1-before/results.jsonl" > "$dir/r1/results.jsonl"
random r1
grep -q '1 played already, 3 to play' "$dir/r1.log" || fail "r1 did not go on with its seeds"
diff -r "$dir/r1-before" "$dir/r1" || fail "r1 came out different on its own seeds"
echo "PASS tournament"
