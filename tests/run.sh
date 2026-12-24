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

# a sqlite3 shell of your choosing: some systems have one without full-text
# search first in the PATH
if [ -n "${SQLITE3:-}" ]; then
    sqlite3() { "$SQLITE3" "$@"; }
fi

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
run 1 lint rules.sql
same_as expected/rules.txt
run 1 lint rules.sql --ignore quoted-string --ignore items:key-type
contains "5 problems, 4 ignored"
run 2 lint rules.sql --ignore no-such-rule
contains "there is no rule no-such-rule"

# export: the statements, tables first
run 0 export features.sql
contains "CREATE TABLE authors"
contains "CREATE TRIGGER authors_gone"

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

    # ---- migrate: change databases that hold rows, then look at them ----

    # apply <database> <new schema> [options]: write the SQL, run it, compare
    apply() {
        apply_db=$1 apply_new=$2
        shift 2
        rm -f step.sql
        run 0 migrate "$apply_db" "$apply_new" -o step.sql "$@"
        sqlite3 "$apply_db" ".read step.sql" > apply.log 2>&1 || {
            fail "migrating $apply_db to $apply_new"
            cat apply.log
        }
        run 0 diff "$apply_db" "$apply_new"
    }
    # is <database> <query> <expected answer>
    is() {
        got=$(sqlite3 "$1" "$2" | tr -d '\r')
        [ "$got" = "$3" ] || fail "$2 gave '$got', expected '$3'"
    }

    sqlite3 m.db < "$tests/old.sql"
    sqlite3 m.db <<'SQL'
INSERT INTO users VALUES (7, 'ana@example.com', 'ana'), (9, 'luis@example.com', NULL);
INSERT INTO posts VALUES (3, 7, 'hola'), (4, 9, 'adios');
SQL
    cp m.db start.db
    apply m.db "$tests/new.sql"
    contains "no differences"
    is m.db "SELECT group_concat(id || email, ' ') FROM users" "7ana@example.com 9luis@example.com"
    is m.db "SELECT count(*) FROM posts" 2
    apply m.db "$tests/old.sql"
    is m.db "SELECT count(*) FROM posts" 2
    run 0 migrate m.db "$tests/old.sql"
    contains "nothing to change"

    # without -o the SQL goes to standard output
    run 0 migrate start.db "$tests/new.sql"
    contains "BEGIN IMMEDIATE;"
    contains "warning: column users.nickname and its data are deleted"

    # a migration that cannot finish must change nothing
    sqlite3 start.db "UPDATE users SET email = NULL WHERE id = 9"
    cp start.db kept.db
    rm -f step.sql
    run 0 migrate start.db "$tests/new.sql" -o step.sql
    sqlite3 start.db ".read step.sql" > apply.log 2>&1 && fail "a NULL in a NOT NULL column went through"
    sqlite3 start.db < step.sql > apply.log 2>&1 && fail "same, read from standard input"
    run 0 diff kept.db start.db
    is start.db "SELECT count(*) || nickname FROM users WHERE id = 7" 1ana

    # a byte order mark (PowerShell and some editors add one) must not switch
    # off stopping at the first error
    { printf '\357\273\277'; cat step.sql; } > marked.sql
    sqlite3 start.db ".read marked.sql" > apply.log 2>&1
    sqlite3 start.db < marked.sql > apply.log 2>&1
    run 0 diff kept.db start.db
    is start.db "SELECT count(*) || nickname FROM users WHERE id = 7" 1ana

    # nor may it break a foreign key
    echo "CREATE TABLE p(id INTEGER PRIMARY KEY); CREATE TABLE c(id INTEGER PRIMARY KEY, p INT);" > fk_old.sql
    echo "CREATE TABLE p(id INTEGER PRIMARY KEY); CREATE TABLE c(id INTEGER PRIMARY KEY, p INT REFERENCES p);" > fk_new.sql
    sqlite3 fk.db < fk_old.sql
    sqlite3 fk.db "INSERT INTO c VALUES (1, 999)"
    rm -f step.sql
    run 0 migrate fk.db fk_new.sql -o step.sql
    sqlite3 fk.db ".read step.sql" > apply.log 2>&1 && fail "a broken foreign key went through"
    run 0 diff fk_old.sql fk.db

    # new columns at the end are added in place, without rebuilding
    echo "CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, CHECK (name <> '')); CREATE VIEW v AS SELECT name FROM t;" > add_old.sql
    echo "CREATE TABLE t(id INTEGER PRIMARY KEY, name TEXT, score INT NOT NULL DEFAULT 0, up INT REFERENCES t, shout TEXT AS (upper(name)), CHECK (name <> '')); CREATE VIEW v AS SELECT name FROM t;" > add_new.sql
    sqlite3 add.db < add_old.sql
    sqlite3 add.db "INSERT INTO t VALUES (1, 'ana')"
    apply add.db add_new.sql
    grep -q "ADD COLUMN" step.sql || fail "expected ADD COLUMN"
    grep -qE "schemascope_new|DROP VIEW" step.sql && fail "rebuilt a table to add a column"
    is add.db "SELECT shout || score FROM t" ANA0

    # row ids and AUTOINCREMENT counters survive a rebuild
    echo "CREATE TABLE notes(body TEXT); CREATE TABLE tickets(id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT);" > keep_old.sql
    echo "CREATE TABLE notes(body TEXT NOT NULL); CREATE TABLE tickets(id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT NOT NULL);" > keep_new.sql
    sqlite3 keep.db < keep_old.sql
    sqlite3 keep.db <<'SQL'
INSERT INTO notes VALUES ('a'), ('b'), ('c');
DELETE FROM notes WHERE body = 'a';
INSERT INTO tickets(title) VALUES ('x'), ('y'), ('z');
DELETE FROM tickets WHERE id = 3;
SQL
    apply keep.db keep_new.sql
    is keep.db "SELECT group_concat(rowid) FROM notes" "2,3"
    is keep.db "INSERT INTO tickets(title) VALUES ('w'); SELECT max(id) FROM tickets" 4

    # quotes, spaces and brackets in names; semicolons inside strings
    cat > odd_old.sql <<'SQL'
CREATE TABLE "my ""table""" ("first name" TEXT, [x y] INT);
CREATE INDEX "an index" ON "my ""table""" ("first name");
SQL
    cat > odd_new.sql <<'SQL'
CREATE TABLE "my ""table""" ("first name" TEXT NOT NULL, [x y] INT, `e)f` TEXT DEFAULT 'a; -- b');
CREATE INDEX "an index" ON "my ""table""" ("first name", [x y]);
SQL
    sqlite3 odd.db < odd_old.sql
    echo "INSERT INTO \"my \"\"table\"\"\" VALUES ('n', 1);" | sqlite3 odd.db
    apply odd.db odd_new.sql
    echo 'SELECT [e)f] FROM "my ""table""";' | sqlite3 odd.db | grep -qF "a; -- b" || fail "row or default lost"

    # WITHOUT ROWID, STRICT, generated columns, full-text search, views on views
    sqlite3 f.db < "$tests/features.sql"
    sqlite3 f.db <<'SQL'
INSERT INTO authors(id, name, born) VALUES (1, 'Gabriela', 1889);
INSERT INTO books(author_id, title, price) VALUES (1, 'Lagar', 15), (1, 'Tala', 30);
INSERT INTO settings VALUES ('author:1', 'x');
INSERT INTO notes(body) VALUES ('hola');
SQL
    apply f.db "$tests/features2.sql"
    is f.db "SELECT group_concat(label) FROM books" "lagar,tala"
    is f.db "SELECT title FROM cheapest" Lagar
    is f.db "SELECT count(*) FROM notes WHERE notes MATCH 'hola'" 1
    is f.db "DELETE FROM authors; SELECT count(*) FROM settings" 0
    apply f.db "$tests/features.sql"
    is f.db "SELECT count(*) FROM books" 2

    # between two schemas with nothing in common
    apply f.db "$tests/new.sql"

    # refused <database> <new schema>: the script must fail and change nothing
    refused() {
        cp "$1" untouched.db
        rm -f step.sql
        run 0 migrate "$1" "$2" -o step.sql
        sqlite3 "$1" ".read step.sql" > apply.log 2>&1 &&
            fail "migrating $1 to $2 should have stopped"
        run 0 diff untouched.db "$1"
    }

    # a table that says ON CONFLICT REPLACE or IGNORE must not eat rows
    for rule in REPLACE IGNORE; do
        rm -f dup.db
        sqlite3 dup.db "CREATE TABLE t(x TEXT); INSERT INTO t VALUES ('a'), ('a')"
        echo "CREATE TABLE t(x TEXT UNIQUE ON CONFLICT $rule);" > dup.sql
        refused dup.db dup.sql
        is dup.db "SELECT count(*) FROM t" 2
    done

    # rows that already break a foreign key do not block other changes
    sqlite3 orphan.db "CREATE TABLE p(id INTEGER PRIMARY KEY); CREATE TABLE c(p REFERENCES p, n TEXT); INSERT INTO c VALUES (999, 'x')"
    echo "CREATE TABLE p(id INTEGER PRIMARY KEY); CREATE TABLE c(p REFERENCES p, n TEXT NOT NULL);" > orphan.sql
    apply orphan.db orphan.sql
    is orphan.db "SELECT p || n FROM c" 999x

    # SQLite cannot check a mismatched key: the migration still has to work
    echo "CREATE TABLE p(a); CREATE TABLE c(a REFERENCES p(a));" > loose.sql
    echo "CREATE TABLE p(a PRIMARY KEY); CREATE TABLE c(a REFERENCES p(a));" > tight.sql
    sqlite3 mm.db < loose.sql
    sqlite3 mm.db "INSERT INTO p VALUES (1); INSERT INTO c VALUES (1)"
    apply mm.db tight.sql
    apply mm.db loose.sql
    grep -q "foreign keys are not checked" step.sql || fail "no word about the unchecked keys"
    is mm.db "SELECT count(*) FROM c" 1

    # a key that only SQLite's own rules call a mismatch
    echo "CREATE TABLE p(a, b, PRIMARY KEY (a, b, b)); CREATE TABLE c(x, y, FOREIGN KEY (x, y) REFERENCES p);" > twice_pk.sql
    sqlite3 twice.db "CREATE TABLE unrelated(z)"
    apply twice.db twice_pk.sql
    grep -q "foreign keys are not checked" step.sql || fail "no word about the unchecked keys"

    # changes that alter what is stored are announced
    echo "CREATE TABLE t(code TEXT, total INTEGER);" > type_old.sql
    echo "CREATE TABLE t(code INTEGER, total INTEGER AS (1));" > type_new.sql
    run 0 migrate type_old.sql type_new.sql
    contains "the type of t.code changes to INTEGER"
    contains "column t.total becomes generated"

    # a column added while a view that others read is being replaced
    echo "CREATE TABLE t(a); CREATE VIEW one AS SELECT a FROM t; CREATE VIEW two AS SELECT * FROM one;" > view_old.sql
    echo "CREATE TABLE t(a, b); CREATE VIEW one AS SELECT a, b FROM t; CREATE VIEW two AS SELECT * FROM one;" > view_new.sql
    sqlite3 view.db < view_old.sql
    sqlite3 view.db "INSERT INTO t VALUES ('x')"
    apply view.db view_new.sql
    is view.db "SELECT * FROM two" "x|"

    # what it cannot migrate, it says, and the exit code shows
    echo "CREATE VIRTUAL TABLE s USING fts5(a); CREATE TABLE t(x);" > virtual_old.sql
    echo "CREATE VIRTUAL TABLE s USING fts5(a, b); CREATE TABLE t(x);" > virtual_new.sql
    run 1 migrate virtual_old.sql virtual_new.sql
    contains "virtual table s changed and is NOT migrated"

    # it never overwrites a file
    run 2 migrate "$tests/old.sql" "$tests/new.sql" -o start.db
    contains "already exists"
    run 0 diff kept.db start.db
    # A database edited by hand must not smuggle commands into the script.
    # Newer SQLite refuses to read such a file at all; with an older one, which
    # reads it, schemascope has to refuse to write.
    sqlite3 evil.db "CREATE TABLE t(a); CREATE VIEW v AS SELECT a FROM t"
    edit="PRAGMA writable_schema=ON; UPDATE sqlite_master
        SET sql = sql || ';' || char(10) || '.shell echo no' WHERE name = 'v'"
    sqlite3 -unsafe-testing evil.db "$edit" > apply.log 2>&1 ||
        sqlite3 evil.db "$edit" > apply.log 2>&1
    grep -q "shell echo no" evil.db || fail "the tampered database was not made"
    run 2 migrate "$tests/old.sql" evil.db
    grep -q "^\.shell" "$tmp/out" && fail "a hidden command reached the script"
    grep -qE "more than one statement|malformed database schema" "$tmp/out" ||
        fail "the tampered database was refused for another reason"

    # but semicolons inside a trigger, a string or a comment are one statement
    cat > semi.sql <<'SQL'
CREATE TABLE t(a DEFAULT 'x;
.y', b /* ; */);
CREATE TRIGGER g AFTER INSERT ON t BEGIN
    SELECT CASE WHEN 1 THEN 2 END; -- ;
    SELECT 'end;';
END;
SQL
    sqlite3 semi.db "CREATE TABLE u(x)"
    apply semi.db semi.sql

    # names with control codes are refused, before any file is made
    rm -f never.sql
    run 2 migrate escape.sql "$tests/old.sql" -o never.sql
    contains "control characters"
    [ -e never.sql ] && fail "a refused migration left a file behind"
    printf 'CREATE TABLE "a\tb"(x);\n' > tab.sql
    run 2 migrate tab.sql "$tests/old.sql"
    contains "control characters"

    # ---- check: will the data fit? ----
    sqlite3 c.db < "$tests/old.sql"
    sqlite3 c.db <<'SQL'
INSERT INTO users VALUES (7, 'ana@example.com', 'ana'), (9, 'luis@example.com', NULL);
INSERT INTO posts VALUES (3, 7, 'hola'), (4, 9, 'adios');
SQL
    cp c.db checked.db
    run 0 check c.db "$tests/new.sql"
    contains "deleted: column users.nickname, values in 1 row"
    contains "every row fits"
    run 0 check c.db "$tests/old.sql"
    contains "nothing to change"
    cmp -s c.db checked.db || fail "check changed the database"

    # it names the rows that are in the way, all of them at once
    sqlite3 c.db "INSERT INTO users VALUES (11, NULL, 'x'), (12, 'ana@example.com', 'y'); INSERT INTO posts VALUES (5, 7, '')"
    cp c.db checked.db
    run 1 check c.db "$tests/new.sql"
    contains "users: 2 of 4 rows do not fit"
    contains "NOT NULL constraint failed: users.email"
    contains "id 11"
    contains "UNIQUE constraint failed: users.email"
    contains "id 12"
    contains "posts: 1 of 3 rows does not fit"
    contains "CHECK constraint failed"
    contains "would stop and change nothing"
    cmp -s c.db checked.db || fail "check changed the database"

    # a new unique index over a table that stays as it is
    echo "CREATE TABLE t(a, b);" > u_old.sql
    echo "CREATE TABLE t(a, b); CREATE UNIQUE INDEX one_a ON t(a) WHERE b;" > u_new.sql
    sqlite3 u.db < u_old.sql
    sqlite3 u.db "INSERT INTO t VALUES ('x', 1), ('x', 0), ('x', 1)"
    run 1 check u.db u_new.sql
    contains "t: 1 of 3 rows does not fit"
    contains "rowid 3"

    # values that a new type alters, and rows without a row id
    cat > v_old.sql <<'SQL'
CREATE TABLE c(id INTEGER PRIMARY KEY, p INT, code TEXT);
CREATE TABLE p(id INTEGER PRIMARY KEY);
CREATE TABLE pairs(a TEXT, b INT, v TEXT, PRIMARY KEY (a, b)) WITHOUT ROWID;
SQL
    cat > v_new.sql <<'SQL'
CREATE TABLE c(id INTEGER PRIMARY KEY, p INT REFERENCES p, code INTEGER);
CREATE TABLE p(id INTEGER PRIMARY KEY);
CREATE TABLE pairs(a TEXT, b INT, v INTEGER, PRIMARY KEY (a, b)) WITHOUT ROWID;
SQL
    sqlite3 v.db < v_old.sql
    sqlite3 v.db "INSERT INTO p VALUES (1); INSERT INTO c VALUES (10, 1, '007'), (11, 1, 'abc'), (12, 1, '5'); INSERT INTO pairs VALUES ('x', 1, '1.50')"
    run 0 check v.db v_new.sql
    contains "changed: c.code becomes INTEGER, altering 2 values, such as id 10: '007' -> 7"
    contains "such as (a 'x', b 1): '1.50' -> 1.5"
    apply v.db v_new.sql
    is v.db "SELECT group_concat(code, ' ') FROM c" "7 abc 5"

    # keys that the migration would break
    sqlite3 keys.db < v_old.sql
    sqlite3 keys.db "INSERT INTO c VALUES (13, 999, '1'), (14, 998, '2')"
    run 1 check keys.db v_new.sql
    contains "c: 2 rows would point at a row of p that is not there"
    contains "id 13, id 14"

    # ---- renames: the data follows the new name ----
    sqlite3 r.db <<'SQL'
CREATE TABLE users(id INTEGER PRIMARY KEY, nickname TEXT NOT NULL CHECK (nickname <> ''));
CREATE TABLE posts(id INTEGER PRIMARY KEY, user_id INT REFERENCES users, title TEXT);
CREATE INDEX by_user ON posts(user_id);
CREATE VIEW names AS SELECT nickname FROM users;
CREATE TRIGGER t AFTER DELETE ON users BEGIN DELETE FROM posts WHERE user_id = old.id; END;
INSERT INTO users VALUES (1, 'ana');
INSERT INTO posts VALUES (5, 1, 'hola');
SQL
    cat > r_new.sql <<'SQL'
CREATE TABLE cliente(id INTEGER PRIMARY KEY, alias TEXT NOT NULL CHECK (alias <> ''));
CREATE TABLE posts(id INTEGER PRIMARY KEY, user_id INT REFERENCES cliente, title TEXT NOT NULL);
CREATE INDEX by_user ON posts(user_id);
CREATE VIEW names AS SELECT alias FROM cliente;
CREATE TRIGGER t AFTER DELETE ON cliente BEGIN DELETE FROM posts WHERE user_id = old.id; END;
SQL
    set -- --rename users=cliente --rename users.nickname=alias
    cp r.db checked.db
    run 1 diff r.db r_new.sql "$@"
    contains "> table users -> cliente"
    contains "> column users.nickname -> alias"
    run 0 check r.db r_new.sql "$@"
    contains "every row fits"
    cmp -s r.db checked.db || fail "check changed the database"
    apply r.db r_new.sql "$@"
    is r.db "SELECT id || alias FROM cliente" 1ana
    is r.db "SELECT title FROM posts" hola
    is r.db "SELECT * FROM names" ana
    is r.db "DELETE FROM cliente; SELECT count(*) FROM posts" 0

    # a rename of one column only, by the new table name, is enough on its own
    echo "CREATE TABLE t(a TEXT, b INT);" > h_old.sql
    echo "CREATE TABLE t(z TEXT, b INT);" > h_new.sql
    sqlite3 h.db < h_old.sql
    sqlite3 h.db "INSERT INTO t VALUES ('x', 1)"
    run 0 migrate h.db h_new.sql
    contains "column t.a and its data are deleted"
    contains "hint: if t.a was renamed, add --rename t.a=z to keep its data"
    run 0 check h.db h_new.sql
    contains "hint: if t.a was renamed"
    apply h.db h_new.sql --rename t.a=z
    grep -q "RENAME COLUMN" step.sql || fail "expected a rename"
    grep -qE "schemascope_new|WARNING" step.sql && fail "rebuilt or warned for a rename"
    is h.db "SELECT z || b FROM t" x1
    echo "CREATE TABLE u(z TEXT, b INT);" > h_table.sql
    run 0 migrate h.db h_table.sql
    contains "add --rename t=u to keep its rows"

    # renames that do not match the schemas are refused
    run 2 check r.db r_new.sql --rename nothing=cliente
    contains "the old schema has no table or column nothing"
    run 2 diff h.db h_table.sql --rename t=missing
    contains "the new schema has no table missing"
    run 2 migrate h.db h_table.sql --rename t.z
    contains "expected old=new"
    run 2 lint h.db --rename t=u

    # ---- apply: back up and migrate in one step ----
    sqlite3 a.db < "$tests/old.sql"
    sqlite3 a.db "INSERT INTO users VALUES (7, 'ana@example.com', 'ana'); INSERT INTO posts VALUES (3, 7, 'hola')"
    cp a.db a.start
    run 1 apply a.db "$tests/new.sql"
    contains "deleted: column users.nickname, values in 1 row"
    contains "add --allow-data-loss to go ahead"
    cmp -s a.db a.start || fail "apply deleted data without permission"
    set -- a.db.backup-*
    [ ! -e "$1" ] || fail "apply left a backup though it changed nothing"
    run 0 apply a.db "$tests/new.sql" --allow-data-loss --backup saved.db
    contains "backup: saved.db"
    contains "done: a.db matches the new schema"
    run 0 diff a.db "$tests/new.sql"
    run 0 diff saved.db "$tests/old.sql"
    is saved.db "SELECT nickname FROM users" ana
    run 0 apply a.db "$tests/new.sql"
    contains "nothing to change"

    # the backup is named after the database, and no file is overwritten
    run 0 apply a.db "$tests/old.sql" --allow-data-loss
    contains "backup: a.db.backup-"
    set -- a.db.backup-*
    [ -e "$1" ] || fail "no backup"
    cp a.db a.start
    run 2 apply a.db "$tests/new.sql" --allow-data-loss --backup saved.db
    contains "saved.db already exists"
    cmp -s a.db a.start || fail "apply went ahead without its backup"
    rm -f a.db.backup-*
    run 0 apply a.db "$tests/new.sql" --allow-data-loss --no-backup
    set -- a.db.backup-*
    [ ! -e "$1" ] || fail "--no-backup made a backup"

    # nothing is lost here, so no permission is needed; in WAL mode too
    sqlite3 w.db "PRAGMA journal_mode=WAL; CREATE TABLE t(a); INSERT INTO t VALUES ('5'), ('6')" > /dev/null
    echo "CREATE TABLE t(a TEXT NOT NULL, b INT DEFAULT 2);" > w_new.sql
    run 0 apply w.db w_new.sql --no-backup
    is w.db "SELECT group_concat(a || b) FROM t" 52,62
    # but values that a new type alters need it
    echo "CREATE TABLE t(a INTEGER NOT NULL, b INT DEFAULT 2);" > w_int.sql
    run 1 apply w.db w_int.sql --no-backup
    contains "changed: t.a becomes INTEGER"
    contains "add --allow-data-loss"

    # data that does not fit, and renames
    cp c.db c.start
    run 1 apply c.db "$tests/new.sql" --allow-data-loss
    contains "users: 2 of 4 rows do not fit"
    contains "nothing was changed"
    cmp -s c.db c.start || fail "apply changed a database whose data does not fit"
    run 0 apply h.db h_table.sql --rename t=u --no-backup
    is h.db "SELECT z || b FROM u" x1

    # not a database, a missing one is not made, and options that clash
    run 2 apply "$tests/old.sql" "$tests/new.sql"
    contains "apply needs a database file"
    run 2 apply nope.db "$tests/new.sql"
    [ ! -e nope.db ] || fail "apply made a database"
    run 2 apply a.db "$tests/new.sql" --backup x.db --no-backup
    run 2 check a.db "$tests/new.sql" --allow-data-loss

    # ---- --set: values for new and converted columns ----
    cat > s_setup.sql <<'SQL'
CREATE TABLE cities(id INTEGER PRIMARY KEY, name TEXT);
CREATE TABLE people(id INTEGER PRIMARY KEY, first TEXT, last TEXT, city_id INT, price REAL);
INSERT INTO cities VALUES (1, 'Lima'), (2, 'Quito');
INSERT INTO people VALUES (1, 'Ana', 'Ruiz', 2, 12.5), (2, 'Luis', 'Paz', 1, 0.1);
SQL
    echo "CREATE TABLE cities(id INTEGER PRIMARY KEY, name TEXT); CREATE TABLE people(id INTEGER PRIMARY KEY, full_name TEXT NOT NULL, city TEXT NOT NULL, price INTEGER);" > s_new.sql
    sqlite3 s.db < s_setup.sql
    run 1 check s.db s_new.sql
    contains "give people.full_name a value with --set people.full_name=EXPRESSION"
    set -- --set "people.full_name=first || ' ' || last" \
        --set "people.city=(SELECT name FROM cities WHERE cities.id = people.city_id)" \
        --set "people.price=CAST(round(price * 100) AS INTEGER) -- cents"
    run 0 check s.db s_new.sql "$@"
    contains "set: people.city in 2 rows"
    contains "every row fits"
    apply s.db s_new.sql "$@"
    is s.db "SELECT group_concat(full_name || city || price, ' ') FROM people" "Ana RuizQuito1250 Luis PazLima10"
    # with nothing else to change, it updates the values
    run 0 apply s.db s_new.sql --set "people.city=upper(city)" --no-backup
    is s.db "SELECT group_concat(city) FROM people" "QUITO,LIMA"

    # an expression may look things up in a table that goes away
    sqlite3 s2.db < s_setup.sql
    echo "CREATE TABLE people(id INTEGER PRIMARY KEY, city TEXT);" > s2_new.sql
    apply s2.db s2_new.sql --set "people.city=(SELECT name FROM cities WHERE cities.id = city_id)"
    is s2.db "SELECT group_concat(city) FROM people" "Quito,Lima"

    # and each table sees the others as they were, in any order
    sqlite3 x.db "CREATE TABLE a(id INTEGER PRIMARY KEY, x); CREATE TABLE b(id INTEGER PRIMARY KEY, y); INSERT INTO a VALUES (1, 'left'); INSERT INTO b VALUES (1, 'right')"
    echo "CREATE TABLE a(id INTEGER PRIMARY KEY, x); CREATE TABLE b(id INTEGER PRIMARY KEY, y);" > x_new.sql
    apply x.db x_new.sql --set "a.x=(SELECT y FROM b WHERE b.id = a.id)" \
        --set "b.y=(SELECT x FROM a WHERE a.id = b.id)"
    is x.db "SELECT x || y FROM a, b" rightleft

    # expressions that could lose rows or run something else are refused
    run 2 check s.db s_new.sql --set "people.price=count(*)"
    contains "misuse of aggregate"
    run 2 check s.db s_new.sql --set "people.price=1) FROM people; DELETE FROM people; SELECT (1"
    contains "parentheses do not match"
    run 2 check s.db s_new.sql --set "people.price=1) UNION SELECT (2"
    run 2 check s.db s_new.sql --set "people.nothing=1"
    contains "the new schema has no such column"
    run 2 check s.db s_new.sql --set "people.price=nope"
    contains "no such column: nope"
    run 2 diff s.db s_new.sql --set "people.price=1"
    is s.db "SELECT count(*) FROM people" 2

    # ---- export: a schema.sql to start from ----
    run 0 export features.db -o exported1.sql
    run 0 diff features.db exported1.sql
    run 0 export exported1.sql -o exported2.sql
    cmp -s exported1.sql exported2.sql || fail "export of an export differs"
    run 2 export features.db -o exported1.sql
    contains "already exists"
    run 2 export evil.db
    grep -q "^\.shell" "$tmp/out" && fail "a hidden command reached the export"
    echo "CREATE TABLE t(a); CREATE VIEW v AS SELECT * FROM t; DROP TABLE t;" > broken.sql
    run 0 export broken.sql
    printf '\377\376C\0' > utf16.sql
    run 2 show utf16.sql
    contains "UTF-16"

    # ---- --json ----
    # json <path> <expected>: a value in what the last command printed
    json() {
        got=$(cd "$tmp" && sqlite3 :memory: \
            "SELECT json_extract(CAST(readfile('out') AS TEXT), '$1')" | tr -d '\r')
        [ "$got" = "$2" ] || fail "JSON $1 is '$got', expected '$2'"
    }
    run 0 show features.db --json
    json '$.tables[0].name' authors
    json '$.tables[0].columns[1].not_null' 1
    json '$.triggers[0].table' authors
    run 1 diff "$tests/old.sql" "$tests/new.sql" --json
    json '$.different' 1
    json '$.changes[0].kind' table
    json '$.changes[0].details[0].name' title
    run 0 diff "$tests/new.sql" "$tests/new.sql" --json
    json '$.different' 0
    run 1 lint "$tests/rules.sql" --json --ignore quoted-string
    json '$.problems[0].rule' nullable-primary-key
    json '$.ignored' 3
    run 1 check c.db "$tests/new.sql" --json
    json '$.fits' 0
    json '$.refused[0].table' posts
    json '$.refused[0].reasons[0].examples[0]' "id 5"
    json '$.refused[1].table' users
    json '$.refused[1].rows' 2
    sqlite3 json.db < s_setup.sql
    run 0 check json.db s_new.sql --json --set "people.full_name=first" \
        --set "people.city=coalesce(last, 'x')"
    json '$.fits' 1
    json '$.nothing_to_change' 0
    json '$.loses_data' 1
    json '$.deleted[0].column' first
    json '$.set[1].rows' 2
    run 1 check keys.db v_new.sql --json
    json '$.broken_keys[0].rows' 2
    json '$.broken_keys[0].parent' p

    # the database is read, never written, even when check fails or cannot run
    run 2 check missing.db u_new.sql
    run 2 check c.db "$tests/old.sql" extra
    [ ! -e missing.db ] || fail "check made a database"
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
