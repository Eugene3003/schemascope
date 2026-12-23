/* --set table.column=expression: the value a column gets as rows are copied,
 * for a new column that needs one or a value that has to be converted. */
#ifndef SCHEMASCOPE_FILL_H
#define SCHEMASCOPE_FILL_H

#include "schema.h"
#include "util.h"

typedef struct {
    const char *table, *column; /* as the new schema writes them */
    const char *expression;     /* over the columns of the old row */
} Fill;

typedef struct {
    Fill *list; /* the strings belong to the new schema and the arguments */
    int count;
} Fills;

/* Read the arguments and check each expression against the old table it reads.
 * `before` is the old schema, renamed. Returns 0, or -1 after saying why. */
int fills_parse(Fills *f, const char *const *specs, int count,
                const Schema *before, const Schema *after);
void fills_free(Fills *f);

/* The expression for a column, or NULL. */
const char *fill_for(const Fills *f, const char *table, const char *column);
/* Does any column of the table have one? */
int fills_in(const Fills *f, const char *table);

#endif
