#include "fill.h"
#include "sql.h"

#include <sqlite3.h>

static int bad(const char *spec, const char *why, const char *detail)
{
    char *safe = xstrclean(detail);
    fprintf(stderr, "schemascope: --set %s: %s%s\n", spec, why, safe);
    free(safe);
    return -1;
}

/* Compile `sql` and see that it is one whole query with one result. */
static int compiles(sqlite3 *db, const char *sql, const char *spec)
{
    sqlite3_stmt *st = NULL;
    const char *tail = NULL;
    int result = 0;
    if (sqlite3_prepare_v2(db, sql, -1, &st, &tail) != SQLITE_OK)
        result = bad(spec, "", sqlite3_errmsg(db));
    else if (!st || *sql_skip_blank(tail) || sqlite3_column_count(st) != 1)
        result = bad(spec, "not one expression", "");
    else if (sqlite3_bind_parameter_count(st))
        result = bad(spec, "parameters such as ? cannot be used", "");
    sqlite3_finalize(st);
    return result;
}

/* The expression goes into a script between parentheses, so it has to stay
 * inside them, and it has to give one value for each row. */
static int check(sqlite3 *db, const char *spec, const Table *old,
                 const char *expression)
{
    if (sql_has_control(expression))
        return bad(spec, "control characters", "");
    if (!sql_parentheses_match(expression))
        return bad(spec, "the parentheses do not match", "");

    Str sql = {0};
    str_addf(&sql, "SELECT (%s\n) FROM ", expression);
    sql_add_name(&sql, old->name);
    int result = compiles(db, sql.data, spec);
    free(sql.data);

    /* An aggregate would fold every row into one. WHERE accepts none. */
    if (result == 0) {
        sql = (Str){0};
        str_add(&sql, "SELECT 1 FROM ");
        sql_add_name(&sql, old->name);
        str_addf(&sql, " WHERE (%s\n)", expression);
        result = compiles(db, sql.data, spec);
        free(sql.data);
    }
    return result;
}

/* Find "table.column" in the new schema, where either name may contain dots. */
static int find(const Schema *after, char *target, const Table **table,
                const Column **column)
{
    for (char *dot = strchr(target, '.'); dot; dot = strchr(dot + 1, '.')) {
        *dot = '\0';
        const Table *t = schema_table(after, target);
        const Column *c = t ? table_column(t, dot + 1) : NULL;
        *dot = '.';
        if (c) {
            *table = t;
            *column = c;
            return 1;
        }
    }
    return 0;
}

static int parse(Fills *f, sqlite3 *db, const char *spec, const Schema *before,
                 const Schema *after)
{
    const char *equals = strchr(spec, '=');
    if (!equals || equals == spec || !*sql_skip_blank(equals + 1))
        return bad(spec, "expected table.column=expression", "");

    Str name = {0};
    str_addn(&name, spec, (size_t)(equals - spec));
    char *target = str_take(&name);
    const Table *table = NULL;
    const Column *column = NULL;
    int found = find(after, target, &table, &column);
    free(target);
    if (!found)
        return bad(spec, "the new schema has no such column", "");
    if (column->generated)
        return bad(spec, "a generated column cannot be given values", "");

    const Table *old = schema_table(before, table->name);
    if (!old)
        return bad(spec, "a new table has no rows to fill: ", table->name);
    if (old->is_virtual || table->is_virtual)
        return bad(spec, "a virtual table is not migrated: ", table->name);
    if (fill_for(f, table->name, column->name))
        return bad(spec, "said twice", "");
    if (check(db, spec, old, equals + 1) != 0)
        return -1;

    Fill *x = PUSH(f->list, f->count);
    x->table = table->name;
    x->column = column->name;
    x->expression = equals + 1;
    return 0;
}

int fills_parse(Fills *f, const char *const *specs, int count,
                const Schema *before, const Schema *after)
{
    *f = (Fills){0};
    if (!count)
        return 0;

    char *why = NULL;
    sqlite3 *db = schema_rebuild(before, 0, &why);
    if (!db) {
        fprintf(stderr, "schemascope: cannot read the old schema: %s\n", why);
        free(why);
        return -1;
    }
    int result = 0;
    for (int i = 0; i < count && !result; i++)
        result = parse(f, db, specs[i], before, after);
    sqlite3_close(db);
    if (result)
        fills_free(f);
    return result;
}

void fills_free(Fills *f)
{
    free(f->list);
    *f = (Fills){0};
}

const char *fill_for(const Fills *f, const char *table, const char *column)
{
    for (int i = 0; i < f->count; i++)
        if (sqlite3_stricmp(f->list[i].table, table) == 0 &&
            sqlite3_stricmp(f->list[i].column, column) == 0)
            return f->list[i].expression;
    return NULL;
}

int fills_in(const Fills *f, const char *table)
{
    for (int i = 0; i < f->count; i++)
        if (sqlite3_stricmp(f->list[i].table, table) == 0)
            return 1;
    return 0;
}
