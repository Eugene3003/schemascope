#ifndef SCHEMASCOPE_COMMANDS_H
#define SCHEMASCOPE_COMMANDS_H

#include "schema.h"
#include "util.h"

/* Each prints its result and returns the exit code of the program. */
int cmd_show(const Schema *s);
int cmd_diff(const Schema *before, const Schema *after);
int cmd_lint(const Schema *s);
/* Writes to `path`, or to standard output when it is NULL. */
int cmd_migrate(const Schema *before, const Schema *after, const char *path);

/* Add to `out` what differs between two definitions of a table, indexes
 * aside. Nothing is added when they say the same. */
void table_definition_changes(const Table *a, const Table *b, Str *out);

/* Is there a foreign key that SQLite would call a "mismatch"? */
int schema_has_key_mismatch(const Schema *s);

#endif
