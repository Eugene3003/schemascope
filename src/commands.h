#ifndef SCHEMASCOPE_COMMANDS_H
#define SCHEMASCOPE_COMMANDS_H

#include "migrate.h"
#include "schema.h"
#include "util.h"

/* Each prints its result and returns the exit code of the program. */
int cmd_show(const Schema *s, int json);
int cmd_diff(const Schema *before, const Schema *after,
             const Instructions *told, int json);
typedef struct {
    int json;
    const char *const *ignore; /* "rule" or "table:rule" */
    int nignore;
} LintOptions;

int cmd_lint(const Schema *s, const LintOptions *options);
/* `database` is the open database that `before` was read from. */
int cmd_check(sqlite3 *database, const Schema *before, const Schema *after,
              const Instructions *told, int json);
typedef struct {
    int allow_data_loss;
    int no_backup;
    const char *backup; /* NULL: a name made from the database and the time */
} ApplyOptions;

/* Migrate the database file at `path`. */
int cmd_apply(const char *path, const Schema *after, const Instructions *told,
              const ApplyOptions *options);

/* The schema as a script that makes it again. Writes to `path`, or to
 * standard output when it is NULL. */
int cmd_export(const Schema *s, const char *path);

/* Writes to `path`, or to standard output when it is NULL. */
int cmd_migrate(const Schema *before, const Schema *after,
                const Instructions *told, const char *path);

/* One difference inside a table. */
typedef struct {
    char sign;        /* '+' added, '-' removed, '~' changed */
    const char *kind; /* "column", "constraint", "index", "options", ... */
    char *name;       /* NULL for what has none */
    char *before, *after;
} Delta;

typedef struct {
    Delta *list;
    int count;
} Deltas;

/* Add to `out` what differs between two definitions of a table, indexes
 * aside. Nothing is added when they say the same. */
void table_definition_changes(const Table *a, const Table *b, Deltas *out);
void deltas_free(Deltas *d);

/* Is there a foreign key that SQLite would call a "mismatch"? */
int schema_has_key_mismatch(const Schema *s);

#endif
