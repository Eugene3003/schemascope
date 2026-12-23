/* check: would migrating this database work with the data it holds?
 *
 * The statements of the migration are run on a throwaway copy, so the answer is
 * what really happens. When they stop, the rows are tried one at a time to say
 * which of them are in the way. The database itself is only read. */
#include "check.h"
#include "commands.h"
#include "json.h"
#include "run.h"
#include "sql.h"
#include "util.h"

#define EXAMPLES 5

static const char *plural_s(long long n)
{
    return n == 1 ? "" : "s";
}

/* A statement ready to step, or NULL after saying why. */
static sqlite3_stmt *prepare(sqlite3 *db, const Str *sql)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql->data, -1, &st, NULL) != SQLITE_OK)
        fprintf(stderr, "schemascope: %s\n", sqlite3_errmsg(db));
    return st;
}

/* count(*), or count(column): -1 if the table cannot be read. */
static long long count_rows(sqlite3 *db, const char *table, const char *column)
{
    Str sql = {0};
    str_add(&sql, "SELECT count(");
    if (column)
        sql_add_name(&sql, column);
    else
        str_add(&sql, "*");
    str_add(&sql, ") FROM ");
    sql_add_name(&sql, table);

    sqlite3_stmt *st = NULL;
    long long n = -1;
    if (sqlite3_prepare_v2(db, sql.data, -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        n = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    free(sql.data);
    return n;
}

/* ---- naming rows and values ---- */

/* A value the way SQL would write it, cut short if long. */
static void add_value(Str *out, sqlite3_stmt *st, int column)
{
    int type = sqlite3_column_type(st, column);
    if (type == SQLITE_NULL) {
        str_add(out, "NULL");
        return;
    }
    if (type == SQLITE_BLOB) {
        str_addf(out, "<%d bytes>", sqlite3_column_bytes(st, column));
        return;
    }
    const char *text = (const char *)sqlite3_column_text(st, column);
    if (!text)
        text = "";
    if (type != SQLITE_TEXT) {
        str_add(out, text);
        return;
    }
    size_t length = strlen(text), shown = length;
    if (shown > 30) {
        shown = 30;
        while (shown && (text[shown] & 0xC0) == 0x80) /* not inside a letter */
            shown--;
    }
    Str cut = {0};
    str_addn(&cut, text, shown);
    char *raw = str_take(&cut);
    char *safe = xstrclean(raw);
    str_addf(out, "'%s%s'", safe, shown < length ? "..." : "");
    free(safe);
    free(raw);
}

/* What tells the rows of a table apart. */
typedef struct {
    const char **names; /* NULL stands for the row id */
    int count;
} Key;

/* The primary key, or else the row id. */
static Key row_key(const Table *t)
{
    Key key = {0};
    int parts = table_pk_columns(t);
    for (int place = 1; place <= parts; place++)
        for (int i = 0; i < t->ncolumns; i++)
            if (t->columns[i].pk == place)
                *PUSH(key.names, key.count) = t->columns[i].name;
    if (!key.count && !t->without_rowid && !table_column(t, "_rowid_"))
        *PUSH(key.names, key.count) = NULL;
    return key;
}

static void add_key_name(Str *sql, const char *name)
{
    if (name)
        sql_add_name(sql, name);
    else
        str_add(sql, "_rowid_");
}

/* "id 9", or "(author_id 1, title 'Tala')". The key starts at `column`. */
static void add_row_name(Str *out, const Key *key, sqlite3_stmt *st,
                         int column)
{
    if (!key->count) {
        str_add(out, "a row");
        return;
    }
    if (key->count > 1)
        str_add(out, "(");
    for (int i = 0; i < key->count; i++) {
        str_addf(out, "%s%s ", i ? ", " : "",
                 key->names[i] ? key->names[i] : "rowid");
        add_value(out, st, column + i);
    }
    if (key->count > 1)
        str_add(out, ")");
}

/* ---- what the new schema throws away ---- */

/* A table (with column NULL) or a column that goes, with `rows` that hold
 * something in it, or -1 when that cannot be told. `json` is NULL for text,
 * here and below. */
static void report_deleted(Json *json, const char *table, const char *column,
                           long long rows)
{
    if (json) {
        json_open(json, NULL, '{');
        json_string(json, "table", table);
        json_string(json, "column", column);
        if (rows >= 0)
            json_number(json, "rows", rows);
        json_close(json, '}');
    } else if (column) {
        printf("deleted: column %s.%s, values in %lld row%s\n", table, column,
               rows, plural_s(rows));
    } else if (rows < 0) {
        printf("deleted: table %s\n", table);
    } else {
        printf("deleted: table %s, %lld row%s\n", table, rows, plural_s(rows));
    }
}

/* Returns how many of them hold data. */
static int report_deletions(Json *json, sqlite3 *db, const Schema *before,
                            const Schema *after, const Fills *fills)
{
    int lost = 0;
    for (int i = 0; i < before->ntables; i++) {
        const Table *a = &before->tables[i];
        const Table *b = schema_table(after, a->name);
        if (!b) {
            long long n = count_rows(db, a->name, NULL);
            report_deleted(json, a->name, NULL, n);
            lost += n != 0;
            continue;
        }
        if (a->is_virtual || b->is_virtual)
            continue;
        CopyColumn *copied;
        if (!copy_columns(a, b, fills, &copied) &&
            count_rows(db, a->name, NULL)) {
            if (json)
                report_deleted(json, a->name, NULL,
                               count_rows(db, a->name, NULL));
            else
                printf("deleted: all rows of %s, which keeps no column\n",
                       a->name);
            lost++;
        }
        free(copied);
        for (int j = 0; j < a->ncolumns; j++) {
            const Column *c = &a->columns[j];
            const Column *d = table_column(b, c->name);
            if (d && !(d->generated && !c->generated))
                continue;
            long long n = count_rows(db, a->name, c->name);
            if (json || !d)
                report_deleted(json, a->name, c->name, n);
            else
                printf("replaced: %s.%s becomes generated, values in %lld "
                       "row%s\n", a->name, c->name, n, plural_s(n));
            lost += n != 0;
        }
    }
    return lost;
}

/* ---- values that the new types alter ---- */

/* How to find a row of a again in b, or an empty key when it cannot be. */
static Key match_key(const Table *a, const Table *b)
{
    Key key = {0};
    const Column *id = table_rowid_column(b);
    if (id && table_column(a, id->name)) {
        *PUSH(key.names, key.count) = id->name;
    } else if (!a->without_rowid && !b->without_rowid &&
               !table_column(a, "_rowid_") && !table_column(b, "_rowid_")) {
        *PUSH(key.names, key.count) = NULL;
    } else {
        Key old = row_key(a);
        int usable = old.count > 0;
        for (int i = 0; i < old.count; i++)
            usable &= old.names[i] && table_column(b, old.names[i]) != NULL;
        if (usable)
            return old;
        free(old.names);
    }
    return key;
}

static int same_value(sqlite3_stmt *a, int i, sqlite3_stmt *b, int j)
{
    int type = sqlite3_column_type(a, i);
    if (type != sqlite3_column_type(b, j))
        return 0;
    if (type == SQLITE_INTEGER)
        return sqlite3_column_int64(a, i) == sqlite3_column_int64(b, j);
    if (type == SQLITE_FLOAT)
        return sqlite3_column_double(a, i) == sqlite3_column_double(b, j);
    const void *x = sqlite3_column_blob(a, i), *y = sqlite3_column_blob(b, j);
    int n = sqlite3_column_bytes(a, i);
    return n == sqlite3_column_bytes(b, j) && (!n || !memcmp(x, y, (size_t)n));
}

/* Compare one converted column, row by row, before and after. Returns whether
 * any value changes. */
static int report_column(Json *json, sqlite3 *source, sqlite3 *copy,
                         const Table *a, const Table *b, const Column *from,
                         const Column *to, const Key *key)
{
    Str old = {0}, new = {0};
    str_add(&old, "SELECT ");
    sql_add_name(&old, from->name);
    for (int i = 0; i < key->count; i++) {
        str_add(&old, ", ");
        add_key_name(&old, key->names[i]);
    }
    str_add(&old, " FROM ");
    sql_add_name(&old, a->name);

    str_add(&new, "SELECT ");
    sql_add_name(&new, to->name);
    str_add(&new, " FROM ");
    sql_add_name(&new, b->name);
    for (int i = 0; i < key->count; i++) {
        str_add(&new, i ? " AND " : " WHERE ");
        add_key_name(&new, key->names[i]);
        str_addf(&new, " IS ?%d", i + 1);
    }

    sqlite3_stmt *was = prepare(source, &old);
    sqlite3_stmt *is = was ? prepare(copy, &new) : NULL;
    long long changed = 0;
    Str row = {0}, value_was = {0}, value_is = {0};
    while (is && sqlite3_step(was) == SQLITE_ROW) {
        for (int i = 0; i < key->count; i++)
            sqlite3_bind_value(is, i + 1, sqlite3_column_value(was, i + 1));
        if (sqlite3_step(is) == SQLITE_ROW && !same_value(was, 0, is, 0) &&
            !changed++) { /* keep the first as the example */
            add_row_name(&row, key, was, 1);
            add_value(&value_was, was, 0);
            add_value(&value_is, is, 0);
        }
        sqlite3_reset(is);
    }
    if (changed && json) {
        json_open(json, NULL, '{');
        json_string(json, "table", b->name);
        json_string(json, "column", to->name);
        json_string(json, "type", to->type);
        json_number(json, "values", changed);
        json_open(json, "example", '{');
        json_string(json, "row", row.data);
        json_string(json, "before", value_was.data);
        json_string(json, "after", value_is.data);
        json_close(json, '}');
        json_close(json, '}');
    } else if (changed) {
        printf("changed: %s.%s becomes %s, altering %lld value%s, such as "
               "%s: %s -> %s\n",
               b->name, to->name, to->type, changed, plural_s(changed),
               row.data, value_was.data, value_is.data);
    }
    free(row.data);
    free(value_was.data);
    free(value_is.data);
    sqlite3_finalize(was);
    sqlite3_finalize(is);
    free(old.data);
    free(new.data);
    return changed > 0;
}

/* Returns how many columns have values that change. */
static int report_changes(Json *json, sqlite3 *source, sqlite3 *copy,
                          const Schema *before, const Schema *after,
                          const Plan *plan)
{
    int altered = 0;
    for (int i = 0; i < after->ntables; i++) {
        const Table *b = &after->tables[i];
        if (plan->changes[i] != REBUILD)
            continue;
        const Table *a = schema_table(before, b->name);
        Key key = match_key(a, b);
        for (int j = 0; key.count && j < b->ncolumns; j++) {
            const Column *to = &b->columns[j];
            const Column *from = table_column(a, to->name);
            if (from && !to->generated && converts_values(a, from, b, to) &&
                !fill_for(&plan->fills, b->name, to->name))
                altered +=
                    report_column(json, source, copy, a, b, from, to, &key);
        }
        free(key.names);
    }
    return altered;
}

/* ---- foreign keys that the migration would break ---- */

typedef struct {
    char *child, *parent;
    long long rowid;
    int has_rowid;
} Broken;

static int by_broken(const void *x, const void *y)
{
    const Broken *a = x, *b = y;
    int order = strcmp(a->child, b->child);
    if (!order)
        order = strcmp(a->parent, b->parent);
    if (!order)
        order = (a->rowid > b->rowid) - (a->rowid < b->rowid);
    return order;
}

static int broken_keys(sqlite3 *db, Broken **list)
{
    sqlite3_stmt *st = NULL;
    int count = 0;
    *list = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT \"table\", rowid, parent FROM "
                           "pragma_foreign_key_check",
                           -1, &st, NULL) != SQLITE_OK)
        return 0;
    while (sqlite3_step(st) == SQLITE_ROW) {
        Broken *b = PUSH(*list, count);
        b->child = xstrclean((const char *)sqlite3_column_text(st, 0));
        b->has_rowid = sqlite3_column_type(st, 1) != SQLITE_NULL;
        b->rowid = sqlite3_column_int64(st, 1);
        b->parent = xstrclean((const char *)sqlite3_column_text(st, 2));
    }
    sqlite3_finalize(st);
    if (count > 1)
        qsort(*list, (size_t)count, sizeof **list, by_broken);
    return count;
}

static void free_broken(Broken *list, int count)
{
    for (int i = 0; i < count; i++) {
        free(list[i].child);
        free(list[i].parent);
    }
    free(list);
}

static int same_pair(const Broken *a, const Broken *b)
{
    return !strcmp(a->child, b->child) && !strcmp(a->parent, b->parent);
}

/* The names of the first few rows that are in the way. */
typedef struct {
    char *list[EXAMPLES];
    int count;
} Examples;

static void add_example(Examples *e, Str *name)
{
    if (e->count < EXAMPLES)
        e->list[e->count++] = str_take(name);
}

/* "id 4, id 9" */
static void print_examples(const Examples *e)
{
    for (int i = 0; i < e->count; i++)
        printf("%s%s", i ? ", " : "", e->list[i]);
}

static void json_examples(Json *json, const Examples *e)
{
    json_open(json, "examples", '[');
    for (int i = 0; i < e->count; i++)
        json_string(json, NULL, e->list[i]);
    json_close(json, ']');
}

static void free_examples(Examples *e)
{
    for (int i = 0; i < e->count; i++)
        free(e->list[i]);
}

/* The rule of the script: a pair of tables may not end up with more. */
static void report_broken_keys(Json *json, sqlite3 *source, sqlite3 *copy,
                               const Schema *before, const Schema *after)
{
    Broken *old = NULL, *new = NULL;
    int nold = schema_has_key_mismatch(before) ? 0 : broken_keys(source, &old);
    int nnew = broken_keys(copy, &new);

    for (int i = 0, j; i < nnew; i = j) {
        int had = 0, fresh = 0;
        for (int k = 0; k < nold; k++)
            had += same_pair(&old[k], &new[i]);
        for (j = i; j < nnew && same_pair(&new[i], &new[j]); j++)
            ;
        if (j - i <= had)
            continue;

        const Table *child = schema_table(after, new[i].child);
        const Column *id = child ? table_rowid_column(child) : NULL;
        Examples rows = {0};
        for (int k = i; k < j; k++) {
            if (nold && bsearch(&new[k], old, (size_t)nold, sizeof *old,
                                by_broken))
                continue;
            if (new[k].has_rowid) {
                Str name = {0};
                str_addf(&name, "%s %lld", id ? id->name : "rowid",
                         new[k].rowid);
                add_example(&rows, &name);
                free(name.data);
            }
            fresh++;
        }
        if (fresh < j - i - had) /* rows without ids cannot be told apart */
            fresh = j - i - had;
        if (json) {
            json_open(json, NULL, '{');
            json_string(json, "table", new[i].child);
            json_string(json, "parent", new[i].parent);
            json_number(json, "rows", fresh);
            json_examples(json, &rows);
            json_close(json, '}');
        } else {
            printf("%s: %d row%s would point at a row of %s that is not "
                   "there\n",
                   new[i].child, fresh, plural_s(fresh), new[i].parent);
            if (rows.count) {
                printf("  ");
                print_examples(&rows);
                puts(fresh > rows.count ? ", ..." : "");
            }
        }
        free_examples(&rows);
    }
    free_broken(old, nold);
    free_broken(new, nnew);
}

/* ---- rows that the new tables refuse ---- */

/* Refused rows, grouped by what SQLite says about them. */
typedef struct {
    char *message;
    long long count;
    Examples examples;
} Refusal;

typedef struct {
    Refusal *list;
    int nlist;
    long long rows;
} Refusals;

static void refuse(Refusals *r, const char *message, const Key *key,
                   sqlite3_stmt *row, int column)
{
    char *safe = xstrclean(message);
    int i = 0;
    while (i < r->nlist && strcmp(r->list[i].message, safe) != 0)
        i++;
    if (i == r->nlist) {
        Refusal *added = PUSH(r->list, r->nlist);
        added->message = safe;
    } else {
        free(safe);
    }
    Refusal *group = &r->list[i];
    if (group->count++ < EXAMPLES) {
        Str name = {0};
        add_row_name(&name, key, row, column);
        add_example(&group->examples, &name);
        free(name.data);
    }
    r->rows++;
}

static void report_refusals(Json *json, const char *table, long long total,
                            const Refusals *r)
{
    if (json) {
        json_open(json, NULL, '{');
        json_string(json, "table", table);
        json_number(json, "rows", r->rows);
        json_number(json, "of", total);
        json_open(json, "reasons", '[');
        for (int i = 0; i < r->nlist; i++) {
            json_open(json, NULL, '{');
            json_string(json, "message", r->list[i].message);
            json_number(json, "rows", r->list[i].count);
            json_examples(json, &r->list[i].examples);
            json_close(json, '}');
        }
        json_close(json, ']');
        json_close(json, '}');
        return;
    }
    printf("%s: %lld of %lld row%s %s not fit\n", table, r->rows, total,
           plural_s(total), r->rows == 1 ? "does" : "do");
    for (int i = 0; i < r->nlist; i++) {
        const Refusal *group = &r->list[i];
        printf("  %s\n    ", group->message);
        print_examples(&group->examples);
        if (group->count > EXAMPLES)
            printf(" and %lld more", group->count - EXAMPLES);
        puts("");
    }
}

/* Put the rows of a, as they would be copied, into b of an empty database made
 * from the new schema. Returns how many it refuses, or -1. */
static long long try_rows(Json *json, sqlite3 *source, sqlite3 *target,
                          const Table *a, const Table *b, const Fills *fills)
{
    CopyColumn *columns;
    int count = copy_columns(a, b, fills, &columns);
    if (!count) {
        free(columns);
        return 0;
    }
    Key key = row_key(a);

    Str select = {0}, insert = {0};
    str_add(&select, "SELECT ");
    str_add(&insert, "INSERT OR ABORT INTO ");
    sql_add_name(&insert, b->name);
    str_add(&insert, "(");
    for (int i = 0; i < count; i++) {
        str_add(&select, i ? ", " : "");
        add_source(&select, &columns[i]);
        str_add(&insert, i ? ", " : "");
        add_key_name(&insert, columns[i].into ? columns[i].name : NULL);
    }
    for (int i = 0; i < key.count; i++) {
        str_add(&select, ", ");
        add_key_name(&select, key.names[i]);
    }
    str_add(&select, " FROM ");
    sql_add_name(&select, a->name);
    str_add(&insert, ") VALUES (");
    for (int i = 0; i < count; i++)
        str_add(&insert, i ? ", ?" : "?");
    str_add(&insert, ")");

    sqlite3_stmt *from = prepare(source, &select);
    sqlite3_stmt *into = from ? prepare(target, &insert) : NULL;
    long long result = -1;
    if (into) {
        Refusals refusals = {0};
        long long total = 0;
        int rc;
        while ((rc = sqlite3_step(from)) == SQLITE_ROW) {
            total++;
            for (int i = 0; i < count; i++)
                sqlite3_bind_value(into, i + 1, sqlite3_column_value(from, i));
            if (sqlite3_step(into) != SQLITE_DONE)
                refuse(&refusals, sqlite3_errmsg(target), &key, from, count);
            sqlite3_reset(into);
        }
        if (rc != SQLITE_DONE) {
            fprintf(stderr, "schemascope: %s\n", sqlite3_errmsg(source));
        } else {
            if (refusals.rows)
                report_refusals(json, b->name, total, &refusals);
            result = refusals.rows;
        }
        for (int i = 0; i < refusals.nlist; i++) {
            free(refusals.list[i].message);
            free_examples(&refusals.list[i].examples);
        }
        free(refusals.list);
    }
    sqlite3_finalize(from);
    sqlite3_finalize(into);
    free(select.data);
    free(insert.data);
    free(key.names);
    free(columns);
    return result;
}

/* Does the migration write the rows of this table again, or add a unique index
 * over them? Only then can a row be in the way. */
static int is_rewritten(const Table *a, const Table *b, Change change)
{
    if (change == REBUILD || change == ADD_COLUMNS)
        return 1;
    for (int i = 0; i < b->nindexes; i++) {
        const Index *ix = &b->indexes[i];
        if (ix->origin != 'c' || !ix->unique)
            continue;
        const Index *old = table_index(a, ix->name);
        if (!old || !sql_same(old->sql, ix->sql))
            return 1;
    }
    return 0;
}

static int make(sqlite3 *db, const char *sql)
{
    char *statement = NULL, *error = NULL;
    if (!sql || db_run(db, sql, &statement, &error) == 0)
        return 0;
    fprintf(stderr, "schemascope: %s\n", error);
    free(statement);
    free(error);
    return -1;
}

/* Returns how many rows are refused, or -1. */
static long long find_refused_rows(Json *json, sqlite3 *source,
                                   const Schema *before, const Schema *after,
                                   const Plan *plan)
{
    sqlite3 *target = db_temporary();
    if (!target)
        return -1;
    /* The new tables and indexes, without the triggers that would act on each
     * row. */
    long long result = 0;
    for (int i = 0; i < after->ntables && !result; i++) {
        const Table *t = &after->tables[i];
        if (t->is_virtual)
            continue;
        result = make(target, t->sql);
        for (int j = 0; j < t->nindexes && !result; j++)
            result = make(target, t->indexes[j].sql);
    }
    if (!result)
        result = make(target, "BEGIN");

    for (int i = 0; i < after->ntables && result >= 0; i++) {
        const Table *b = &after->tables[i];
        const Table *a = schema_table(before, b->name);
        if (!a || a->is_virtual || b->is_virtual ||
            !is_rewritten(a, b, plan->changes[i]))
            continue;
        long long refused =
            try_rows(json, source, target, a, b, &plan->fills);
        result = refused < 0 ? -1 : result + refused;
    }
    sqlite3_close(target);
    return result;
}

/* ---- the rehearsal ---- */

/* The database as it is once renamed: a copy to read, so that old and new
 * rows go by the same names. NULL after saying why. */
static sqlite3 *renamed_copy(sqlite3 *database, const Plan *plan)
{
    sqlite3 *copy = db_temporary();
    if (copy && db_copy(copy, database) == 0 &&
        make(copy, plan->prelude.data) == 0)
        return copy;
    sqlite3_close(copy);
    return NULL;
}

static void report_filled(Json *json, sqlite3 *source, const Plan *plan)
{
    if (json)
        json_open(json, "set", '[');
    for (int i = 0; i < plan->fills.count; i++) {
        const Fill *x = &plan->fills.list[i];
        long long n = count_rows(source, x->table, NULL);
        if (json) {
            json_open(json, NULL, '{');
            json_string(json, "table", x->table);
            json_string(json, "column", x->column);
            json_number(json, "rows", n);
            json_close(json, '}');
        } else {
            printf("set: %s.%s in %lld row%s\n", x->table, x->column, n,
                   plural_s(n));
        }
    }
    if (json)
        json_close(json, ']');
}

static void report_hints(Json *json, const Plan *plan)
{
    if (json) {
        json_open(json, "hints", '[');
        for (int i = 0; i < plan->nhints; i++)
            json_string(json, NULL, plan->hints[i]);
        json_close(json, ']');
        json_bool(json, "foreign_keys_checked", !plan->unchecked);
        return;
    }
    for (int i = 0; i < plan->nhints; i++)
        printf("hint: %s\n", plan->hints[i]);
    if (plan->unchecked)
        puts("note: foreign keys are not checked, because the new schema has a "
             "foreign key mismatch");
}

/* The rehearsal finds one of three kinds of thing. */
typedef enum { ALTERED, BROKEN, REFUSED, NOTHING } Found;

static void json_findings(Json *json, Found which)
{
    static const char *const names[] = {"altered", "broken_keys", "refused"};
    if (!json)
        return;
    /* the empty ones first: what follows an open list goes inside it */
    for (int i = ALTERED; i < NOTHING; i++)
        if (i != (int)which)
            json_empty(json, names[i]);
    json_open(json, names[which], '[');
}

int rehearse(sqlite3 *database, const Schema *after, const Plan *plan,
             Json *json, Rehearsal *result)
{
    *result = (Rehearsal){0};
    const Schema *before = plan->old;
    sqlite3 *source = database, *renamed = NULL;
    if (plan->renames.count) {
        source = renamed = renamed_copy(database, plan);
        if (!source)
            return -1;
    }
    if (json)
        json_open(json, "deleted", '[');
    result->loses =
        report_deletions(json, source, before, after, &plan->fills);
    if (json)
        json_close(json, ']');
    report_filled(json, source, plan);
    report_hints(json, plan);

    int status = -1;
    sqlite3 *copy = db_temporary();
    if (copy && db_copy(copy, database) == 0 && make(copy, PLAN_BEGIN) == 0) {
        status = 0;
        char *statement = NULL, *error = NULL;
        if (db_run(copy, plan->sql.data, &statement, &error) == 0) {
            result->fits = 1;
            json_findings(json, ALTERED);
            result->loses +=
                report_changes(json, source, copy, before, after, plan);
        } else if (!strncmp(statement, "INSERT INTO schemascope_check", 29)) {
            json_findings(json, BROKEN);
            report_broken_keys(json, source, copy, before, after);
        } else {
            json_findings(json, REFUSED);
            long long refused =
                find_refused_rows(json, source, before, after, plan);
            if (refused < 0)
                status = -1;
            else if (!refused && !json)
                printf("SQLite says: %s\n", error);
        }
        if (json) {
            json_close(json, ']');
            if (!result->fits)
                json_string(json, "error", error);
        }
        free(statement);
        free(error);
    }
    sqlite3_close(copy);
    sqlite3_close(renamed);
    return status;
}

/* ---- the command ---- */

int cmd_check(sqlite3 *database, const Schema *before, const Schema *after,
              const Instructions *told, int as_json)
{
    Plan plan;
    if (plan_make(before, after, told, &plan) != 0)
        return 2;

    Json buffer = {0}, *json = as_json ? &buffer : NULL;
    if (json)
        json_open(json, NULL, '{');

    int code = 2;
    Rehearsal rehearsal;
    if (plan.nothing) {
        if (json) {
            json_bool(json, "nothing_to_change", 1);
            json_bool(json, "fits", 1);
        } else {
            puts("nothing to change");
        }
        code = 0;
    } else if (rehearse(database, after, &plan, json, &rehearsal) == 0) {
        code = rehearsal.fits ? plan.by_hand : 1;
        if (json) {
            json_bool(json, "nothing_to_change", 0);
            json_bool(json, "fits", rehearsal.fits);
            json_bool(json, "loses_data", rehearsal.loses != 0);
            json_bool(json, "by_hand", plan.by_hand);
        } else if (rehearsal.fits) {
            puts("every row fits: the migration would succeed");
            if (plan.by_hand)
                puts("a changed virtual table is left for you to migrate");
        } else {
            puts("the migration would stop and change nothing");
        }
    }
    if (json && code != 2) {
        json_close(json, '}');
        json_print(json);
    } else {
        free(buffer.text.data);
    }
    plan_free(&plan);
    return code;
}
