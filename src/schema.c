#include "schema.h"
#include "run.h"
#include "sql.h"
#include "util.h"

#include <errno.h>

/* ---- opening ---- */

int schema_file_is_database(const char *path)
{
    FILE *f = fopen_utf8(path, "rb");
    if (!f) {
        fprintf(stderr, "schemascope: %s: %s\n", path, strerror(errno));
        return -1;
    }
    char header[16];
    size_t n = fread(header, 1, sizeof header, f);
    int failed = ferror(f);
    fclose(f);
    if (failed) {
        fprintf(stderr, "schemascope: %s: cannot read the file\n", path);
        return -1;
    }
    return n == 0 ||
           (n == sizeof header && memcmp(header, "SQLite format 3", n) == 0);
}

/* The whole file with a '\0' after it, or NULL after saying why. */
static char *read_file(const char *path, size_t *size)
{
    FILE *f = fopen_utf8(path, "rb");
    if (!f) {
        fprintf(stderr, "schemascope: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    char *data = NULL;
    size_t len = 0, cap = 0, n;
    do {
        if (cap - len < 2) {
            cap = cap * 2 + 8192;
            data = xrealloc(data, cap);
        }
        n = fread(data + len, 1, cap - len - 1, f);
        len += n;
    } while (n > 0);

    int failed = ferror(f);
    fclose(f);
    if (failed) {
        fprintf(stderr, "schemascope: %s: cannot read the file\n", path);
        free(data);
        return NULL;
    }
    data[len] = '\0';
    *size = len;
    return data;
}

static int run_statement(sqlite3 *db, const char *path, const char *script,
                         const char *sql)
{
    const char *start = sql_skip_blank(sql);
    if (!*start || sqlite3_strnicmp(start, "vacuum", 6) == 0)
        return 0; /* VACUUM changes no schema */

    char *error = NULL;
    if (sqlite3_exec(db, start, NULL, NULL, &error) == SQLITE_OK)
        return 0;

    /* `sqlite3 .schema` also prints the tables SQLite makes by itself
     * (sqlite_sequence, the storage of virtual tables). SQLite refuses to
     * create those by hand, so there is nothing to do. */
    int harmless = error && strstr(error, "reserved for internal use");
    if (!harmless) {
        int line = 1;
        for (const char *p = script; p < start; p++)
            line += *p == '\n';
        const char *why = error ? error : "SQL error";
        if (strstr(why, "too many attached databases"))
            why = "ATTACH and VACUUM INTO are not allowed in a script";
        else if (strstr(why, "sqlite_master may not be modified"))
            why = "a script may not edit sqlite_schema itself (`sqlite3 .dump` "
                  "does that for virtual tables; export with `.schema` instead)";
        fprintf(stderr, "schemascope: %s:%d: %s\n", path, line, why);
    }
    sqlite3_free(error);
    return harmless ? 0 : -1;
}

/* Run a script one statement at a time, so an error can name its line. */
static int run_script(sqlite3 *db, const char *path, char *script)
{
    char *start = script;
    if (strncmp(start, "\xef\xbb\xbf", 3) == 0) /* UTF-8 byte order mark */
        start += 3;

    for (char *p = start; *p;) {
        size_t length = sql_statement_length(p); /* the last may lack ';' */
        char next = p[length];
        p[length] = '\0';
        int failed = run_statement(db, path, script, p);
        p[length] = next;
        if (failed)
            return -1;
        p += length;
    }
    return 0;
}

static sqlite3 *open_database(const char *path)
{
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        fprintf(stderr, "schemascope: %s: %s\n", path, sqlite3_errmsg(db));
        sqlite3_close(db);
        return NULL;
    }
    db_harden(db);
    sqlite3_busy_timeout(db, BUSY_WAIT_MS);
    return db;
}

sqlite3 *schema_open_script(const char *name, char *script)
{
    sqlite3 *db = NULL;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        fprintf(stderr, "schemascope: %s\n", sqlite3_errmsg(db));
    } else {
        db_harden(db);
        if (run_script(db, name, script) == 0)
            return db;
    }
    sqlite3_close(db);
    return NULL;
}

/* An SQL script becomes a database that lives only in memory. */
static sqlite3 *open_script(const char *path)
{
    size_t size = 0;
    char *script = read_file(path, &size);
    if (!script)
        return NULL;

    sqlite3 *db = NULL;
    if (!strncmp(script, "\xff\xfe", 2) || !strncmp(script, "\xfe\xff", 2)) {
        fprintf(stderr, "schemascope: %s: this is UTF-16 text, which is what "
                        "\">\" writes in Windows PowerShell; save it as UTF-8\n",
                path);
    } else if (strlen(script) != size) {
        fprintf(stderr, "schemascope: %s: not a SQLite database or SQL script\n",
                path);
    } else {
        db = schema_open_script(path, script);
    }
    free(script);
    return db;
}

/* ---- reading the schema ---- */

/* Names are always bound as parameters, never pasted into SQL. */
static sqlite3_stmt *query(sqlite3 *db, const char *sql, const char *name)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) != SQLITE_OK)
        return NULL;
    if (name)
        sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    return st;
}

static const char *text(sqlite3_stmt *st, int column)
{
    return (const char *)sqlite3_column_text(st, column);
}

static char *clean(sqlite3_stmt *st, int column)
{
    const char *value = text(st, column);
    return xstrclean(value ? value : "");
}

/* A copy of a name, noting in *odd that cleaning changed it. */
static char *clean_name(const char *name, int *odd)
{
    char *copy = xstrclean(name);
    if (copy && strcmp(copy, name) != 0)
        *odd = 1;
    return copy;
}

static int load_columns(sqlite3 *db, const char *name, Table *t, int *odd)
{
    sqlite3_stmt *st = query(db,
        "SELECT name, type, \"notnull\", dflt_value, pk, hidden"
        " FROM pragma_table_xinfo(?1) ORDER BY cid", name);
    if (!st)
        return -1;

    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        int hidden = sqlite3_column_int(st, 5);
        if (hidden == 1) /* a hidden column of a virtual table */
            continue;
        Column *c = PUSH(t->columns, t->ncolumns);
        const char *column = text(st, 0);
        c->name = clean_name(column ? column : "", odd);
        c->type = clean(st, 1);
        c->notnull = sqlite3_column_int(st, 2);
        c->dflt = xstrclean(text(st, 3));
        c->pk = sqlite3_column_int(st, 4);
        c->generated = hidden > 1;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int load_index_columns(sqlite3 *db, const char *name, Index *ix)
{
    sqlite3_stmt *st = query(db,
        "SELECT name, \"desc\", coll FROM pragma_index_xinfo(?1)"
        " WHERE \"key\" ORDER BY seqno", name);
    if (!st)
        return -1;

    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        IndexColumn *c = PUSH(ix->columns, ix->ncolumns);
        c->name = xstrclean(text(st, 0));
        c->desc = sqlite3_column_int(st, 1);
        c->coll = clean(st, 2);
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int load_indexes(sqlite3 *db, const char *name, Table *t)
{
    sqlite3_stmt *st = query(db,
        "SELECT name, \"unique\", origin, partial FROM pragma_index_list(?1)",
        name);
    if (!st)
        return -1;

    int rc;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        Index *ix = PUSH(t->indexes, t->nindexes);
        const char *origin = text(st, 2);
        ix->name = clean(st, 0);
        ix->unique = sqlite3_column_int(st, 1);
        ix->origin = origin ? origin[0] : 'c';
        ix->partial = sqlite3_column_int(st, 3);
        if (load_index_columns(db, text(st, 0), ix) != 0) {
            rc = SQLITE_ERROR;
            break;
        }
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int load_foreign_keys(sqlite3 *db, const char *name, Table *t)
{
    /* SQLite numbers them backwards: the last one declared is 0. */
    sqlite3_stmt *st = query(db,
        "SELECT id, \"table\", \"from\", \"to\", on_update, on_delete"
        " FROM pragma_foreign_key_list(?1) ORDER BY id DESC, seq", name);
    if (!st)
        return -1;

    ForeignKey *fk = NULL;
    int rc, last = -1;
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        int id = sqlite3_column_int(st, 0);
        if (!fk || id != last) {
            fk = PUSH(t->keys, t->nkeys);
            fk->parent = clean(st, 1);
            fk->on_update = clean(st, 4);
            fk->on_delete = clean(st, 5);
            last = id;
        }
        size_t size = (size_t)(fk->ncolumns + 1) * sizeof(char *);
        fk->from = xrealloc(fk->from, size);
        fk->to = xrealloc(fk->to, size);
        fk->from[fk->ncolumns] = clean(st, 2);
        fk->to[fk->ncolumns] = xstrclean(text(st, 3));
        fk->ncolumns++;
    }
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int load_table(sqlite3 *db, const char *name, const char *sql,
                      int order, Schema *s)
{
    sqlite3_stmt *st = query(db,
        "SELECT type, wr, strict FROM pragma_table_list(?1)"
        " WHERE schema = 'main'", name);
    if (!st)
        return -1;

    int is_virtual = 0, is_shadow = 0, without_rowid = 0, strict = 0;
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        const char *type = text(st, 0);
        is_virtual = type && strcmp(type, "virtual") == 0;
        is_shadow = type && strcmp(type, "shadow") == 0;
        without_rowid = sqlite3_column_int(st, 1);
        strict = sqlite3_column_int(st, 2);
    }
    sqlite3_finalize(st);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        return -1;
    if (is_shadow) /* storage that belongs to a virtual table */
        return 0;

    Table *t = PUSH(s->tables, s->ntables);
    t->name = clean_name(name, &s->control_names);
    t->sql = xstrdup(sql);
    t->is_virtual = is_virtual;
    t->without_rowid = without_rowid;
    t->strict = strict;
    t->order = order;

    if (load_columns(db, name, t, &s->control_names) != 0) {
        if (!is_virtual)
            return -1;
        t->unreadable = 1; /* its module is not part of this SQLite */
        return 0;
    }
    if (load_indexes(db, name, t) != 0)
        return -1;
    return load_foreign_keys(db, name, t);
}

/* Indexes are only noted here; their tables may not be read yet. */
static int load_objects(sqlite3 *db, const char *path, Schema *s,
                        Object **indexes, int *nindexes)
{
    sqlite3_stmt *st = query(db,
        "SELECT type, name, tbl_name, sql FROM sqlite_master"
        " WHERE type IN ('table', 'view', 'trigger', 'index')"
        " AND name NOT LIKE 'sqlite!_%' ESCAPE '!' ORDER BY rowid", NULL);

    int rc = SQLITE_ERROR, order = 0;
    while (st && (rc = sqlite3_step(st)) == SQLITE_ROW) {
        const char *type = text(st, 0), *name = text(st, 1);
        const char *on = text(st, 2), *sql = text(st, 3);
        if (!type || !name)
            continue;
        if (strcmp(type, "table") == 0) {
            if (load_table(db, name, sql, order++, s) != 0) {
                rc = SQLITE_ERROR;
                break;
            }
        } else {
            int view = strcmp(type, "view") == 0;
            Object *o = view ? PUSH(s->views, s->nviews)
                        : strcmp(type, "index") == 0
                            ? PUSH(*indexes, *nindexes)
                            : PUSH(s->triggers, s->ntriggers);
            o->name = clean_name(name, &s->control_names);
            o->on = view ? NULL : clean_name(on ? on : "", &s->control_names);
            o->sql = xstrdup(sql);
            o->order = order++;
        }
    }
    if (rc != SQLITE_DONE) /* report before finalize() clears the message */
        fprintf(stderr, "schemascope: %s: %s\n", path, sqlite3_errmsg(db));
    sqlite3_finalize(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static void free_objects(Object *objects, int count)
{
    for (int i = 0; i < count; i++) {
        free(objects[i].name);
        free(objects[i].on);
        free(objects[i].sql);
    }
    free(objects);
}

static int by_table(const void *a, const void *b)
{
    return sqlite3_stricmp(((const Table *)a)->name, ((const Table *)b)->name);
}

static int by_object(const void *a, const void *b)
{
    return sqlite3_stricmp(((const Object *)a)->name, ((const Object *)b)->name);
}

static int by_index(const void *a, const void *b)
{
    return sqlite3_stricmp(((const Index *)a)->name, ((const Index *)b)->name);
}

static void sort_by(void *items, int count, size_t size,
                    int (*compare)(const void *, const void *))
{
    if (count > 1)
        qsort(items, (size_t)count, size, compare);
}

/* Both lists are sorted, so each CREATE INDEX finds its SQL quickly. */
static void attach_index_sql(Schema *s, Object *indexes, int count)
{
    for (int i = 0; i < count && s->ntables; i++) {
        Table table = {.name = indexes[i].on};
        Table *t = bsearch(&table, s->tables, (size_t)s->ntables,
                           sizeof table, by_table);
        if (!t || !t->nindexes)
            continue;
        Index wanted = {.name = indexes[i].name};
        Index *ix = bsearch(&wanted, t->indexes, (size_t)t->nindexes,
                            sizeof wanted, by_index);
        if (ix && !ix->sql) {
            ix->sql = indexes[i].sql;
            indexes[i].sql = NULL;
        }
    }
}

sqlite3 *schema_open(const char *path)
{
    int database = schema_file_is_database(path);
    if (database < 0)
        return NULL;
    return database ? open_database(path) : open_script(path);
}

int schema_read(sqlite3 *db, const char *path, Schema *s)
{
    *s = (Schema){0};
    Object *indexes = NULL;
    int nindexes = 0;
    int failed = load_objects(db, path, s, &indexes, &nindexes);
    if (failed) {
        free_objects(indexes, nindexes);
        schema_free(s);
        return -1;
    }

    sort_by(s->tables, s->ntables, sizeof *s->tables, by_table);
    sort_by(s->views, s->nviews, sizeof *s->views, by_object);
    sort_by(s->triggers, s->ntriggers, sizeof *s->triggers, by_object);
    for (int i = 0; i < s->ntables; i++)
        sort_by(s->tables[i].indexes, s->tables[i].nindexes, sizeof(Index),
                by_index);
    attach_index_sql(s, indexes, nindexes);
    free_objects(indexes, nindexes);
    return 0;
}

int schema_load(const char *path, Schema *s)
{
    *s = (Schema){0};
    sqlite3 *db = schema_open(path);
    if (!db)
        return -1;
    int result = schema_read(db, path, s);
    sqlite3_close(db);
    return result;
}

static void free_table(Table *t)
{
    for (int i = 0; i < t->ncolumns; i++) {
        free(t->columns[i].name);
        free(t->columns[i].type);
        free(t->columns[i].dflt);
    }
    for (int i = 0; i < t->nindexes; i++) {
        Index *ix = &t->indexes[i];
        for (int j = 0; j < ix->ncolumns; j++) {
            free(ix->columns[j].name);
            free(ix->columns[j].coll);
        }
        free(ix->columns);
        free(ix->name);
        free(ix->sql);
    }
    for (int i = 0; i < t->nkeys; i++) {
        ForeignKey *fk = &t->keys[i];
        for (int j = 0; j < fk->ncolumns; j++) {
            free(fk->from[j]);
            free(fk->to[j]);
        }
        free(fk->from);
        free(fk->to);
        free(fk->parent);
        free(fk->on_update);
        free(fk->on_delete);
    }
    free(t->columns);
    free(t->indexes);
    free(t->keys);
    free(t->name);
    free(t->sql);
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

sqlite3 *schema_rebuild(const Schema *s, int views, char **why)
{
    sqlite3 *db = NULL;
    *why = NULL;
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
    for (int i = 0; views && i < s->nviews && !failed; i++)
        failed = make(db, s->views[i].sql, why);
    for (int i = 0; views && i < s->ntriggers && !failed; i++)
        failed = make(db, s->triggers[i].sql, why);
    if (!failed)
        return db;
    sqlite3_close(db);
    return NULL;
}

void schema_free(Schema *s)
{
    for (int i = 0; i < s->ntables; i++)
        free_table(&s->tables[i]);
    free(s->tables);
    free_objects(s->views, s->nviews);
    free_objects(s->triggers, s->ntriggers);
    *s = (Schema){0};
}

/* ---- copying definitions into a script ---- */

/* SQLite reads one statement from each definition. Copied into a script, the
 * rest would run, and the sqlite3 shell takes a line starting with a dot as a
 * command of its own. */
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
int schema_is_safe_to_write(const Schema *s)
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

/* ---- looking things up and describing them ---- */

static int table_order(const void *a, const void *b)
{
    return (*(const Table *const *)a)->order - (*(const Table *const *)b)->order;
}

static int object_order(const void *a, const void *b)
{
    return (*(const Object *const *)a)->order -
           (*(const Object *const *)b)->order;
}

const Table **schema_tables_in_order(const Schema *s)
{
    const Table **list = xmalloc((size_t)s->ntables * sizeof *list);
    for (int i = 0; i < s->ntables; i++)
        list[i] = &s->tables[i];
    sort_by(list, s->ntables, sizeof *list, table_order);
    return list;
}

const Object **schema_objects_in_order(const Object *objects, int count)
{
    const Object **list = xmalloc((size_t)count * sizeof *list);
    for (int i = 0; i < count; i++)
        list[i] = &objects[i];
    sort_by(list, count, sizeof *list, object_order);
    return list;
}

const Table *schema_table(const Schema *s, const char *name)
{
    for (int i = 0; i < s->ntables; i++)
        if (sqlite3_stricmp(s->tables[i].name, name) == 0)
            return &s->tables[i];
    return NULL;
}

const Column *table_column(const Table *t, const char *name)
{
    for (int i = 0; i < t->ncolumns; i++)
        if (sqlite3_stricmp(t->columns[i].name, name) == 0)
            return &t->columns[i];
    return NULL;
}

int table_pk_columns(const Table *t)
{
    int n = 0;
    for (int i = 0; i < t->ncolumns; i++)
        n += t->columns[i].pk > 0;
    return n;
}

const Column *table_rowid_column(const Table *t)
{
    if (t->without_rowid || t->is_virtual || table_pk_columns(t) != 1)
        return NULL;
    for (int i = 0; i < t->nindexes; i++)
        if (t->indexes[i].origin == 'p') /* a primary key with its own index */
            return NULL;
    for (int i = 0; i < t->ncolumns; i++)
        if (t->columns[i].pk)
            return &t->columns[i];
    return NULL;
}

const Index *table_index(const Table *t, const char *name)
{
    for (int i = 0; i < t->nindexes; i++)
        if (t->indexes[i].origin == 'c' &&
            sqlite3_stricmp(t->indexes[i].name, name) == 0)
            return &t->indexes[i];
    return NULL;
}

const char *table_options(const Table *t)
{
    if (t->is_virtual)
        return "virtual";
    if (t->without_rowid && t->strict)
        return "without rowid, strict";
    if (t->without_rowid)
        return "without rowid";
    return t->strict ? "strict" : "";
}

static void add_part(Str *s, const char *part)
{
    if (s->len)
        str_add(s, ", ");
    str_add(s, part);
}

char *column_attributes(const Table *t, const Column *c)
{
    Str s = {0};
    if (c->pk > 0 && table_pk_columns(t) > 1) {
        add_part(&s, "primary key #");
        str_addf(&s, "%d", c->pk);
    } else if (c->pk > 0) {
        add_part(&s, "primary key");
    }
    if (c->notnull)
        add_part(&s, "not null");
    if (c->dflt) {
        add_part(&s, "default ");
        str_add(&s, c->dflt);
    }
    if (c->generated)
        add_part(&s, "generated");
    return str_take(&s);
}

char *index_columns(const Index *ix)
{
    Str s = {0};
    str_add(&s, "(");
    for (int i = 0; i < ix->ncolumns; i++) {
        const IndexColumn *c = &ix->columns[i];
        if (i)
            str_add(&s, ", ");
        str_add(&s, c->name ? c->name : "<expression>");
        if (sqlite3_stricmp(c->coll, "BINARY") != 0)
            str_addf(&s, " collate %s", c->coll);
        if (c->desc)
            str_add(&s, " desc");
    }
    str_add(&s, ")");
    return str_take(&s);
}

static void add_names(Str *s, char **names, int count)
{
    str_add(s, "(");
    for (int i = 0; i < count; i++) {
        if (i)
            str_add(s, ", ");
        str_add(s, names[i]);
    }
    str_add(s, ")");
}

static void add_action(Str *s, const char *event, const char *action)
{
    if (strcmp(action, "NO ACTION") == 0)
        return;
    str_addf(s, " on %s ", event);
    for (; *action; action++) {
        char c = *action;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        str_addn(s, &c, 1);
    }
}

char *foreign_key_text(const ForeignKey *fk)
{
    Str s = {0};
    add_names(&s, fk->from, fk->ncolumns);
    str_addf(&s, " -> %s", fk->parent);
    if (fk->to[0])
        add_names(&s, fk->to, fk->ncolumns);
    add_action(&s, "delete", fk->on_delete);
    add_action(&s, "update", fk->on_update);
    return str_take(&s);
}
