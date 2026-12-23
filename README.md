# schemascope

See what is in a SQLite database, what changed between two of them, and what
looks wrong. A small command-line tool written in C.

```
schemascope show <schema>        list tables, columns, keys and indexes
schemascope diff <old> <new>     what changed from old to new
schemascope lint <schema>        find common design mistakes
```

`<schema>` is a database file **or** an SQL script. So you can compare the
`schema.sql` in your repository with the database that is really running.
To export a script from a database, use `sqlite3 app.db .schema > schema.sql`.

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

## lint

SQLite accepts all of these without a word when you create the tables.

```console
$ schemascope lint app.db
log: no primary key
log.level: no column type
orders(user_id): no index for this foreign key, so deleting from users scans all of orders
orders(coupon): coupons(code) is not a primary key or UNIQUE, so SQLite reports "foreign key mismatch"
orders(shop_id): refers to missing table shops
users: index users_email is not needed, a UNIQUE constraint already covers it
6 problems
```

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
| 0 | nothing to report |
| 1 | differences (`diff`) or problems (`lint`) |
| 2 | wrong usage, or a file could not be read |

A CI job can run `schemascope diff schema.sql app.db` and fail when the
database has drifted from the script.

## Files you do not trust

- Database files are opened read-only.
- SQL scripts run in a database that exists only in memory. `ATTACH` and
  `VACUUM INTO` are blocked, so a script cannot create or change files. It can
  still use a lot of time or memory.
- Control characters in names are replaced, so a name cannot send escape codes
  to your terminal.

## Build

Needs SQLite 3.37 or newer.

Linux:

```sh
sudo apt install build-essential libsqlite3-dev sqlite3
make
make test
```

Windows, with [MSYS2](https://www.msys2.org/) (UCRT64 shell):

```sh
pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-sqlite3
```

Then run `.\build.bat` in the project folder. To test, run
`sh tests/run.sh ./schemascope.exe` in Git Bash or MSYS2.

The Windows program is linked statically, so `schemascope.exe` runs on its own.

## Limits

- A renamed table or column shows as one removed and one added.
- It reports differences. It does not write migration SQL.
- `lint` skips virtual tables.

## Source

| File | What it does |
|------|--------------|
| `src/schema.c` | reads a database or script into structs |
| `src/sql.c` | splits and compares `CREATE TABLE` text |
| `src/show.c`, `diff.c`, `lint.c` | one command each |

## License

MIT
