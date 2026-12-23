/* The SQL that turns the old schema into the new one and keeps the rows.
 *
 * ALTER TABLE cannot make most changes, so a changed table is built again
 * under another name, filled from the old one, and swapped in. That is the
 * procedure in https://sqlite.org/lang_altertable.html. Everything runs in one
 * transaction and stops at the first error, so a migration that cannot finish
 * changes nothing. */
#include "commands.h"
#include "migrate.h"
#include "sql.h"
#include "util.h"

#include <errno.h>
#include <sqlite3.h>
#include <stdarg.h>

#define TEMP_PREFIX "schemascope_new_"

typedef struct {
    const Schema *before, *after;
    Plan *plan;
    int recreate_all; /* a table goes away: remake every view and trigger */
} Migration;

/* ---- writing SQL ---- */

static void put(const Migration *m, const char *text)
{
    str_add(&m->plan->sql, text);
}

static void put_name(const Migration *m, const char *name)
{
    sql_add_name(&m->plan->sql, name);
}

/* A name as an SQL string. */
static void put_string(const Migration *m, const char *text)
{
    put(m, "'");
    for (; *text; text++)
        str_addn(&m->plan->sql, *text == '\'' ? "''" : text,
                 *text == '\'' ? 2 : 1);
    put(m, "'");
}

static void put_drop(const Migration *m, const char *kind, const char *name)
{
    str_addf(&m->plan->sql, "DROP %s ", kind);
    put_name(m, name);
    put(m, ";\n");
}

/* A statement taken from a database. A trailing -- comment in it must not
 * swallow the semicolon. */
static void put_statement(const Migration *m, const char *sql)
{
    put(m, sql);
    put(m, strstr(sql, "--") ? "\n;\n" : ";\n");
}

/* Said twice: in the script, and to whoever runs this command. */
static void warn(const Migration *m, const char *format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof message, format, args);
    va_end(args);
    str_addf(&m->plan->sql, "-- WARNING: %s\n", message);
    char **added = PUSH(m->plan->warnings, m->plan->nwarnings);
    *added = xstrdup(message);
}

/* Said twice too, but it is advice. */
static void add_hint(const Migration *m, const char *format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof message, format, args);
    va_end(args);
    str_addf(&m->plan->sql, "-- HINT: %s\n", message);
    char **added = PUSH(m->plan->hints, m->plan->nhints);
    *added = xstrdup(message);
}

/* "old=new" as a word for a shell, quoted when it has to be. The caller frees
 * it. */
static char *shell_word(const char *left, const char *right)
{
    Str word = {0};
    str_addf(&word, "%s=%s", left, right);
    int plain = 1;
    for (const char *p = word.data; *p; p++)
        plain &= (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
                 (*p >= '0' && *p <= '9') || strchr("_.=", *p) != NULL ||
                 (unsigned char)*p >= 0x80;
    if (plain)
        return str_take(&word);
    Str quoted = {0};
    str_addf(&quoted, "\"%s\"", word.data);
    free(word.data);
    return str_take(&quoted);
}

static void hint(const Migration *m, const char *what, const char *from,
                 const char *to)
{
    char *word = shell_word(from, to);
    add_hint(m, "if %s was renamed, add --rename %s to keep %s", from, word,
             what);
    free(word);
}

static void hint_value(const Migration *m, const char *table,
                       const char *column)
{
    Str name = {0};
    str_addf(&name, "%s.%s", table, column);
    char *word = shell_word(name.data, "EXPRESSION");
    add_hint(m, "give %s a value with --set %s", name.data, word);
    free(word);
    free(name.data);
}

/* Could y be column x under another name? */
static int same_shape(const Column *x, const Column *y)
{
    if (x->generated || y->generated || x->notnull != y->notnull ||
        x->pk != y->pk || sqlite3_stricmp(x->type, y->type) != 0)
        return 0;
    return x->dflt && y->dflt ? !strcmp(x->dflt, y->dflt) : x->dflt == y->dflt;
}

/* A column that went and one that came, alike and alone in being alike. */
static void suggest_column_renames(const Migration *m, const Table *a,
                                   const Table *b)
{
    for (int i = 0; i < a->ncolumns; i++) {
        const Column *gone = &a->columns[i];
        if (table_column(b, gone->name))
            continue;
        const Column *came = NULL;
        int like = 0, rivals = 0;
        for (int j = 0; j < b->ncolumns; j++)
            if (!table_column(a, b->columns[j].name) &&
                !fill_for(&m->plan->fills, b->name, b->columns[j].name) &&
                same_shape(gone, &b->columns[j])) {
                came = &b->columns[j];
                like++;
            }
        if (like != 1)
            continue;
        for (int j = 0; j < a->ncolumns; j++)
            rivals += !table_column(b, a->columns[j].name) &&
                      same_shape(&a->columns[j], came);
        if (rivals != 1)
            continue;
        Str from = {0};
        str_addf(&from, "%s.%s", b->name, gone->name);
        hint(m, "its data", from.data, came->name);
        free(from.data);
    }
}

static int same_columns(const Table *a, const Table *b)
{
    if (a->ncolumns != b->ncolumns || a->is_virtual != b->is_virtual)
        return 0;
    for (int i = 0; i < a->ncolumns; i++)
        if (sqlite3_stricmp(a->columns[i].name, b->columns[i].name) != 0 ||
            sqlite3_stricmp(a->columns[i].type, b->columns[i].type) != 0)
            return 0;
    return 1;
}

static void suggest_table_rename(const Migration *m, const Table *gone)
{
    const Table *came = NULL;
    int like = 0;
    for (int i = 0; i < m->after->ntables; i++) {
        const Table *b = &m->after->tables[i];
        if (!schema_table(m->before, b->name) && same_columns(gone, b)) {
            came = b;
            like++;
        }
    }
    if (like == 1)
        hint(m, "its rows", gone->name, came->name);
}

/* ---- deciding ---- */

static const char *next_token(const char *token)
{
    const char *separator = token ? strchr(token, SQL_SEPARATOR) : NULL;
    return separator ? separator + 1 : NULL;
}

static int token_is(const char *token, const char *word)
{
    size_t n = strlen(word);
    return token && strncmp(token, word, n) == 0 &&
           (!token[n] || token[n] == SQL_SEPARATOR);
}

/* ALTER TABLE ... ADD COLUMN refuses some definitions. */
static int can_add(const char *definition)
{
    int not_null = 0, has_default = 0;
    for (const char *t = definition; t; t = next_token(t)) {
        const char *next = next_token(t);
        if (token_is(t, "primary") || token_is(t, "unique") ||
            token_is(t, "stored"))
            return 0;
        if (token_is(t, "not") && token_is(next, "null"))
            not_null = 1;
        if (token_is(t, "default")) {
            if (token_is(next, "(") || token_is(next, "current_time") ||
                token_is(next, "current_date") ||
                token_is(next, "current_timestamp"))
                return 0;
            has_default = next && !token_is(next, "null");
        }
    }
    return !not_null || has_default;
}

static int column_count(const Item *items, int count)
{
    int n = 0;
    while (n < count && items[n].name) /* constraints come after columns */
        n++;
    return n;
}

/* Is the only change new columns at the end that ADD COLUMN accepts? */
static int only_adds_columns(const Table *a, const Table *b)
{
    if (strcmp(table_options(a), table_options(b)) != 0)
        return 0;
    Item *old, *new;
    int nold = sql_items(a->sql, &old), nnew = sql_items(b->sql, &new);
    int cold = column_count(old, nold), cnew = column_count(new, nnew);

    int ok = cnew > cold && nold - cold == nnew - cnew;
    for (int i = 0; ok && i < cold; i++)
        ok = sqlite3_stricmp(old[i].name, new[i].name) == 0 &&
             strcmp(old[i].key, new[i].key) == 0;
    for (int i = cold; ok && i < nold; i++) { /* the same constraints */
        int found = 0;
        for (int j = cnew; j < nnew; j++)
            found |= strcmp(old[i].key, new[j].key) == 0;
        ok = found;
    }
    for (int i = cold; ok && i < cnew; i++)
        ok = can_add(new[i].key);

    sql_free_items(old, nold);
    sql_free_items(new, nnew);
    return ok;
}

static Change table_change(const Schema *before, const Table *b,
                           const Fills *fills)
{
    const Table *a = schema_table(before, b->name);
    if (!a)
        return CREATE;
    if (fills_in(fills, b->name)) /* the rows are copied to set the values */
        return REBUILD;

    Str changes = {0};
    table_definition_changes(a, b, &changes);
    int same = !changes.len;
    free(changes.data);
    if (same)
        return KEEP;
    if (a->is_virtual || b->is_virtual)
        return BY_HAND;
    return only_adds_columns(a, b) ? ADD_COLUMNS : REBUILD;
}

static Change change_of(const Migration *m, const Table *b)
{
    return m->plan->changes[b - m->after->tables];
}

static const Object *find_object(const Object *list, int count,
                                 const char *name)
{
    for (int i = 0; i < count; i++)
        if (sqlite3_stricmp(list[i].name, name) == 0)
            return &list[i];
    return NULL;
}

static int unchanged(const Object *list, int count, const Object *wanted)
{
    const Object *o = find_object(list, count, wanted->name);
    return o && sql_same(o->sql, wanted->sql);
}

static int view_is_dropped(const Migration *m, const char *name)
{
    const Object *v = find_object(m->before->views, m->before->nviews, name);
    return v && (m->recreate_all ||
                 !unchanged(m->after->views, m->after->nviews, v));
}

/* The rules of https://sqlite.org/datatype3.html: what SQLite turns the
 * values of a column into, by the words in its type. */
static const char *affinity(const char *type, int strict)
{
    char *t = sql_normalize(type);
    const char *result = "numeric";
    if (strict && strcmp(t, "any") == 0)
        result = "blob"; /* keeps what it gets */
    else if (strstr(t, "int"))
        result = "integer";
    else if (strstr(t, "char") || strstr(t, "clob") || strstr(t, "text"))
        result = "text";
    else if (!*t || strstr(t, "blob"))
        result = "blob";
    else if (strstr(t, "real") || strstr(t, "floa") || strstr(t, "doub"))
        result = "real";
    free(t);
    return result;
}

int converts_values(const Table *a, const Column *x, const Table *b,
                    const Column *y)
{
    const char *kind = affinity(y->type, b->strict);
    return strcmp(kind, "blob") != 0 &&
           strcmp(kind, affinity(x->type, a->strict)) != 0;
}

int copy_columns(const Table *a, const Table *b, const Fills *fills,
                 CopyColumn **list)
{
    CopyColumn *columns = NULL;
    int count = 0;

    /* Keep row ids: other tables and search indexes may point at them. */
    if (!a->without_rowid && !b->without_rowid &&
        !table_column(a, "_rowid_") && !table_column(b, "_rowid_")) {
        const Column *id = table_rowid_column(b);
        if (!id || (!table_column(a, id->name) &&
                    !fill_for(fills, b->name, id->name))) {
            CopyColumn *c = PUSH(columns, count);
            c->name = id ? id->name : "_rowid_";
            c->source = "_rowid_";
            c->into = id;
        }
    }
    for (int i = 0; i < b->ncolumns; i++) {
        const Column *into = &b->columns[i];
        const Column *from = table_column(a, into->name);
        const char *expression = fill_for(fills, b->name, into->name);
        if (into->generated || (!from && !expression))
            continue;
        CopyColumn *c = PUSH(columns, count);
        c->name = into->name;
        c->source = expression ? NULL : from->name;
        c->expression = expression;
        c->into = into;
        c->from = expression ? NULL : from;
    }
    *list = columns;
    return count;
}

void add_source(Str *out, const CopyColumn *column)
{
    if (column->expression)
        str_addf(out, "(%s\n)", column->expression);
    else if (column->from)
        sql_add_name(out, column->source);
    else
        str_add(out, column->source);
}

/* ---- the steps ---- */

static void drop_triggers_and_views(const Migration *m)
{
    const Schema *a = m->before, *b = m->after;
    for (int i = 0; i < a->ntriggers; i++) {
        const Object *t = &a->triggers[i];
        if (m->recreate_all || view_is_dropped(m, t->on) ||
            !unchanged(b->triggers, b->ntriggers, t))
            put_drop(m, "TRIGGER", t->name);
    }
    for (int i = 0; i < a->nviews; i++)
        if (view_is_dropped(m, a->views[i].name))
            put_drop(m, "VIEW", a->views[i].name);
}

/* Indexes of tables that stay as they are; the others leave with theirs. */
static void drop_indexes(const Migration *m)
{
    for (int i = 0; i < m->before->ntables; i++) {
        const Table *a = &m->before->tables[i];
        const Table *b = schema_table(m->after, a->name);
        if (!b || change_of(m, b) == REBUILD)
            continue;
        for (int j = 0; j < a->nindexes; j++) {
            const Index *old = &a->indexes[j];
            const Index *new = table_index(b, old->name);
            if (old->origin == 'c' && !(new && sql_same(old->sql, new->sql)))
                put_drop(m, "INDEX", old->name);
        }
    }
}

static void drop_tables(const Migration *m)
{
    for (int i = 0; i < m->before->ntables; i++) {
        const char *name = m->before->tables[i].name;
        if (schema_table(m->after, name))
            continue;
        warn(m, "table %s and all its rows are deleted", name);
        suggest_table_rename(m, &m->before->tables[i]);
        put_drop(m, "TABLE", name);
    }
}

/* INSERT INTO temp(...) SELECT ... FROM old, for everything both have. */
static void copy_rows(const Migration *m, const Table *a, const Table *b,
                      const char *temp)
{
    CopyColumn *columns;
    int count = copy_columns(a, b, &m->plan->fills, &columns);
    if (!count) {
        warn(m, "no column of %s is kept, so all its rows are deleted",
             a->name);
        return;
    }

    /* OR ABORT: a table may say ON CONFLICT IGNORE or REPLACE, which would
     * drop rows here without a word. */
    put(m, "INSERT OR ABORT INTO ");
    put_name(m, temp);
    put(m, "(");
    for (int i = 0; i < count; i++) {
        put(m, i ? ", " : "");
        if (columns[i].into)
            put_name(m, columns[i].name);
        else
            put(m, columns[i].name);
    }
    put(m, ")\n    SELECT ");
    for (int i = 0; i < count; i++) {
        put(m, i ? ", " : "");
        add_source(&m->plan->sql, &columns[i]);
    }
    put(m, " FROM ");
    put_name(m, a->name);
    put(m, ";\n");
    free(columns);
}

/* AUTOINCREMENT promises never to reuse an id: carry the highest one over. */
static void keep_sequence(const Migration *m, const Table *a, const Table *b,
                          const char *temp)
{
    if (!sql_mentions(a->sql, "autoincrement") ||
        !sql_mentions(b->sql, "autoincrement"))
        return;
    put(m, "INSERT INTO sqlite_sequence(name, seq) SELECT ");
    put_string(m, temp);
    put(m, ", 0\n    WHERE NOT EXISTS (SELECT 1 FROM sqlite_sequence WHERE "
           "name = ");
    put_string(m, temp);
    put(m, ");\nUPDATE sqlite_sequence SET seq = max(seq, coalesce(\n"
           "    (SELECT seq FROM sqlite_sequence WHERE name = ");
    put_string(m, a->name);
    put(m, "), 0))\n    WHERE name = ");
    put_string(m, temp);
    put(m, ";\n");
}

/* What the copy loses or alters, said before it happens. */
static void warn_about_data(const Migration *m, const Table *a, const Table *b)
{
    for (int i = 0; i < a->ncolumns; i++)
        if (!table_column(b, a->columns[i].name))
            warn(m, "column %s.%s and its data are deleted", a->name,
                 a->columns[i].name);
    suggest_column_renames(m, a, b);

    const Column *id = table_rowid_column(b);
    for (int i = 0; i < b->ncolumns; i++) {
        const Column *c = &b->columns[i];
        const Column *old = table_column(a, c->name);
        if (fill_for(&m->plan->fills, b->name, c->name))
            continue; /* its values are the ones asked for */
        if (!old) {
            if (c->notnull && !c->dflt && !c->generated && c != id) {
                warn(m, "%s.%s is new, NOT NULL and has no default: this "
                        "stops unless %s is empty", b->name, c->name, b->name);
                hint_value(m, b->name, c->name);
            }
        } else if (c->generated) {
            if (!old->generated)
                warn(m, "column %s.%s becomes generated: what it holds now is "
                        "replaced", b->name, c->name);
        } else if (converts_values(a, old, b, c)) {
            warn(m, "the type of %s.%s changes to %s: SQLite may convert what "
                    "it holds, such as '007' to 7", b->name, c->name, c->type);
        }
    }
}

/* The name a table has while it is being built again. The caller frees it. */
static char *temporary_name(const Table *b)
{
    Str name = {0};
    str_addf(&name, TEMP_PREFIX "%s", b->name);
    return str_take(&name);
}

static void build_copy(const Migration *m, const Table *a, const Table *b)
{
    str_addf(&m->plan->sql, "\n-- %s: build it anew and move the rows\n",
             b->name);
    warn_about_data(m, a, b);

    char *temp = temporary_name(b);
    put(m, "CREATE TABLE ");
    put_name(m, temp);
    put_statement(m, sql_body(b->sql));
    copy_rows(m, a, b, temp);
    keep_sequence(m, a, b, temp);
    free(temp);
}

static void swap_in(const Migration *m, const Table *a, const Table *b)
{
    char *temp = temporary_name(b);
    put_drop(m, "TABLE", a->name);
    put(m, "ALTER TABLE ");
    put_name(m, temp);
    put(m, " RENAME TO ");
    put_name(m, b->name);
    put(m, ";\n");
    free(temp);
}

static void add_columns(const Migration *m, const Table *a, const Table *b)
{
    Item *old, *new;
    int nold = sql_items(a->sql, &old), nnew = sql_items(b->sql, &new);
    for (int i = column_count(old, nold); i < column_count(new, nnew); i++) {
        put(m, "ALTER TABLE ");
        put_name(m, a->name);
        str_addf(&m->plan->sql, " ADD COLUMN %s;\n", new[i].sql);
    }
    sql_free_items(old, nold);
    sql_free_items(new, nnew);
}

static int table_order(const void *a, const void *b)
{
    return (*(const Table *const *)a)->order - (*(const Table *const *)b)->order;
}

static int object_order(const void *a, const void *b)
{
    return (*(const Object *const *)a)->order -
           (*(const Object *const *)b)->order;
}

/* The new tables in the order they were made. The caller frees the list. */
static const Table **tables_in_order(const Schema *s)
{
    const Table **list = xmalloc((size_t)s->ntables * sizeof *list);
    for (int i = 0; i < s->ntables; i++)
        list[i] = &s->tables[i];
    if (s->ntables > 1)
        qsort(list, (size_t)s->ntables, sizeof *list, table_order);
    return list;
}

static const Object **objects_in_order(const Object *objects, int count)
{
    const Object **list = xmalloc((size_t)count * sizeof *list);
    for (int i = 0; i < count; i++)
        list[i] = &objects[i];
    if (count > 1)
        qsort(list, (size_t)count, sizeof *list, object_order);
    return list;
}

/* Drop what goes, and change and add what stays and comes. */
static void change_tables(const Migration *m)
{
    const Table **tables = tables_in_order(m->after);
    /* A --set expression may look things up in other tables, so all the rows
     * are moved while every old table is still there. Without one, a table is
     * swapped as soon as it is filled, which takes less space. */
    int all_at_once = m->plan->fills.count > 0;
    if (!all_at_once)
        drop_tables(m);
    for (int i = 0; i < m->after->ntables; i++) {
        const Table *b = tables[i];
        if (change_of(m, b) != REBUILD)
            continue;
        const Table *a = schema_table(m->before, b->name);
        build_copy(m, a, b);
        if (!all_at_once)
            swap_in(m, a, b);
    }
    if (all_at_once) {
        drop_tables(m);
        for (int i = 0; i < m->after->ntables; i++)
            if (change_of(m, tables[i]) == REBUILD)
                swap_in(m, schema_table(m->before, tables[i]->name),
                        tables[i]);
    }
    for (Change step = ADD_COLUMNS; step <= BY_HAND; step++) {
        for (int i = 0; i < m->after->ntables; i++) {
            const Table *b = tables[i];
            if (change_of(m, b) != step)
                continue;
            const Table *a = schema_table(m->before, b->name);
            if (step == ADD_COLUMNS)
                add_columns(m, a, b);
            else if (step == CREATE)
                put_statement(m, b->sql);
            else
                warn(m, "virtual table %s changed and is NOT migrated",
                     b->name);
        }
    }
    free(tables);
}

static void create_indexes(const Migration *m)
{
    const Table **tables = tables_in_order(m->after);
    for (int i = 0; i < m->after->ntables; i++) {
        const Table *b = tables[i];
        /* a table that was built anew has no index left */
        const Table *a = change_of(m, b) == REBUILD
                             ? NULL : schema_table(m->before, b->name);
        for (int j = 0; j < b->nindexes; j++) {
            const Index *new = &b->indexes[j];
            if (new->origin != 'c' || !new->sql)
                continue;
            const Index *old = a ? table_index(a, new->name) : NULL;
            if (!old || !sql_same(old->sql, new->sql))
                put_statement(m, new->sql);
        }
    }
    free(tables);
}

/* SQLite looks at what a view reads only when it is used, so any order does. */
static void create_views_and_triggers(const Migration *m)
{
    const Schema *a = m->before, *b = m->after;
    const Object **views = objects_in_order(b->views, b->nviews);
    for (int i = 0; i < b->nviews; i++)
        if (m->recreate_all || !unchanged(a->views, a->nviews, views[i]))
            put_statement(m, views[i]->sql);
    free(views);

    const Object **triggers = objects_in_order(b->triggers, b->ntriggers);
    for (int i = 0; i < b->ntriggers; i++) {
        const Object *t = triggers[i];
        if (m->recreate_all || view_is_dropped(m, t->on) ||
            !unchanged(a->triggers, a->ntriggers, t))
            put_statement(m, t->sql);
    }
    free(triggers);
}

/* ---- foreign keys ----
 *
 * SQLite does not enforce them unless asked, so many databases already hold
 * rows that break one. The script only has to add none: it counts first, for
 * each pair of tables. */

typedef enum { NO_CHECK, NONE_BROKEN, NO_MORE_BROKEN } KeyCheck;

#define BROKEN_KEYS                                                \
    "SELECT \"table\" AS child, parent, count(*) AS broken\n"      \
    "    FROM pragma_foreign_key_check GROUP BY 1, 2"

static KeyCheck choose_key_check(const Migration *m)
{
    int has_keys = 0;
    for (int i = 0; i < m->after->ntables; i++)
        has_keys |= m->after->tables[i].nkeys > 0;
    if (!has_keys)
        return NO_CHECK;
    /* SQLite cannot run its check over a key it calls a mismatch. */
    if (schema_has_key_mismatch(m->after)) {
        warn(m, "foreign keys are not checked, because the new schema has a "
                "foreign key mismatch (see schemascope lint)");
        m->plan->unchecked = 1;
        return NO_CHECK;
    }
    return schema_has_key_mismatch(m->before) ? NONE_BROKEN : NO_MORE_BROKEN;
}

static void count_broken_keys(const Migration *m, KeyCheck check)
{
    if (check == NO_MORE_BROKEN)
        put(m, "CREATE TEMP TABLE schemascope_before AS\n    " BROKEN_KEYS
               ";\n");
}

static void check_broken_keys(const Migration *m, KeyCheck check)
{
    if (check == NO_CHECK)
        return;
    put(m, "\n-- Stop here if this broke a foreign key.\n"
           "CREATE TEMP TABLE schemascope_check(\n"
           "    broken_foreign_keys INTEGER CHECK (broken_foreign_keys <= 0));\n"
           "INSERT INTO schemascope_check SELECT count(*)");
    if (check == NONE_BROKEN)
        put(m, " FROM pragma_foreign_key_check;\n");
    else
        put(m, " FROM (\n    " BROKEN_KEYS ") AS later\n"
               "    WHERE later.broken > coalesce((SELECT earlier.broken\n"
               "        FROM schemascope_before AS earlier\n"
               "        WHERE earlier.child = later.child\n"
               "        AND earlier.parent = later.parent), 0);\n");
    put(m, "DROP TABLE schemascope_check;\n");
    if (check == NO_MORE_BROKEN)
        put(m, "DROP TABLE schemascope_before;\n");
}

/* ---- the whole migration ---- */

/* A database edited by hand can hold more than the one statement SQLite reads
 * from it. Copied into a script, the rest would run, and the sqlite3 shell
 * takes a line starting with a dot as a command of its own. */
static int is_one_statement(const char *sql)
{
    Str text = {0};
    str_add(&text, sql);
    str_add(&text, "\n;");

    size_t length = sql_statement_length(text.data);
    int ok = length == text.len && sqlite3_complete(text.data);
    free(text.data);
    return ok;
}

static int can_copy(const char *sql)
{
    return !sql || (!sql_has_control(sql) && is_one_statement(sql));
}

/* Every name is part of some SQL text, so checking the SQL covers them. */
static int is_safe_to_write(const Schema *s)
{
    if (s->control_names)
        return 0;
    for (int i = 0; i < s->ntables; i++) {
        if (!can_copy(s->tables[i].sql))
            return 0;
        for (int j = 0; j < s->tables[i].nindexes; j++)
            if (!can_copy(s->tables[i].indexes[j].sql))
                return 0;
    }
    for (int i = 0; i < s->nviews; i++)
        if (!can_copy(s->views[i].sql))
            return 0;
    for (int i = 0; i < s->ntriggers; i++)
        if (!can_copy(s->triggers[i].sql))
            return 0;
    return 1;
}

static int any_object_changed(const Object *a, int na, const Object *b, int nb)
{
    if (na != nb)
        return 1;
    for (int i = 0; i < na; i++)
        if (!unchanged(b, nb, &a[i]))
            return 1;
    return 0;
}

static int any_index_changed(const Table *a, const Table *b)
{
    for (int i = 0; i < a->nindexes; i++) {
        const Index *old = &a->indexes[i];
        const Index *new = table_index(b, old->name);
        if (old->origin == 'c' && !(new && sql_same(old->sql, new->sql)))
            return 1;
    }
    for (int i = 0; i < b->nindexes; i++)
        if (b->indexes[i].origin == 'c' && !table_index(a, b->indexes[i].name))
            return 1;
    return 0;
}

/* Fill in what each table needs. Returns whether anything differs at all. */
static int decide(Migration *m, int *tables_change)
{
    const Schema *a = m->before, *b = m->after;
    int other_changes =
        any_object_changed(a->views, a->nviews, b->views, b->nviews) ||
        any_object_changed(a->triggers, a->ntriggers, b->triggers,
                           b->ntriggers);

    *tables_change = 0;
    for (int i = 0; i < a->ntables; i++)
        if (!schema_table(b, a->tables[i].name))
            *tables_change = m->recreate_all = 1;
    for (int i = 0; i < b->ntables; i++) {
        const Table *t = &b->tables[i];
        Change change = table_change(a, t, &m->plan->fills);
        m->plan->changes[i] = change;
        *tables_change |= change != KEEP;
        m->recreate_all |= change == REBUILD;
        m->plan->by_hand |= change == BY_HAND;
        if (change != CREATE)
            other_changes |= any_index_changed(schema_table(a, t->name), t);
    }
    return *tables_change || other_changes;
}

/* Views and triggers go first, because a rename trips over a broken one; they
 * are all made again at the end. */
static void write_prelude(Plan *plan, const Schema *before)
{
    Str *out = &plan->prelude;
    for (int i = 0; i < before->ntriggers; i++) {
        str_add(out, "DROP TRIGGER ");
        sql_add_name(out, before->triggers[i].name);
        str_add(out, ";\n");
    }
    for (int i = 0; i < before->nviews; i++) {
        str_add(out, "DROP VIEW ");
        sql_add_name(out, before->views[i].name);
        str_add(out, ";\n");
    }
    renames_sql(&plan->renames, out);
}

static void write_statements(Migration *m)
{
    int tables_change;
    int differ = decide(m, &tables_change);
    if (!differ && !m->plan->prelude.len) {
        m->plan->nothing = 1;
        put(m, "-- nothing to change\n");
        return;
    }
    if (m->plan->prelude.len)
        put(m, m->plan->prelude.data);
    KeyCheck check = tables_change ? choose_key_check(m) : NO_CHECK;
    count_broken_keys(m, check);
    drop_triggers_and_views(m);
    drop_indexes(m);
    change_tables(m);
    create_indexes(m);
    create_views_and_triggers(m);
    check_broken_keys(m, check);
}

int plan_make(const Schema *before, const Schema *after,
              const Instructions *told, Plan *plan)
{
    *plan = (Plan){0};
    if (!is_safe_to_write(before) || !is_safe_to_write(after)) {
        fputs("schemascope: a definition holds control characters or more than "
              "one statement, so no SQL was written\n", stderr);
        return -1;
    }
    plan->old = before;
    if (renames_parse(&plan->renames, told->renames, told->nrenames, before,
                      after) != 0)
        return -1;
    if (plan->renames.count) {
        if (renames_apply(&plan->renames, before, &plan->renamed) != 0) {
            plan_free(plan);
            return -1;
        }
        write_prelude(plan, before);
        plan->bare = plan->renamed;
        plan->bare.nviews = plan->bare.ntriggers = 0;
        plan->old = &plan->bare;
    }
    if (fills_parse(&plan->fills, told->sets, told->nsets, plan->old,
                    after) != 0) {
        plan_free(plan);
        return -1;
    }
    plan->changes = xmalloc((size_t)after->ntables * sizeof *plan->changes);
    Migration m = {plan->old, after, plan, 0};
    write_statements(&m);
    return 0;
}

static void free_list(char **list, int count)
{
    for (int i = 0; i < count; i++)
        free(list[i]);
    free(list);
}

void plan_free(Plan *plan)
{
    free_list(plan->warnings, plan->nwarnings);
    free_list(plan->hints, plan->nhints);
    free(plan->changes);
    free(plan->sql.data);
    free(plan->prelude.data);
    renames_free(&plan->renames);
    fills_free(&plan->fills);
    schema_free(&plan->renamed);
    *plan = (Plan){0};
}

/* ---- the script for the sqlite3 shell ---- */

/* The first line matters: PowerShell and some editors put a byte order mark in
 * front of a file, which would hide a ".bail on" that came first, and the shell
 * would then carry on after a failed copy and drop the rows. */
static const char SHELL_HEADER[] =
    "; -- keep this line: it takes in a byte order mark, if one is added\n"
    "-- Written by schemascope. Back up the database, read this, then run\n"
    "--     sqlite3 -bail your.db \".read this_file.sql\"\n"
    "-- It stops at the first error and then changes nothing. Do not paste "
    "it at\n-- an sqlite3 prompt: there SQLite carries on after an error.\n"
    ".bail on\n";

/* A new file for the script. Never overwrite: it could be a database. */
static FILE *new_file(const char *path)
{
    FILE *f = fopen_utf8(path, "rb");
    if (f) {
        fclose(f);
        fprintf(stderr, "schemascope: %s already exists\n", path);
        return NULL;
    }
    f = fopen_utf8(path, "wb");
    if (!f)
        fprintf(stderr, "schemascope: %s: %s\n", path, strerror(errno));
    return f;
}

int cmd_migrate(const Schema *before, const Schema *after,
                const Instructions *told, const char *path)
{
    Plan plan;
    if (plan_make(before, after, told, &plan) != 0)
        return 2;
    FILE *out = path ? new_file(path) : stdout;
    if (!out) {
        plan_free(&plan);
        return 2;
    }
    for (int i = 0; i < plan.nwarnings; i++)
        fprintf(stderr, "schemascope: warning: %s\n", plan.warnings[i]);
    for (int i = 0; i < plan.nhints; i++)
        fprintf(stderr, "schemascope: hint: %s\n", plan.hints[i]);
    if (!plan.nothing) {
        fputs(SHELL_HEADER, out);
        fputs(PLAN_BEGIN, out);
    }
    fputs(plan.sql.data, out);
    if (!plan.nothing)
        fputs(PLAN_END "PRAGMA foreign_keys=ON;\n", out);

    int by_hand = plan.by_hand;
    plan_free(&plan);
    int failed = ferror(out);
    failed |= path ? fclose(out) != 0 : fflush(out) != 0;
    if (failed) {
        fputs("schemascope: could not write the SQL\n", stderr);
        return 2;
    }
    return by_hand;
}
