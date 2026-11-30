#!/usr/bin/env bash
#
# End-to-end tests for the mygit CLI.
#
# Usage: tests/test_mygit.sh /path/to/mygit
#
# The tests also cross-check blob and tree hashes against real Git when it is
# installed. That is the strongest signal that the object format is correct.

set -uo pipefail

BIN="${1:-}"
if [[ -z "$BIN" ]]; then
    echo "usage: $0 <path-to-mygit>" >&2
    exit 2
fi
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
cd "$WORK"

PASS=0
FAIL=0

pass() { PASS=$((PASS + 1)); printf 'ok   %s\n' "$1"; }
fail() { FAIL=$((FAIL + 1)); printf 'FAIL %s\n' "$1" >&2; }

check_eq() { # name expected actual
    if [[ "$2" == "$3" ]]; then
        pass "$1"
    else
        fail "$1: expected [$2], got [$3]"
    fi
}

check_contains() { # name haystack needle
    if [[ "$2" == *"$3"* ]]; then
        pass "$1"
    else
        fail "$1: '$3' not found in output: $2"
    fi
}

run() { "$BIN" "$@"; }

# --- init -------------------------------------------------------------------
init_out="$(run init 2>&1)"
check_contains "init message" "$init_out" "Initialized empty MyGit repository"
[[ -d .mygit/objects ]] && pass "objects directory exists" || fail "objects directory exists"
[[ -f .mygit/HEAD ]] && pass "HEAD exists" || fail "HEAD exists"

# --- config -----------------------------------------------------------------
run config user.name "Test User"
run config user.email "test@example.com"
check_eq "config --get" "Test User" "$(run config --get user.name)"

# --- add, object format, cat-file ------------------------------------------
printf 'hello\n' > hello.txt
run add hello.txt > /dev/null

blob_hash="$(run hash-object hello.txt)"
check_eq "blob object exists" "yes" "$([[ -f ".mygit/objects/${blob_hash:0:2}/${blob_hash:2}" ]] && echo yes || echo no)"
check_eq "cat-file -t" "blob" "$(run cat-file -t "$blob_hash")"
check_eq "cat-file -p" "hello" "$(run cat-file -p "$blob_hash" | tr -d '\n')"
check_eq "cat-file -s" "6" "$(run cat-file -s "$blob_hash")"

printf '' > empty.txt
check_eq "empty blob hash" "e69de29bb2d1d6434b8b29ae775ad8c2e48c5391" \
    "$(run hash-object empty.txt)"
rm -f empty.txt

if command -v git > /dev/null 2>&1; then
    check_eq "blob hash matches git hash-object" \
        "$(git hash-object hello.txt)" "$blob_hash"
fi

# --- status before the first commit ----------------------------------------
status_out="$(run status)"
check_contains "status shows branch" "$status_out" "On branch main"
check_contains "status shows new file" "$status_out" "new file:   hello.txt"

# --- first commit -----------------------------------------------------------
commit_out="$(run commit -m "first commit")"
check_contains "commit output" "$commit_out" "first commit"
check_eq "clean status after commit" \
    "nothing to commit, working tree clean" "$(run status | tail -n 1)"

log_out="$(run log)"
check_contains "log shows message" "$log_out" "first commit"
check_contains "log shows author" "$log_out" "Author: Test User <test@example.com>"

commit_hash="$(printf '%s\n' "$log_out" | awk '/^commit /{print $2; exit}')"
our_tree="$(run cat-file -p "$commit_hash" | awk '/^tree /{print $2; exit}')"

if command -v git > /dev/null 2>&1; then
    shadow="$(mktemp -d)"
    cp hello.txt "$shadow/"
    git -C "$shadow" init -q
    git -C "$shadow" add hello.txt
    git_tree="$(git -C "$shadow" write-tree)"
    rm -rf "$shadow"
    check_eq "tree hash matches git write-tree" "$git_tree" "$our_tree"
fi

# --- modify, diff, status ---------------------------------------------------
printf 'hello\nworld\n' > hello.txt
check_contains "status shows modification" "$(run status)" "modified:   hello.txt"

diff_out="$(run diff)"
check_contains "diff keeps context line" "$diff_out" " hello"
check_contains "diff adds new line" "$diff_out" "+world"

printf 'scratch\n' > scratch.txt
diff_out="$(run diff)"
if [[ "$diff_out" == *"scratch.txt"* ]]; then
    fail "diff ignores untracked files"
else
    pass "diff ignores untracked files"
fi
rm -f scratch.txt

printf 'hi\nworld\n' > hello.txt
diff_out="$(run diff)"
check_contains "diff removes old line" "$diff_out" "-hello"
check_contains "diff adds replacement line" "$diff_out" "+hi"

run add hello.txt > /dev/null
cached_out="$(run diff --cached)"
check_contains "cached diff removes old line" "$cached_out" "-hello"
check_contains "cached diff adds new line" "$cached_out" "+world"
check_contains "status shows staged change" "$(run status)" "modified:   hello.txt"

run commit -m "second commit" > /dev/null
check_eq "log has two commits" "2" "$(run log | grep -c '^commit ')"

# --- nested directories -----------------------------------------------------
mkdir -p src
printf 'int main() {}\n' > src/main.cpp
run add src > /dev/null
run commit -m "add src" > /dev/null

if command -v git > /dev/null 2>&1; then
    shadow="$(mktemp -d)"
    cp hello.txt "$shadow/"
    cp -R src "$shadow/"
    git -C "$shadow" init -q
    git -C "$shadow" add hello.txt src
    git_tree="$(git -C "$shadow" write-tree)"
    rm -rf "$shadow"

    head_commit="$(run log | awk '/^commit /{print $2; exit}')"
    our_tree="$(run cat-file -p "$head_commit" | awk '/^tree /{print $2; exit}')"
    check_eq "nested tree hash matches git write-tree" "$git_tree" "$our_tree"

    tree_out="$(run cat-file -p "$our_tree")"
    check_contains "tree lists file" "$tree_out" "hello.txt"
    check_contains "tree lists directory" "$tree_out" "040000 tree"
fi

# --- abbreviated hashes -----------------------------------------------------
check_eq "cat-file accepts short hash" "blob" "$(run cat-file -t "${blob_hash:0:7}")"

# --- untracked files and empty commits -------------------------------------
printf 'scratch\n' > untracked.txt
check_contains "status shows untracked file" "$(run status)" "untracked.txt"

empty_out="$(run commit -m "empty" 2>&1)"
check_contains "empty commit reports nothing to commit" "$empty_out" "nothing to commit"

# --- error handling ---------------------------------------------------------
if run add missing-file.txt > /dev/null 2>&1; then
    fail "adding a missing file should fail"
else
    pass "adding a missing file fails"
fi

# --- real Git can read MyGit objects ---------------------------------------
if command -v git > /dev/null 2>&1; then
    compat="$(mktemp -d)"
    git -C "$compat" init -q
    mkdir -p "$compat/.git/objects"
    cp -R .mygit/objects/. "$compat/.git/objects/"

    head_commit="$(run log | awk '/^commit /{print $2; exit}')"
    check_eq "real git can read a MyGit commit" "commit" \
        "$(git -C "$compat" cat-file -t "$head_commit")"
    check_contains "real git can read a MyGit tree" \
        "$(git -C "$compat" cat-file -p "$head_commit^{tree}")" "hello.txt"

    rm -rf "$compat"
fi

# --- summary ----------------------------------------------------------------
echo
echo "passed: $PASS, failed: $FAIL"
[[ "$FAIL" -eq 0 ]]
