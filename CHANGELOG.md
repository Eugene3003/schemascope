# Changes

## 1.0.0 (unreleased)

The first release with ready-made programs, for Linux (x86_64 and arm64),
macOS (both kinds of processor) and Windows.

`show`, `diff`, `lint`, `export`, `check`, `migrate` and `apply`: keep a SQLite
database in step with a `schema.sql` file, with `--rename` and `--set` for what
a comparison cannot know.

## 0.8.0

- A fuzz target, and macOS, in CI.

## 0.7.0

- `export` writes a schema as a script.
- `--json` for `show`, `diff`, `lint` and `check`.
- `lint` names its rules, takes `--ignore`, and finds nullable primary keys,
  keys whose types or actions cannot work, and strings in double quotes.

## 0.6.0

- `--set table.column=expression` for new and converted columns.

## 0.5.0

- `apply` backs a database up, migrates it and verifies the result.

## 0.4.0

- `check` says which rows stand in the way of a migration.
- `--rename` for renamed tables and columns.

## 0.2.0

- `migrate` writes the SQL that updates a database.

## 0.1.0

- `show`, `diff` and `lint`.
