/* export: the schema of a database as a script that makes it again, to start a
 * schema.sql from. The definitions are copied as the database has them. */
#include "commands.h"
#include "run.h"
#include "sql.h"
#include "util.h"

static void write_script(const Schema *s, Str *out)
{
    const Table **tables = schema_tables_in_order(s);
    for (int i = 0; i < s->ntables; i++) {
        const Table *t = tables[i];
        if (out->len)
            str_add(out, "\n");
        sql_add_statement(out, t->sql);
        for (int j = 0; j < t->nindexes; j++)
            if (t->indexes[j].sql) /* the others come with their table */
                sql_add_statement(out, t->indexes[j].sql);
    }
    free(tables);

    const Object *lists[] = {s->views, s->triggers};
    const int counts[] = {s->nviews, s->ntriggers};
    for (int k = 0; k < 2; k++) {
        const Object **objects = schema_objects_in_order(lists[k], counts[k]);
        for (int i = 0; i < counts[k]; i++) {
            if (out->len)
                str_add(out, "\n");
            sql_add_statement(out, objects[i]->sql);
        }
        free(objects);
    }
}

/* A script that does not run is still worth having, but it has to be said. */
static void try_script(const char *script)
{
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) == SQLITE_OK) {
        db_harden(db);
        char *statement = NULL, *error = NULL;
        if (db_run(db, script, &statement, &error) != 0) {
            char *why = xstrclean(error);
            fprintf(stderr, "schemascope: warning: this script does not run as "
                            "it is: %s\n", why);
            free(why);
        }
        free(statement);
        free(error);
    }
    sqlite3_close(db);
}

int cmd_export(const Schema *s, const char *path)
{
    if (!schema_is_safe_to_write(s)) {
        fputs("schemascope: a definition holds control characters or more than "
              "one statement, so no SQL was written\n", stderr);
        return 2;
    }
    Str script = {0};
    write_script(s, &script);
    char *text = str_take(&script);
    try_script(text);

    FILE *out = path ? fopen_new(path) : stdout;
    int code = 2;
    if (out) {
        fputs(text, out);
        int failed = ferror(out);
        failed |= path ? fclose(out) != 0 : fflush(out) != 0;
        if (failed)
            fputs("schemascope: could not write the SQL\n", stderr);
        else
            code = 0;
    }
    free(text);
    return code;
}
