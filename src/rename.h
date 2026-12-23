/* Tables and columns that the user says were renamed. Without this a new name
 * looks like one thing removed and another added. */
#ifndef SCHEMASCOPE_RENAME_H
#define SCHEMASCOPE_RENAME_H

#include "schema.h"
#include "util.h"

typedef struct {
    const char *table;  /* in the old schema */
    const char *column; /* NULL when the table itself is renamed */
    const char *to;     /* as the new schema writes it */
} Rename;

typedef struct {
    Rename *list; /* the names point into the two schemas */
    int count;
} Renames;

/* Read "table=new" and "table.column=new" and check them against both schemas.
 * Returns 0, or -1 after saying why. */
int renames_parse(Renames *r, const char *const *specs, int count,
                  const Schema *before, const Schema *after);
void renames_free(Renames *r);

/* The ALTER TABLE statements: columns first, while tables have their old
 * names. */
void renames_sql(const Renames *r, Str *out);

/* The old schema as it will be once renamed. Returns 0, or -1 after saying
 * why. The caller frees it. */
int renames_apply(const Renames *r, const Schema *before, Schema *out);

#endif
