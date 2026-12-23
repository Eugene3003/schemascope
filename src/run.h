/* Opening databases safely and running statements on them. */
#ifndef SCHEMASCOPE_RUN_H
#define SCHEMASCOPE_RUN_H

#include <sqlite3.h>

/* What we open is untrusted: no editing of SQLite's internal tables, no
 * functions run from inside the schema unless SQLite marks them harmless, and
 * no ATTACH or VACUUM INTO, so that SQL cannot create or change other files. */
void db_harden(sqlite3 *db);

/* An empty database that is gone when closed, or NULL after saying why. It
 * stays in memory while small and moves to a temporary file when not. */
sqlite3 *db_temporary(void);

/* How long to wait for another program to let go of a database. */
#define BUSY_WAIT_MS 5000

/* Make `into` a copy of `from`. Returns 0, or -1 after saying why. */
int db_copy(sqlite3 *into, sqlite3 *from);

/* Run statements one at a time. At the first that fails it stops, returns -1
 * and gives the statement and the message, both for the caller to free. */
int db_run(sqlite3 *db, const char *script, char **statement, char **error);

#endif
