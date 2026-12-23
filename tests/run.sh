#!/bin/sh
# Usage: sh tests/run.sh path/to/schemascope
bin=$1
[ -x "$bin" ] || { echo "usage: sh tests/run.sh path/to/schemascope" >&2; exit 2; }
bin=$(cd "$(dirname "$bin")" && pwd)/$(basename "$bin")
cd "$(dirname "$0")" || exit 2
tests=$PWD
tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT
failed=0

fail() {
    echo "FAIL: $*"
    failed=$((failed + 1))
}

# run <expected exit code> <arguments...>    the output goes to $tmp/out
run() {
    want=$1
    shift
    "$bin" "$@" > "$tmp/raw" 2>&1
    got=$?
    tr -d '\r' < "$tmp/raw" > "$tmp/out"
    [ "$got" -eq "$want" ] || {
        fail "exit code $got, expected $want: $*"
        cat "$tmp/out"
    }
}
same_as() { diff -u "$tests/$1" "$tmp/out" || fail "output differs from $1"; }
contains() { grep -qF -- "$1" "$tmp/out" || fail "missing from output: $1"; }

# the commands
run 0 show features.sql
same_as expected/show.txt
run 1 diff old.sql new.sql
same_as expected/diff.txt
run 0 diff same_a.sql same_b.sql
contains "no differences"
run 1 lint problems.sql
same_as expected/lint.txt
run 0 lint clean.sql
contains "no problems found"

# command line
run 0 --help
run 0 --version
contains "schemascope "
run 2
run 2 frobnicate x.db
run 2 diff old.sql
run 2 show missing.db
contains "missing.db"

cd "$tmp" || exit 2

# scripts: errors name their line
printf 'CREATE TABLE t(x);\nCREATE TABLE t(y);\n' > twice.sql
run 2 show twice.sql
contains "twice.sql:2: table t already exists"

# scripts: byte order mark, no final semicolon, output of sqlite3 .schema
printf '\357\273\277CREATE TABLE bom(id INTEGER PRIMARY KEY)' > bom.sql
run 0 show bom.sql
contains "table bom"
printf 'CREATE TABLE a(id INTEGER PRIMARY KEY AUTOINCREMENT);\nCREATE TABLE sqlite_sequence(name,seq);\n' > seq.sql
run 0 show seq.sql
contains "table a"

# a script must not be able to create files
echo "ATTACH 'attached.db' AS other; CREATE TABLE other.t(x);" > attach.sql
run 2 show attach.sql
contains "not allowed in a script"
[ ! -e attached.db ] || fail "a script created a file with ATTACH"
echo "CREATE TABLE t(x); VACUUM INTO 'copy.db';" > vacuum.sql
run 0 show vacuum.sql
[ ! -e copy.db ] || fail "a script created a file with VACUUM INTO"

# names cannot send escape codes to the terminal
printf 'CREATE TABLE "bad\033[2Jname"(id INTEGER PRIMARY KEY);\n' > escape.sql
run 0 show escape.sql
contains "table bad?[2Jname"

# a file that is not SQL
printf 'PK\003\004\000\000junk' > junk.bin
run 2 show junk.bin
contains "not a SQLite database or SQL script"

# real database files
if command -v sqlite3 > /dev/null; then
    sqlite3 new.db < "$tests/new.sql"
    cp new.db before.db
    run 0 diff "$tests/new.sql" new.db
    run 1 diff "$tests/old.sql" new.db
    run 0 show new.db
    run 0 lint new.db
    cmp -s new.db before.db || fail "the database file was changed"

    sqlite3 features.db < "$tests/features.sql"
    run 0 show features.db
    same_as expected/show.txt

    # what `.schema` exports must load again and match
    sqlite3 features.db .schema > exported.sql
    run 0 diff exported.sql features.db

    cp features.db "caf$(printf '\303\251').db"
    run 0 show "caf$(printf '\303\251').db"

    sqlite3 wal.db "PRAGMA journal_mode=WAL; CREATE TABLE w(id INTEGER PRIMARY KEY);" > /dev/null
    run 0 show wal.db
    contains "table w"

    # a virtual table whose module this SQLite does not have
    printf '%s\n' ".dbconfig defensive off" "PRAGMA writable_schema=ON;" \
        "INSERT INTO sqlite_schema VALUES('table','ghost','ghost',0,'CREATE VIRTUAL TABLE ghost USING nosuchmodule(a)');" |
        sqlite3 ghost.db > /dev/null
    run 0 show ghost.db
    contains "columns unknown"
    run 0 lint ghost.db
else
    echo "no sqlite3 command: database file tests skipped"
fi

cd "$tests" || exit 2
if [ "$failed" -eq 0 ]; then
    echo "all tests passed"
else
    echo "$failed test(s) failed"
    exit 1
fi
