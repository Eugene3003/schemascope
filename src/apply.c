/* apply: check, back up, migrate, and look at the result. */
#include "check.h"
#include "commands.h"
#include "run.h"
#include "util.h"

#include <time.h>

static sqlite3 *open_database(const char *path, int flags)
{
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(path, &db, flags, NULL) != SQLITE_OK) {
        fprintf(stderr, "schemascope: %s: %s\n", path, sqlite3_errmsg(db));
        sqlite3_close(db);
        return NULL;
    }
    db_harden(db);
    sqlite3_busy_timeout(db, BUSY_WAIT_MS);
    return db;
}

/* Run statements, saying why when one fails. */
static int run(sqlite3 *db, const char *path, const char *sql)
{
    char *statement = NULL, *error = NULL;
    if (db_run(db, sql, &statement, &error) == 0)
        return 0;
    fprintf(stderr, "schemascope: %s: %s\n", path, error);
    free(statement);
    free(error);
    return -1;
}

static int file_exists(const char *path)
{
    FILE *f = fopen_utf8(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

/* <database>.backup-YYYYMMDD-HHMMSS, with a number added if that is taken. */
static char *backup_name(const char *path)
{
    char stamp[32] = "now";
    time_t now = time(NULL);
    const struct tm *local = localtime(&now);
    if (local)
        strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", local);
    for (int i = 1;; i++) {
        Str name = {0};
        str_addf(&name, "%s.backup-%s", path, stamp);
        if (i > 1)
            str_addf(&name, "-%d", i);
        if (i == 100 || !file_exists(name.data))
            return str_take(&name);
        free(name.data);
    }
}

/* Copy the database into a file that does not exist yet. */
static int back_up(sqlite3 *from, const char *to)
{
    if (file_exists(to)) {
        fprintf(stderr, "schemascope: %s already exists\n", to);
        return -1;
    }
    sqlite3 *db = NULL;
    int result = -1;
    if (sqlite3_open(to, &db) != SQLITE_OK)
        fprintf(stderr, "schemascope: %s: %s\n", to, sqlite3_errmsg(db));
    else
        result = db_copy(db, from);
    if (sqlite3_close(db) != SQLITE_OK)
        result = -1;
    if (result != 0)
        remove_utf8(to);
    return result;
}

int cmd_apply(const char *path, const Schema *after,
              const char *const *specs, int nspecs,
              const ApplyOptions *options)
{
    int database = schema_file_is_database(path);
    if (database < 0)
        return 2;
    if (!database) {
        fprintf(stderr, "schemascope: %s: apply needs a database file, and "
                        "this is not one\n", path);
        return 2;
    }
    sqlite3 *writer = open_database(path, SQLITE_OPEN_READWRITE);
    if (!writer)
        return 2;

    sqlite3 *reader = NULL;
    Schema before = {0}, now = {0};
    Renames renames = {0}, none = {0};
    Plan plan = {0}, left = {0};
    Rehearsal rehearsal;
    char *backup = NULL;
    int code = 2;

    /* The write lock first: from here nobody else changes the database, so
     * what is checked is what gets migrated. */
    if (run(writer, path, PLAN_BEGIN) != 0 ||
        schema_read(writer, path, &before) != 0 ||
        renames_parse(&renames, specs, nspecs, &before, after) != 0 ||
        plan_make(&before, after, &renames, &plan) != 0)
        goto done;
    if (plan.nothing) {
        puts("nothing to change");
        code = 0;
        goto done;
    }

    reader = open_database(path, SQLITE_OPEN_READONLY);
    if (!reader ||
        rehearse(reader, after, &renames, &plan, &rehearsal) != 0)
        goto done;
    if (!rehearsal.fits || (rehearsal.loses && !options->allow_data_loss)) {
        puts(rehearsal.fits
                 ? "nothing was changed: add --allow-data-loss to go ahead"
                 : "nothing was changed");
        code = 1;
        goto done;
    }
    if (!options->no_backup) {
        backup = options->backup ? xstrdup(options->backup)
                                 : backup_name(path);
        if (back_up(reader, backup) != 0)
            goto done;
    }
    sqlite3_close(reader); /* COMMIT needs the database to itself */
    reader = NULL;

    if (run(writer, path, plan.sql.data) != 0) {
        puts("nothing was changed");
        if (backup)
            remove_utf8(backup);
        goto done;
    }
    if (run(writer, path, PLAN_END) != 0) {
        if (backup)
            printf("the change was not committed; a backup is in %s\n",
                   backup);
        goto done;
    }
    if (backup)
        printf("backup: %s\n", backup);

    /* Look at what is there now. */
    if (schema_read(writer, path, &now) != 0 ||
        plan_make(&now, after, &none, &left) != 0)
        goto done;
    code = 1;
    if (plan.by_hand) {
        puts("done, except for the virtual table left for you to migrate");
    } else if (!left.nothing) {
        puts("done, but the database still differs from the schema: compare "
             "them with diff");
    } else {
        printf("done: %s matches the new schema\n", path);
        code = 0;
    }

done:
    sqlite3_close(reader);
    sqlite3_close(writer); /* rolls back what was not committed */
    plan_free(&plan);
    plan_free(&left);
    renames_free(&renames);
    schema_free(&before);
    schema_free(&now);
    free(backup);
    return code;
}
