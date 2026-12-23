#include "rename.h"
#include "run.h"
#include "sql.h"

#include <sqlite3.h>

static int bad(const char *spec, const char *why, const char *name)
{
    char *safe = xstrclean(name);
    fprintf(stderr, "schemascope: --rename %s: %s%s\n", spec, why, safe);
    free(safe);
    return -1;
}

/* The name a table of the old schema will have. */
static const char *new_table_name(const Renames *r, const char *table)
{
    for (int i = 0; i < r->count; i++)
        if (!r->list[i].column &&
            sqlite3_stricmp(r->list[i].table, table) == 0)
            return r->list[i].to;
    return table;
}

static int is_taken(const Renames *r, const char *table, const char *column,
                    const char *to)
{
    for (int i = 0; i < r->count; i++) {
        const Rename *x = &r->list[i];
        if (!column != !x->column)
            continue;
        if (column && sqlite3_stricmp(x->table, table) != 0)
            continue;
        const char *from = column ? x->column : x->table;
        if (sqlite3_stricmp(from, column ? column : table) == 0 ||
            sqlite3_stricmp(x->to, to) == 0)
            return 1;
    }
    return 0;
}

static int add_table(Renames *r, const char *spec, const Table *a,
                     const char *to, const Schema *before, const Schema *after)
{
    const Table *b = schema_table(after, to);
    if (!b)
        return bad(spec, "the new schema has no table ", to);
    if (schema_table(before, to))
        return bad(spec, "the old schema already has a table ", to);
    if (is_taken(r, a->name, NULL, b->name))
        return bad(spec, "said twice about ", a->name);
    Rename *x = PUSH(r->list, r->count);
    x->table = a->name;
    x->to = b->name;
    return 0;
}

static int add_column(Renames *r, const char *spec, const Table *a,
                      const Column *from, const char *to, const Schema *after)
{
    const Table *b = schema_table(after, new_table_name(r, a->name));
    if (!b)
        return bad(spec, "the new schema has no table ",
                   new_table_name(r, a->name));
    const Column *c = table_column(b, to);
    if (!c)
        return bad(spec, "the new table has no column ", to);
    if (table_column(a, to))
        return bad(spec, "the old table already has a column ", to);
    if (is_taken(r, a->name, from->name, c->name))
        return bad(spec, "said twice about ", from->name);
    Rename *x = PUSH(r->list, r->count);
    x->table = a->name;
    x->column = from->name;
    x->to = c->name;
    return 0;
}

/* The old table that "name" means, by its old or its new name. */
static const Table *old_table(const Renames *r, const Schema *before,
                              const char *name)
{
    const Table *t = schema_table(before, name);
    for (int i = 0; !t && i < r->count; i++)
        if (!r->list[i].column && sqlite3_stricmp(r->list[i].to, name) == 0)
            t = schema_table(before, r->list[i].table);
    return t;
}

/* "table.column", where either name may itself contain dots. */
static int find_column_spec(const Renames *r, const Schema *before,
                            char *left, const Table **table,
                            const Column **column)
{
    for (char *dot = strchr(left, '.'); dot; dot = strchr(dot + 1, '.')) {
        *dot = '\0';
        const Table *t = old_table(r, before, left);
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

/* One spec; tables are read in a first pass, columns in a second. */
static int parse(Renames *r, const char *spec, int columns,
                 const Schema *before, const Schema *after)
{
    const char *equals = strchr(spec, '=');
    if (!equals || equals == spec || !equals[1])
        return bad(spec, "expected old=new or table.column=new", "");

    Str name = {0};
    str_addn(&name, spec, (size_t)(equals - spec));
    char *left = str_take(&name);
    const char *to = equals + 1;

    int result = 0;
    const Table *table = schema_table(before, left);
    const Column *column = NULL;
    if (table) {
        if (!columns)
            result = add_table(r, spec, table, to, before, after);
    } else if (columns) {
        if (find_column_spec(r, before, left, &table, &column))
            result = add_column(r, spec, table, column, to, after);
        else
            result = bad(spec, "the old schema has no table or column ", left);
    }
    free(left);
    return result;
}

int renames_parse(Renames *r, const char *const *specs, int count,
                  const Schema *before, const Schema *after)
{
    *r = (Renames){0};
    for (int columns = 0; columns <= 1; columns++)
        for (int i = 0; i < count; i++)
            if (parse(r, specs[i], columns, before, after) != 0) {
                renames_free(r);
                return -1;
            }
    return 0;
}

void renames_free(Renames *r)
{
    free(r->list);
    *r = (Renames){0};
}

void renames_sql(const Renames *r, Str *out)
{
    for (int columns = 1; columns >= 0; columns--) {
        for (int i = 0; i < r->count; i++) {
            const Rename *x = &r->list[i];
            if (!x->column != !columns)
                continue;
            str_add(out, "ALTER TABLE ");
            sql_add_name(out, x->table);
            if (x->column) {
                str_add(out, " RENAME COLUMN ");
                sql_add_name(out, x->column);
                str_add(out, " TO ");
            } else {
                str_add(out, " RENAME TO ");
            }
            sql_add_name(out, x->to);
            str_add(out, ";\n");
        }
    }
}

static int make(sqlite3 *db, const char *sql, char **why)
{
    char *statement = NULL, *error = NULL;
    if (!sql || db_run(db, sql, &statement, &error) == 0)
        return 0;
    free(statement);
    *why = error;
    return -1;
}

/* Build the old schema again in memory and rename there, so that SQLite itself
 * rewrites every definition that mentions a renamed name. */
static sqlite3 *replay(const Renames *r, const Schema *s, int with_views,
                       char **why)
{
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        *why = xstrdup(sqlite3_errmsg(db));
        sqlite3_close(db);
        return NULL;
    }
    db_harden(db);

    int failed = 0;
    for (int i = 0; i < s->ntables && !failed; i++) {
        const Table *t = &s->tables[i];
        failed = make(db, t->sql, why);
        for (int j = 0; j < t->nindexes && !failed; j++)
            failed = make(db, t->indexes[j].sql, why);
    }
    for (int i = 0; with_views && i < s->nviews && !failed; i++)
        failed = make(db, s->views[i].sql, why);
    for (int i = 0; with_views && i < s->ntriggers && !failed; i++)
        failed = make(db, s->triggers[i].sql, why);

    Str sql = {0};
    renames_sql(r, &sql);
    if (!failed && sql.len)
        failed = make(db, sql.data, why);
    free(sql.data);
    if (!failed)
        return db;
    sqlite3_close(db);
    return NULL;
}

int renames_apply(const Renames *r, const Schema *before, Schema *out)
{
    char *why = NULL;
    sqlite3 *db = replay(r, before, 1, &why);
    if (!db) { /* a broken view or trigger stops a rename: leave them out */
        free(why);
        why = NULL;
        db = replay(r, before, 0, &why);
    }
    if (!db) {
        fprintf(stderr, "schemascope: cannot rename: %s\n", why);
        free(why);
        return -1;
    }
    int result = schema_read(db, "the renamed schema", out);
    sqlite3_close(db);
    return result;
}
