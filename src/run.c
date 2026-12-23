#include "run.h"
#include "sql.h"
#include "util.h"

void db_harden(sqlite3 *db)
{
    sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, (int *)NULL);
    sqlite3_db_config(db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, (int *)NULL);
    sqlite3_limit(db, SQLITE_LIMIT_ATTACHED, 0);
}

sqlite3 *db_temporary(void)
{
    sqlite3 *db = NULL;
    if (sqlite3_open("", &db) != SQLITE_OK) {
        fprintf(stderr, "schemascope: %s\n", sqlite3_errmsg(db));
        sqlite3_close(db);
        return NULL;
    }
    db_harden(db);
    return db;
}

int db_copy(sqlite3 *into, sqlite3 *from)
{
    sqlite3_backup *backup = sqlite3_backup_init(into, "main", from, "main");
    if (!backup) {
        fprintf(stderr, "schemascope: cannot copy the database: %s\n",
                sqlite3_errmsg(into));
        return -1;
    }
    /* finish() does not report a lock that stopped the copy: step() does */
    int result = sqlite3_backup_step(backup, -1);
    int finished = sqlite3_backup_finish(backup);
    if (result == SQLITE_DONE && finished == SQLITE_OK)
        return 0;
    fprintf(stderr, "schemascope: cannot copy the database: %s\n",
            sqlite3_errstr(result == SQLITE_DONE ? finished : result));
    return -1;
}

int db_run(sqlite3 *db, const char *script, char **statement, char **error)
{
    char *text = xstrdup(script);
    int result = 0;
    for (char *p = text; *p && !result;) {
        size_t length = sql_statement_length(p);
        char next = p[length];
        p[length] = '\0';

        const char *start = sql_skip_blank(p);
        char *message = NULL;
        if (*start &&
            sqlite3_exec(db, start, NULL, NULL, &message) != SQLITE_OK) {
            *statement = xstrdup(start);
            *error = xstrclean(message ? message : "SQL error");
            result = -1;
        }
        sqlite3_free(message);

        p[length] = next;
        p += length;
    }
    free(text);
    return result;
}
