# Roadmap

**The goal:** keep a SQLite database in step with a `schema.sql` file, safely,
with one tool. You edit the file; schemascope shows what changes, says whether
your data fits, and updates the database with a backup behind it.

## Towards 1.0

- [x] 0.1 `show`, `diff` and `lint`
- [x] 0.2 `migrate`: write the SQL that updates a database
- [x] 0.3 `check`: will my data fit, and which rows do not?
- [x] 0.4 renames, so data follows a renamed table or column
- [x] 0.5 `apply`: back up, migrate and verify in one step
- [ ] 0.6 `--set`: values for new and converted columns
- [ ] 0.7 `export`, JSON output and more `lint` rules
- [ ] 0.8 random tests and fuzzing in CI, macOS
- [ ] 1.0 ready-made programs to download

## After 1.0

A C library that an application calls at start-up to bring its own database up
to date with the schema built into it.
