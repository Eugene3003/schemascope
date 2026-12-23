# schemascope

Keep a SQLite database in step with its schema. You edit `schema.sql`;
schemascope shows what changed, says whether your data fits, and updates the
database with a backup behind it. A small command-line tool written in C.

```sh
schemascope check app.db schema.sql    # will it work?
schemascope apply app.db schema.sql    # do it
```

```
schemascope show <schema>            list tables, columns, keys and indexes
schemascope diff <old> <new>         what changed from old to new
schemascope lint <schema>            find common design mistakes
schemascope export <schema>          write it as an SQL script
schemascope check <database> <new>   will its data fit that schema?
schemascope migrate <old> <new>      write the SQL that turns old into new
schemascope apply <database> <new>   back the database up and migrate it
```

`<schema>`, `<old>` and `<new>` are database files or SQL scripts.
[ROADMAP.md](ROADMAP.md) says where this is going.

## Download

Each release on the
[Releases page](https://github.com/Eugene3003/schemascope/releases) has a
program for Linux, macOS and Windows that needs nothing installed. To build it
yourself, see [Build](#build).

A schema can be a database file **or** an SQL script. So you can compare the
`schema.sql` in your repository with the database that is really running.
`show`, `diff`, `lint` and `check` take `--json` for other programs to read.

## export

Start a `schema.sql` from a database you already have:

```sh
schemascope export app.db -o schema.sql
```

The definitions are copied as the database has them: tables with their
indexes, then views and triggers. Use `-o` rather than `>` in Windows
PowerShell, where `>` writes UTF-16.

## diff

`+` added, `-` removed, `~` changed.

```console
$ schemascope diff schema.sql app.db
~ table posts
    ~ column title: TEXT NOT NULL -> TEXT NOT NULL CHECK (title <> '')
    ~ index posts_by_user: (user_id) -> (user_id, title)
    ~ index posts_titled: definition changed
- table sessions
+ table tags
~ table users
    ~ column email: TEXT -> TEXT NOT NULL UNIQUE
    - column nickname TEXT
    + column created_at TEXT DEFAULT CURRENT_TIMESTAMP
~ view titles (definition changed)
+ trigger posts_trim
```

Layout, comments, letter case and quoting do not count as changes.

## check

Will the data fit? `check` rehearses the migration on a temporary copy of the
database and tells you, without touching the database itself.

```console
$ schemascope check app.db schema.sql
deleted: column users.nickname, values in 4 rows
posts: 1 of 3 rows does not fit
  CHECK constraint failed: title <> ''
    id 5
users: 3 of 5 rows do not fit
  NOT NULL constraint failed: users.email
    id 11, id 13
  UNIQUE constraint failed: users.email
    id 12
the migration would stop and change nothing
```

It names every row in the way at once, not only the first. It also reports
values that a new column type would alter (`'007' -> 7`) and foreign keys that
would end up pointing nowhere. The copy is made in a temporary file, so it needs
about as much free space as the database.

## apply

Does the whole thing: locks the database against other writers, rehearses the
migration on a copy, backs the database up, migrates it and checks the result.

```console
$ schemascope apply app.db schema.sql
deleted: column users.nickname, values in 4 rows
nothing was changed: add --allow-data-loss to go ahead

$ schemascope apply app.db schema.sql --allow-data-loss
deleted: column users.nickname, values in 4 rows
backup: app.db.backup-20261223-182319
done: app.db matches the new schema
```

- Anything that would delete data, or alter it as a new column type does, needs
  `--allow-data-loss`.
- The backup goes next to the database, or where `--backup <file>` says.
  `--no-backup` leaves it out. No existing file is overwritten.
- If it cannot finish, the database is as it was.

## Filling columns

A new `NOT NULL` column needs a value, and a changed one may need converting.
`--set table.column=expression` gives it, from the columns of the old row:

```sh
schemascope apply app.db schema.sql --allow-data-loss \
    --set "people.full_name=first || ' ' || last" \
    --set "orders.cents=CAST(round(total * 100) AS INTEGER)"
```

The table and column are named as the new schema has them; the expression reads
the old ones, under their new names if renamed. A subquery sees every table as
it was. Aggregates are refused, since they would fold the rows into one.
`check` and `migrate` take `--set` too.

## migrate

The same migration as a script, to read, keep or run elsewhere. Writes the SQL that brings a database up to date with a schema and keeps its
rows. It only writes: nothing changes until you run the file yourself.

```console
$ schemascope migrate app.db schema.sql -o migrate.sql
schemascope: warning: table sessions and all its rows are deleted
schemascope: warning: column users.nickname and its data are deleted
$ cp app.db app.db.backup
$ sqlite3 -bail app.db ".read migrate.sql"
```

Read the file before you run it, above all the `-- WARNING` lines.

- New columns at the end are added with `ALTER TABLE`. For other changes the
  table is built again under a temporary name, filled and swapped in, following
  [SQLite's procedure](https://sqlite.org/lang_altertable.html).
- It is one transaction. If the data does not fit the new schema (a NULL in a
  column that became `NOT NULL`, a duplicate under a new `UNIQUE`, a newly
  broken foreign key), it stops and changes nothing. Rows are never skipped or
  replaced, even where the schema says `ON CONFLICT IGNORE` or `REPLACE`.
- Row ids and `AUTOINCREMENT` counters are kept.
- Run it with the `sqlite3` shell as shown. Do not paste it at an `sqlite3`
  prompt, which carries on after an error.
- Without `-o` the SQL goes to standard output. In PowerShell use `-o`, because
  redirecting there can change the encoding and the line ends.

### Renames

From two schemas alone, a renamed column looks like one removed and one added,
and its data would be deleted. Say what was renamed:

```sh
schemascope migrate app.db schema.sql -o migrate.sql \
    --rename users=accounts --rename users.nickname=display_name
```

A table is `old=new` and a column `table.old=new`. `diff` and `check` take the
same options. SQLite renames them, so views, triggers and foreign keys that
mention the old name follow. When something looks renamed and you did not say
so, `migrate` and `check` suggest the option.

What it cannot do:

- A changed virtual table (FTS5 and the like) is only reported, and the exit
  code is 1.
- Rows that the new script inserts are ignored: it is the schema that is read.

## lint

SQLite accepts all of these without a word when you create the tables.

```console
$ schemascope lint app.db
log: no primary key [no-primary-key]
log.level: no column type [no-column-type]
orders(user_id): no index for this foreign key, so deleting from users scans all of orders [unindexed-key]
orders(coupon): coupons(code) is not a primary key or UNIQUE, so SQLite reports "foreign key mismatch" [key-mismatch]
orders(shop_id): refers to missing table shops [missing-table]
users: index users_email is not needed, a UNIQUE constraint already covers it [redundant-index]
6 problems
```

| Rule | What it finds |
|------|---------------|
| `no-primary-key` | a table without one |
| `nullable-primary-key` | a primary key that accepts NULL, as SQLite's do unless they say `NOT NULL` |
| `no-column-type` | a column declared without a type |
| `missing-table`, `missing-column` | a foreign key that points at nothing |
| `key-mismatch` | a foreign key SQLite cannot use |
| `key-type` | a text column that refers to a number, or the reverse |
| `key-action` | `ON DELETE SET NULL` on a `NOT NULL` column, and the like |
| `unindexed-key` | a foreign key that no index covers |
| `redundant-index` | an index that another one already covers |
| `quoted-string` | `"text"` in double quotes, which SQLite takes for a name first |

`--ignore rule` leaves a rule out, and `--ignore table:rule` leaves it out for
one table.

## show

```console
$ schemascope show app.db
table authors
  id    INTEGER  primary key
  name  TEXT     not null
  born  INTEGER
  unique (name)

table books (without rowid)
  author_id  INTEGER  primary key #1, not null
  title      TEXT     primary key #2, not null
  price      INTEGER  default 0
  label      TEXT     generated
  foreign key (author_id) -> authors(id) on delete cascade
  index books_by_length (<expression>)
  index books_by_price (price desc) partial
  index books_by_title (title collate NOCASE)
...
```

## Exit codes

| Code | Meaning |
|------|---------|
| 0 | nothing to report, the data fits (`check`), the script was written, or the database was migrated |
| 1 | differences (`diff`), problems (`lint`), data that does not fit, permission needed (`apply`), or something left to you |
| 2 | wrong usage, or a file could not be read or written |

A CI job can run `schemascope diff schema.sql app.db` and fail when the
database has drifted from the script.

## Files you do not trust

- Database files are opened read-only, except the one `apply` migrates.
- SQL scripts run in a database that exists only in memory. `ATTACH` and
  `VACUUM INTO` are blocked, so a script cannot create or change files. It can
  still use a lot of time or memory.
- Control characters in names are replaced, so a name cannot send escape codes
  to your terminal.
- `migrate` and `export` copy definitions into a script that you will run. They
  write none if a definition holds control characters or more than one
  statement, which a database edited by hand can. They never overwrite a file.

## Build

Needs SQLite 3.37 or newer.

Linux and macOS (macOS needs nothing installed beyond the command line tools):

```sh
sudo apt install build-essential libsqlite3-dev sqlite3    # Debian, Ubuntu
make
make test
make random
make fuzz     # needs clang with libFuzzer
```

Windows, with [MSYS2](https://www.msys2.org/) (UCRT64 shell):

```sh
pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-sqlite3
```

Then run `.\build.bat` in the project folder. To test, run
`sh tests/run.sh ./schemascope.exe` in Git Bash or MSYS2, and
`python tests/random_migrations.py ./schemascope.exe` for the random cases.

The Windows program is linked statically, so `schemascope.exe` runs on its own.

## Limits

- A renamed table or column shows as one removed and one added, unless you say
  so with `--rename`.
- `lint` skips virtual tables.

## Source

| File | What it does |
|------|--------------|
| `src/schema.c` | reads a database or script into structs |
| `src/sql.c` | splits and compares SQL text |
| `src/run.c` | opens databases safely, copies them, runs statements |
| `src/rename.c` | reads `--rename` and applies it to the old schema |
| `src/fill.c` | reads `--set` and checks its expressions |
| `src/json.c` | writes the `--json` output |
| `src/show.c`, `diff.c`, `lint.c`, `export.c`, `check.c`, `migrate.c`, `apply.c` | one command each |
| `tests/run.sh` | fixed cases |
| `tests/random_migrations.py` | random schemas with rows, migrated and verified |
| `tests/fuzz/` | odd SQL for everything that reads it |

## License

MIT
