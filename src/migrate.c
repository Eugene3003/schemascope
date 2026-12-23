/* The SQL that turns the old schema into the new one and keeps the rows.
 *
 * ALTER TABLE cannot make most changes, so a changed table is built again
 * under another name, filled from the old one, and swapped in. That is the
 * procedure in https://sqlite.org/lang_altertable.html. Everything runs in one
 * transaction and stops at the first error, so a migration that cannot finish
 * changes nothing. */
#include "commands.h"
#include "sql.h"
#include "util.h"

#include <errno.h>
#include <sqlite3.h>
#include <stdarg.h>

#define TEMP_PREFIX "schemascope_new_"

/* What a table of the new schema needs, in the order the script does it. */
typedef enum { KEEP, REBUILD, ADD_COLUMNS, CREATE, BY_HAND } Change;

typedef struct {
    const Schema *before, *after;
    Change *changes;  /* one for each table of `after` */
    int recreate_all; /* a table goes away: remake every view and trigger */
    FILE *out;
} Migration;

/* ---- writing SQL ---- */

static void put_quoted(FILE *out, const char *text, char quote)
{
    fputc(quote, out);
    for (; *text; text++) {
        if (*text == quote)
            fputc(quote, out);
        fputc(*text, out);
    }
    fputc(quote, out);
}

static void put_name(FILE *out, const char *name)
{
    put_quoted(out, name, '"');
}

static void put_drop(const Migration *m, const char *kind, const char *name)
{
    fprintf(m->out, "DROP %s ", kind);
    put_name(m->out, name);
    fputs(";\n", m->out);
}

/* A statement taken from a database. A trailing -- comment in it must not
 * swallow the semicolon. */
static void put_statement(FILE *out, const char *sql)
{
    fprintf(out, strstr(sql, "--") ? "%s\n;\n" : "%s;\n", sql);
}

/* Said twice: in the script, and to whoever runs this command. */
static void warn(const Migration *m, const char *format, ...)
{
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof message, format, args);
    va_end(args);
    fprintf(m->out, "-- WARNING: %s\n", message);
    fprintf(stderr, "schemascope: warning: %s\n", message);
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

static Change table_change(const Schema *before, const Table *b)
{
    const Table *a = schema_table(before, b->name);
    if (!a)
        return CREATE;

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
    return m->changes[b - m->after->tables];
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

/* ---- the steps of the script ---- */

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
        put_drop(m, "TABLE", name);
    }
}

static void add_to_list(Str *list, const char *name, int quoted)
{
    if (list->len)
        str_add(list, ", ");
    if (!quoted) {
        str_add(list, name);
        return;
    }
    str_add(list, "\"");
    for (; *name; name++)
        str_addn(list, *name == '"' ? "\"\"" : name, *name == '"' ? 2 : 1);
    str_add(list, "\"");
}

/* INSERT INTO temp(...) SELECT ... FROM old, for everything both have. */
static void copy_rows(const Migration *m, const Table *a, const Table *b,
                      const char *temp)
{
    Str into = {0}, from = {0};

    /* Keep row ids: other tables and search indexes may point at them. */
    if (!a->without_rowid && !b->without_rowid &&
        !table_column(a, "_rowid_") && !table_column(b, "_rowid_")) {
        const Column *id = table_rowid_column(b);
        if (!id || !table_column(a, id->name)) {
            add_to_list(&into, id ? id->name : "_rowid_", id != NULL);
            add_to_list(&from, "_rowid_", 0);
        }
    }
    for (int i = 0; i < b->ncolumns; i++) {
        const Column *c = &b->columns[i];
        if (!c->generated && table_column(a, c->name)) {
            add_to_list(&into, c->name, 1);
            add_to_list(&from, c->name, 1);
        }
    }

    if (into.len) {
        /* OR ABORT: a table may say ON CONFLICT IGNORE or REPLACE, which
         * would drop rows here without a word. */
        fputs("INSERT OR ABORT INTO ", m->out);
        put_name(m->out, temp);
        fprintf(m->out, "(%s)\n    SELECT %s FROM ", into.data, from.data);
        put_name(m->out, a->name);
        fputs(";\n", m->out);
    } else {
        warn(m, "no column of %s is kept, so all its rows are deleted",
             a->name);
    }
    free(into.data);
    free(from.data);
}

/* AUTOINCREMENT promises never to reuse an id: carry the highest one over. */
static void keep_sequence(const Migration *m, const Table *a, const Table *b,
                          const char *temp)
{
    if (!sql_mentions(a->sql, "autoincrement") ||
        !sql_mentions(b->sql, "autoincrement"))
        return;
    fputs("INSERT INTO sqlite_sequence(name, seq) SELECT ", m->out);
    put_quoted(m->out, temp, '\'');
    fputs(", 0\n    WHERE NOT EXISTS (SELECT 1 FROM sqlite_sequence WHERE "
          "name = ", m->out);
    put_quoted(m->out, temp, '\'');
    fputs(");\nUPDATE sqlite_sequence SET seq = max(seq, coalesce(\n"
          "    (SELECT seq FROM sqlite_sequence WHERE name = ", m->out);
    put_quoted(m->out, a->name, '\'');
    fputs("), 0))\n    WHERE name = ", m->out);
    put_quoted(m->out, temp, '\'');
    fputs(";\n", m->out);
}

/* What the copy loses or alters, said before it happens. */
static void warn_about_data(const Migration *m, const Table *a, const Table *b)
{
    for (int i = 0; i < a->ncolumns; i++)
        if (!table_column(b, a->columns[i].name))
            warn(m, "column %s.%s and its data are deleted", a->name,
                 a->columns[i].name);

    const Column *id = table_rowid_column(b);
    for (int i = 0; i < b->ncolumns; i++) {
        const Column *c = &b->columns[i];
        const Column *old = table_column(a, c->name);
        if (!old) {
            if (c->notnull && !c->dflt && !c->generated && c != id)
                warn(m, "%s.%s is new, NOT NULL and has no default: this "
                        "stops unless %s is empty", b->name, c->name, b->name);
        } else if (c->generated) {
            if (!old->generated)
                warn(m, "column %s.%s becomes generated: what it holds now is "
                        "replaced", b->name, c->name);
        } else {
            const char *kind = affinity(c->type, b->strict);
            if (strcmp(kind, "blob") != 0 &&
                strcmp(kind, affinity(old->type, a->strict)) != 0)
                warn(m, "the type of %s.%s changes to %s: SQLite may convert "
                        "what it holds, such as '007' to 7", b->name, c->name,
                     c->type);
        }
    }
}

static void rebuild(const Migration *m, const Table *a, const Table *b)
{
    fprintf(m->out, "\n-- %s: build it anew, move the rows, swap\n", b->name);
    warn_about_data(m, a, b);

    Str name = {0};
    str_addf(&name, TEMP_PREFIX "%s", b->name);
    char *temp = str_take(&name);

    fputs("CREATE TABLE ", m->out);
    put_name(m->out, temp);
    put_statement(m->out, sql_body(b->sql));
    copy_rows(m, a, b, temp);
    keep_sequence(m, a, b, temp);
    put_drop(m, "TABLE", a->name);
    fputs("ALTER TABLE ", m->out);
    put_name(m->out, temp);
    fputs(" RENAME TO ", m->out);
    put_name(m->out, b->name);
    fputs(";\n", m->out);
    free(temp);
}

static void add_columns(const Migration *m, const Table *a, const Table *b)
{
    Item *old, *new;
    int nold = sql_items(a->sql, &old), nnew = sql_items(b->sql, &new);
    for (int i = column_count(old, nold); i < column_count(new, nnew); i++) {
        fputs("ALTER TABLE ", m->out);
        put_name(m->out, a->name);
        fprintf(m->out, " ADD COLUMN %s;\n", new[i].sql);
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

static void change_tables(const Migration *m)
{
    const Table **tables = tables_in_order(m->after);
    for (Change step = REBUILD; step <= BY_HAND; step++) {
        for (int i = 0; i < m->after->ntables; i++) {
            const Table *b = tables[i];
            if (change_of(m, b) != step)
                continue;
            const Table *a = schema_table(m->before, b->name);
            if (step == REBUILD)
                rebuild(m, a, b);
            else if (step == ADD_COLUMNS)
                add_columns(m, a, b);
            else if (step == CREATE)
                put_statement(m->out, b->sql);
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
                put_statement(m->out, new->sql);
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
            put_statement(m->out, views[i]->sql);
    free(views);

    const Object **triggers = objects_in_order(b->triggers, b->ntriggers);
    for (int i = 0; i < b->ntriggers; i++) {
        const Object *t = triggers[i];
        if (m->recreate_all || view_is_dropped(m, t->on) ||
            !unchanged(a->triggers, a->ntriggers, t))
            put_statement(m->out, t->sql);
    }
    free(triggers);
}

/* ---- foreign keys ----
 *
 * SQLite does not enforce them unless asked, so many databases already hold
 * rows that break one. The script only has to add none: it counts first. */

typedef enum { NO_CHECK, NONE_BROKEN, NO_MORE_BROKEN } KeyCheck;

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
        return NO_CHECK;
    }
    return schema_has_key_mismatch(m->before) ? NONE_BROKEN : NO_MORE_BROKEN;
}

static void count_broken_keys(const Migration *m, KeyCheck check)
{
    if (check == NO_MORE_BROKEN)
        fputs("CREATE TEMP TABLE schemascope_before AS\n"
              "    SELECT count(*) AS broken FROM pragma_foreign_key_check;\n",
              m->out);
}

static void check_broken_keys(const Migration *m, KeyCheck check)
{
    if (check == NO_CHECK)
        return;
    fputs("\n-- Stop here if this broke a foreign key.\n"
          "CREATE TEMP TABLE schemascope_check(\n"
          "    broken_foreign_keys INTEGER CHECK (broken_foreign_keys <= 0));\n"
          "INSERT INTO schemascope_check SELECT count(*)", m->out);
    if (check == NO_MORE_BROKEN)
        fputs(" - (SELECT broken FROM schemascope_before)", m->out);
    fputs("\n    FROM pragma_foreign_key_check;\n"
          "DROP TABLE schemascope_check;\n", m->out);
    if (check == NO_MORE_BROKEN)
        fputs("DROP TABLE schemascope_before;\n", m->out);
}

/* ---- the whole migration ---- */

static int has_control(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    for (; p && *p; p++)
        if ((*p < 0x20 && *p != '\t' && *p != '\n' && *p != '\r') ||
            *p == 0x7f || (p[0] == 0xc2 && p[1] >= 0x80 && p[1] <= 0x9f))
            return 1;
    return 0;
}

/* A database edited by hand can hold more than the one statement SQLite reads
 * from it. Copied into a script, the rest would run, and the sqlite3 shell
 * takes a line starting with a dot as a command of its own. */
static int is_one_statement(const char *sql)
{
    Str text = {0};
    str_add(&text, sql);
    str_add(&text, "\n;");

    int ok = 1;
    for (char *p = text.data; ok && p[1]; p++) {
        if (*p != ';')
            continue;
        char next = p[1];
        p[1] = '\0';
        ok = !sqlite3_complete(text.data); /* no statement ends early */
        p[1] = next;
    }
    ok = ok && sqlite3_complete(text.data); /* nothing is left open */
    free(text.data);
    return ok;
}

static int can_copy(const char *sql)
{
    return !sql || (!has_control(sql) && is_one_statement(sql));
}

/* Every name is part of some SQL text, so checking the SQL covers them. */
static int is_safe_to_write(const Schema *s)
{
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
static int plan(Migration *m, int *tables_change)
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
        m->changes[i] = table_change(a, t);
        *tables_change |= m->changes[i] != KEEP;
        m->recreate_all |= m->changes[i] == REBUILD;
        if (m->changes[i] != CREATE)
            other_changes |= any_index_changed(schema_table(a, t->name), t);
    }
    return *tables_change || other_changes;
}

static void write_script(Migration *m)
{
    int tables_change;
    if (!plan(m, &tables_change)) {
        fputs("-- nothing to change\n", m->out);
        return;
    }
    /* The first line matters: PowerShell and some editors put a byte order mark
     * in front of a file, which would hide a ".bail on" that came first, and
     * the shell would then carry on after a failed copy and drop the rows. */
    fputs("; -- keep this line: it takes in a byte order mark, if one is added\n"
          "-- Written by schemascope. Back up the database, read this, then run\n"
          "--     sqlite3 -bail your.db \".read this_file.sql\"\n"
          "-- It stops at the first error and then changes nothing. Do not paste "
          "it at\n-- an sqlite3 prompt: there SQLite carries on after an error.\n"
          ".bail on\n"
          "PRAGMA foreign_keys=OFF;\n"
          "BEGIN IMMEDIATE;\n", m->out);
    KeyCheck check = tables_change ? choose_key_check(m) : NO_CHECK;
    count_broken_keys(m, check);
    drop_triggers_and_views(m);
    drop_indexes(m);
    drop_tables(m);
    change_tables(m);
    create_indexes(m);
    create_views_and_triggers(m);
    check_broken_keys(m, check);
    fputs("COMMIT;\nPRAGMA foreign_keys=ON;\n", m->out);
}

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

int cmd_migrate(const Schema *before, const Schema *after, const char *path)
{
    if (!is_safe_to_write(before) || !is_safe_to_write(after)) {
        fputs("schemascope: a definition holds control characters or more than "
              "one statement, so no SQL was written\n", stderr);
        return 2;
    }
    Migration m = {before, after, NULL, 0, path ? new_file(path) : stdout};
    if (!m.out)
        return 2;
    m.changes = xmalloc((size_t)after->ntables * sizeof *m.changes);
    write_script(&m);

    int by_hand = 0; /* something the script could not do */
    for (int i = 0; i < after->ntables; i++)
        by_hand |= m.changes[i] == BY_HAND;
    free(m.changes);

    int failed = ferror(m.out);
    failed |= path ? fclose(m.out) != 0 : fflush(m.out) != 0;
    if (failed) {
        fputs("schemascope: could not write the SQL\n", stderr);
        return 2;
    }
    return by_hand;
}
