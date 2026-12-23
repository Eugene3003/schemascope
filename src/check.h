/* Trying a plan on a copy of a database, for `check` and `apply`. */
#ifndef SCHEMASCOPE_CHECK_H
#define SCHEMASCOPE_CHECK_H

#include "json.h"
#include "migrate.h"

#include <sqlite3.h>

typedef struct {
    int fits;  /* the statements run through */
    int loses; /* data that is there would be deleted or altered */
} Rehearsal;

/* Run a plan on a copy of the database that `database` is open on, and print
 * what would be lost and what is in the way. Returns 0, or -1 on an error. */
int rehearse(sqlite3 *database, const Schema *after, const Plan *plan,
             Json *json, Rehearsal *result);

#endif
