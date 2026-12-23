/* Working out how to turn one schema into another. */
#ifndef SCHEMASCOPE_MIGRATE_H
#define SCHEMASCOPE_MIGRATE_H

#include "rename.h"
#include "schema.h"
#include "util.h"

/* What a table of the new schema needs, in the order the statements do it. */
typedef enum { KEEP, REBUILD, ADD_COLUMNS, CREATE, BY_HAND } Change;

/* What goes before and after the statements of a plan. */
#define PLAN_BEGIN "PRAGMA foreign_keys=OFF;\nBEGIN IMMEDIATE;\n"
#define PLAN_END "COMMIT;\n"

typedef struct {
    Str sql;          /* the statements and comments of one transaction */
    Str prelude;      /* the part of them that renames, empty without renames */
    char **warnings;  /* what is lost or altered */
    int nwarnings;
    char **hints;     /* what looks renamed and was not said to be */
    int nhints;
    Change *changes;  /* one for each table of the new schema */
    int nothing;      /* the two say the same */
    int by_hand;      /* something is left for a person to do */
    int unchecked;    /* SQLite cannot check the new foreign keys */

    /* The schema the statements after the prelude start from: the one given,
     * or with renames `bare`, which has no views and triggers left. */
    const Schema *old;
    Schema renamed, bare;
} Plan;

/* Returns 0, or -1 after saying why no SQL can be written. The plan must stay
 * where it is, and `before` and `after` must outlive it. */
int plan_make(const Schema *before, const Schema *after,
              const Renames *renames, Plan *plan);
void plan_free(Plan *plan);

/* A column that gets its values from the old table when that is rebuilt. */
typedef struct {
    const char *name;   /* in the new table */
    const char *source; /* in the old one */
    const Column *into; /* NULL: the name is "_rowid_", the row id itself */
    const Column *from; /* NULL: the source is "_rowid_" */
} CopyColumn;

/* The columns copied from a to b. Returns how many; the caller frees the list. */
int copy_columns(const Table *a, const Table *b, CopyColumn **list);

/* May SQLite alter the values it moves from column x of a to column y of b? */
int converts_values(const Table *a, const Column *x, const Table *b,
                    const Column *y);

#endif
