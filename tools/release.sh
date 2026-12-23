#!/bin/sh
# Build a program to give away, test it, and pack it into dist/. SQLite is
# compiled in from a pinned and checked download, so every copy behaves alike.
#
#   sh tools/release.sh <target name, such as linux-x86_64>
#
# CC, CFLAGS, LDFLAGS and PYTHON are honoured.
set -eu

sqlite_version=3550000
sqlite_year=2026
sqlite_sha3=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214

target=$1
cd "$(dirname "$0")/.."
python=${PYTHON:-python3}
cc=${CC:-cc}
cflags=${CFLAGS:--O2}
work=build-release
mkdir -p "$work" dist

zip=$work/sqlite-amalgamation-$sqlite_version.zip
[ -f "$zip" ] || curl -sSfL --retry 3 -o "$zip" \
    "https://sqlite.org/$sqlite_year/sqlite-amalgamation-$sqlite_version.zip"
got=$($python -c 'import hashlib, sys
print(hashlib.sha3_256(open(sys.argv[1], "rb").read()).hexdigest())' "$zip" |
    tr -d '\r')
if [ "$got" != "$sqlite_sha3" ]; then
    echo "the SQLite download has the wrong checksum: $got" >&2
    exit 1
fi
unzip -oq "$zip" -d "$work"
sqlite=$work/sqlite-amalgamation-$sqlite_version

options="-DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION
    -DSQLITE_ENABLE_FTS3 -DSQLITE_ENABLE_FTS4 -DSQLITE_ENABLE_FTS5
    -DSQLITE_ENABLE_RTREE -DSQLITE_ENABLE_GEOPOLY
    -DSQLITE_ENABLE_MATH_FUNCTIONS"
libs=
program=schemascope
case $(uname -s) in
Linux*) libs=-lm ;;
MINGW* | MSYS*) libs=-lshell32 program=schemascope.exe ;;
esac

# shellcheck disable=SC2086
$cc $cflags $options -c "$sqlite/sqlite3.c" -o "$work/sqlite3.o"
# shellcheck disable=SC2086
$cc -std=c11 $cflags -Wall -Wextra -I"$sqlite" ${LDFLAGS:-} \
    -o "$program" src/*.c "$work/sqlite3.o" $libs

sh tests/run.sh "./$program"
"./$program" --version

version=$(sed -n 's/^#define VERSION "\(.*\)"/\1/p' src/main.c)
name=schemascope-$version-$target
rm -rf "dist/$name"
mkdir "dist/$name"
cp "$program" LICENSE README.md CHANGELOG.md "dist/$name"
cd dist
case $program in
*.exe) zip -qr "$name.zip" "$name" ;;
*) tar -czf "$name.tar.gz" "$name" ;;
esac
rm -rf "$name"
ls -l
