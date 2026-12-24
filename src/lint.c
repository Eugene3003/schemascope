/* Design mistakes that SQLite accepts without a word. */
#include "commands.h"
#include "json.h"
#include "sql.h"
#include "util.h"

#include <sqlite3.h>
#include <stdarg.h>

static const char *const RULES[] = {
    "no-primary-key", "nullable-primary-key", "no-column-type",
    "missing-table",  "missing-column",       "key-mismatch",
    "key-type",       "key-action",           "unindexed-key",
    "redundant-index", "quoted-string",
};

typedef struct {
    const LintOptions *options;
    Json json;
    int count, ignored;
    int broken; /* keys found to be unusable, ignored ones too */
} Report;

/* Is "rule" or "table:rule" among the ones to leave out? */
static int is_ignored(const LintOptions *o, const char *table,
                      const char *rule)
{
    for (int i = 0; i < o->nignore; i++) {
        const char *spec = o->ignore[i], *colon = strrchr(spec, ':');
        if (strcmp(colon ? colon + 1 : spec, rule) != 0)
            continue;
        if (!colon || ((size_t)(colon - spec) == strlen(table) &&
                       sqlite3_strnicmp(spec, table, (int)(colon - spec)) == 0))
            return 1;
    }
    return 0;
}

/* One finding: `where` is the table, or the table and its columns. */
static void problem(Report *r, const char *rule, const char *table,
                    const char *where, const char *format, ...)
{
    r->broken += !strcmp(rule, "key-mismatch") ||
                 !strcmp(rule, "missing-column");
    if (is_ignored(r->options, table, rule)) {
        r->ignored++;
        return;
    }
    va_list args;
    va_start(args, format);
    int n = vsnprintf(NULL, 0, format, args);
    va_end(args);
    char *message = xmalloc((size_t)n + 1);
    va_start(args, format);
    vsnprintf(message, (size_t)n + 1, format, args);
    va_end(args);

    if (r->options->json) {
        json_open(&r->json, NULL, '{');
        json_string(&r->json, "rule", rule);
        json_string(&r->json, "table", table);
        json_string(&r->json, "where", where);
        json_string(&r->json, "message", message);
        json_close(&r->json, '}');
    } else {
        printf("%s: %s [%s]\n", where, message, rule);
    }
    free(message);
    r->count++;
}

/* "table.column"; the caller frees it. */
static char *dotted(const Table *t, const char *column)
{
    Str s = {0};
    str_addf(&s, "%s.%s", t->name, column);
    return str_take(&s);
}

/* ---- keys ---- */

static int has_name(char **names, int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (sqlite3_stricmp(names[i], name) == 0)
            return 1;
    return 0;
}

/* Do the first n columns of the index hold exactly these names? */
static int starts_with(const Index *ix, char **names, int n)
{
    if (ix->partial || ix->ncolumns < n)
        return 0;
    for (int i = 0; i < n; i++)
        if (!ix->columns[i].name || !has_name(names, n, ix->columns[i].name))
            return 0;
    return 1;
}

static int is_primary_key(const Table *t, char **names, int n)
{
    if (table_pk_columns(t) != n)
        return 0;
    for (int i = 0; i < n; i++) {
        const Column *c = table_column(t, names[i]);
        if (!c || !c->pk)
            return 0;
    }
    return 1;
}

/* A foreign key may only point at a primary key or a UNIQUE set of columns. */
static int is_unique_key(const Table *t, char **names, int n)
{
    if (is_primary_key(t, names, n))
        return 1;
    for (int i = 0; i < t->nindexes; i++) {
        const Index *ix = &t->indexes[i];
        if (ix->unique && ix->ncolumns == n && starts_with(ix, names, n))
            return 1;
    }
    return 0;
}

/* The tables and indexes made again, to ask SQLite about them. NULL when this
 * SQLite cannot, for want of a module or a function. */
static sqlite3 *rebuilt(const Schema *s)
{
    char *why = NULL;
    sqlite3 *db = schema_rebuild(s, 0, &why);
    free(why);
    return db;
}

/* Does SQLite call a key of the table, or any key when `table` is NULL, a
 * mismatch? It goes by rules such as the collation of the parent's index. */
static int sqlite_mismatch(sqlite3 *db, const char *table)
{
    char *sql = table ? sqlite3_mprintf("PRAGMA foreign_key_check(%Q)", table)
                      : sqlite3_mprintf("PRAGMA foreign_key_check");
    char *error = NULL;
    int found = sql &&
                sqlite3_exec(db, sql, NULL, NULL, &error) != SQLITE_OK &&
                error && strstr(error, "foreign key mismatch") != NULL;
    sqlite3_free(error);
    sqlite3_free(sql);
    return found;
}

/* Would SQLite answer "foreign key mismatch" for this key? This goes by the
 * columns alone, to say which key it is. */
static int is_mismatch(const Table *parent, const ForeignKey *fk)
{
    if (parent->is_virtual)
        return 0;
    if (!fk->to[0])
        return table_pk_columns(parent) != fk->ncolumns;
    return !is_unique_key(parent, fk->to, fk->ncolumns);
}

int schema_has_key_mismatch(const Schema *s)
{
    sqlite3 *db = rebuilt(s);
    if (db) {
        int found = sqlite_mismatch(db, NULL);
        sqlite3_close(db);
        return found;
    }
    for (int i = 0; i < s->ntables; i++)
        for (int j = 0; j < s->tables[i].nkeys; j++) {
            const ForeignKey *fk = &s->tables[i].keys[j];
            const Table *parent = schema_table(s, fk->parent);
            if (parent && is_mismatch(parent, fk))
                return 1;
        }
    return 0;
}

static int has_index_for(const Table *t, const ForeignKey *fk)
{
    /* INTEGER PRIMARY KEY is the row id: fast, with no index listed. */
    const Column *rowid = table_rowid_column(t);
    if (fk->ncolumns == 1 && rowid &&
        sqlite3_stricmp(rowid->name, fk->from[0]) == 0)
        return 1;
    for (int i = 0; i < t->nindexes; i++)
        if (starts_with(&t->indexes[i], fk->from, fk->ncolumns))
            return 1;
    return 0;
}

/* The column of the parent that the i-th column of the key refers to. */
static const Column *referred(const Table *parent, const ForeignKey *fk, int i)
{
    if (fk->to[i])
        return table_column(parent, fk->to[i]);
    for (int c = 0; c < parent->ncolumns; c++)
        if (parent->columns[c].pk == i + 1)
            return &parent->columns[c];
    return NULL;
}

/* "integer", "real" and "numeric" all hold numbers. */
static const char *family(const Table *t, const Column *c)
{
    const char *kind = sql_affinity(c->type, t->strict);
    return !strcmp(kind, "text") || !strcmp(kind, "blob") ? kind : "number";
}

/* Values of one family looked up as another do not match the way they seem. */
static void check_key_types(Report *r, const Table *t, const Table *parent,
                            const ForeignKey *fk, const char *where)
{
    for (int i = 0; i < fk->ncolumns; i++) {
        const Column *child = table_column(t, fk->from[i]);
        const Column *target = referred(parent, fk, i);
        if (child && target && *child->type && *target->type &&
            strcmp(family(t, child), family(parent, target)) != 0)
            problem(r, "key-type", t->name, where,
                    "%s %s.%s refers to %s %s.%s, so they compare in "
                    "surprising ways",
                    child->type, t->name, child->name, target->type,
                    parent->name, target->name);
    }
}

/* ON DELETE SET NULL into a NOT NULL column can only fail. */
static void check_key_actions(Report *r, const Table *t, const ForeignKey *fk,
                              const char *where)
{
    const char *events[] = {"DELETE", "UPDATE"};
    const char *actions[] = {fk->on_delete, fk->on_update};
    for (int e = 0; e < 2; e++) {
        int to_null = !strcmp(actions[e], "SET NULL");
        int to_default = !strcmp(actions[e], "SET DEFAULT");
        for (int i = 0; (to_null || to_default) && i < fk->ncolumns; i++) {
            const Column *c = table_column(t, fk->from[i]);
            if (!c || !c->notnull)
                continue;
            if (to_default && c->dflt && sqlite3_stricmp(c->dflt, "NULL"))
                continue;
            problem(r, "key-action", t->name, where,
                    "ON %s %s cannot work, because %s.%s is NOT NULL",
                    events[e], actions[e], t->name, c->name);
        }
    }
}

static void check_key(Report *r, const Schema *s, const Table *t,
                      const ForeignKey *fk)
{
    Str names = {0};
    str_addf(&names, "%s(", t->name);
    for (int i = 0; i < fk->ncolumns; i++)
        str_addf(&names, "%s%s", i ? ", " : "", fk->from[i]);
    str_add(&names, ")");
    char *where = str_take(&names);

    check_key_actions(r, t, fk, where);
    const Table *parent = schema_table(s, fk->parent);
    if (!parent) {
        problem(r, "missing-table", t->name, where,
                "refers to missing table %s", fk->parent);
        free(where);
        return;
    }

    if (!parent->is_virtual) {
        const char *missing = NULL;
        Str targets = {0};
        for (int i = 0; i < fk->ncolumns; i++) {
            if (!fk->to[i])
                continue;
            str_addf(&targets, "%s%s", i ? ", " : "", fk->to[i]);
            if (!table_column(parent, fk->to[i]))
                missing = fk->to[i];
        }
        char *to = str_take(&targets);

        if (missing)
            problem(r, "missing-column", t->name, where,
                    "refers to missing column %s.%s", parent->name, missing);
        else if (is_mismatch(parent, fk) && fk->to[0])
            problem(r, "key-mismatch", t->name, where,
                    "%s(%s) is not a primary key or UNIQUE, so SQLite "
                    "reports \"foreign key mismatch\"",
                    parent->name, to);
        else if (is_mismatch(parent, fk))
            problem(r, "key-mismatch", t->name, where,
                    "the primary key of %s does not match, so SQLite "
                    "reports \"foreign key mismatch\"",
                    parent->name);
        else
            check_key_types(r, t, parent, fk, where);
        free(to);
    }

    if (!has_index_for(t, fk))
        problem(r, "unindexed-key", t->name, where,
                "no index for this foreign key, so deleting from %s scans all "
                "of %s",
                parent->name, t->name);
    free(where);
}

/* ---- indexes ---- */

/* Does b begin with all the columns of a, sorted the same way? */
static int is_prefix(const Index *a, const Index *b)
{
    if (a->ncolumns > b->ncolumns)
        return 0;
    for (int i = 0; i < a->ncolumns; i++) {
        const IndexColumn *x = &a->columns[i], *y = &b->columns[i];
        if (!x->name || !y->name || x->desc != y->desc ||
            sqlite3_stricmp(x->name, y->name) != 0 ||
            sqlite3_stricmp(x->coll, y->coll) != 0)
            return 0;
    }
    return 1;
}

static void check_indexes(Report *r, const Table *t)
{
    for (int i = 0; i < t->nindexes; i++) {
        const Index *a = &t->indexes[i];
        if (a->origin != 'c' || a->partial)
            continue;
        for (int j = 0; j < t->nindexes; j++) {
            const Index *b = &t->indexes[j];
            if (i == j || b->partial || !is_prefix(a, b))
                continue;
            int twins = a->ncolumns == b->ncolumns;
            /* A unique index also enforces a rule, which only an equal
             * unique index can take over. */
            if (a->unique && !(twins && b->unique))
                continue;
            /* Of two equal indexes, report only the second. */
            if (twins && b->origin == 'c' && a->unique == b->unique && i < j)
                continue;

            if (b->origin == 'c')
                problem(r, "redundant-index", t->name, t->name,
                        "index %s is not needed, index %s already covers it",
                        a->name, b->name);
            else
                problem(r, "redundant-index", t->name, t->name,
                        "index %s is not needed, %s already covers it",
                        a->name,
                        b->origin == 'p' ? "the primary key"
                                         : "a UNIQUE constraint");
            break;
        }
    }
}

/* ---- columns ---- */

/* SQLite lets a primary key hold NULL, unless it is the row id, the table has
 * no row id, or the column says NOT NULL. */
static void check_columns(Report *r, const Table *t)
{
    const Column *id = table_rowid_column(t);
    for (int i = 0; i < t->ncolumns; i++) {
        const Column *c = &t->columns[i];
        char *where = dotted(t, c->name);
        if (!*c->type)
            problem(r, "no-column-type", t->name, where, "no column type");
        if (c->pk && !c->notnull && c != id) {
            if (table_pk_columns(t) == 1 &&
                !strcmp(sql_affinity(c->type, t->strict), "integer"))
                problem(r, "nullable-primary-key", t->name, where,
                        "a primary key that accepts NULL, because only "
                        "INTEGER PRIMARY KEY is the row id");
            else
                problem(r, "nullable-primary-key", t->name, where,
                        "a primary key that accepts NULL: add NOT NULL");
        }
        if (c->dflt && c->dflt[0] == '"')
            problem(r, "quoted-string", t->name, where,
                    "DEFAULT %s is text only by a quirk of SQLite: write it "
                    "in single quotes",
                    c->dflt);
        free(where);
    }
}

static int is_column_name(const Table *t, const char *name)
{
    return table_column(t, name) || !sqlite3_stricmp(name, "rowid") ||
           !sqlite3_stricmp(name, "_rowid_") || !sqlite3_stricmp(name, "oid");
}

static int word_is(const char *p, const char *end, const char *word)
{
    return (size_t)(end - p) == strlen(word) &&
           sqlite3_strnicmp(p, word, (int)(end - p)) == 0;
}

/* In the expressions of CHECK and of generated columns, only columns of the
 * table can be named. SQLite takes any other "name" for a string. */
static void check_quoted(Report *r, const Table *t)
{
    Str seen = {0};
    const char *p = t->sql ? t->sql : "";
    const char *before = p, *before_end = p; /* the token before p */
    int depth = 0, inside = 0; /* parentheses, and where an expression began */

    while (*(p = sql_skip_blank(p))) {
        const char *end = sql_token_end(p);
        if (*p == '(') {
            depth++;
            if (!inside && (word_is(before, before_end, "check") ||
                            word_is(before, before_end, "as")))
                inside = depth;
        } else if (*p == ')') {
            if (inside == depth)
                inside = 0;
            depth--;
        } else if (inside && *p == '"' && *sql_skip_blank(end) != '.' &&
                   !word_is(before, before_end, "collate") &&
                   !word_is(before, before_end, "as")) {
            char *name = sql_unquote(p, end);
            Str mark = {0};
            str_addf(&mark, "\n%s\n", name);
            if (!is_column_name(t, name) &&
                !(seen.data && strstr(seen.data, mark.data))) {
                char *safe = xstrclean(name);
                problem(r, "quoted-string", t->name, t->name,
                        "\"%s\" in an expression is text only by a quirk of "
                        "SQLite: write it in single quotes",
                        safe);
                free(safe);
                str_add(&seen, mark.data);
            }
            free(mark.data);
            free(name);
        }
        before = p;
        before_end = end;
        p = end;
    }
    free(seen.data);
}

/* ---- the command ---- */

static int is_rule(const char *name)
{
    for (size_t i = 0; i < sizeof RULES / sizeof *RULES; i++)
        if (!strcmp(RULES[i], name))
            return 1;
    return 0;
}

int cmd_lint(const Schema *s, const LintOptions *options)
{
    for (int i = 0; i < options->nignore; i++) {
        const char *colon = strrchr(options->ignore[i], ':');
        const char *rule = colon ? colon + 1 : options->ignore[i];
        if (!is_rule(rule)) {
            fprintf(stderr, "schemascope: --ignore %s: there is no rule %s; "
                            "the rules are:\n", options->ignore[i], rule);
            for (size_t j = 0; j < sizeof RULES / sizeof *RULES; j++)
                fprintf(stderr, "  %s\n", RULES[j]);
            return 2;
        }
    }

    Report r = {.options = options};
    if (options->json) {
        json_open(&r.json, NULL, '{');
        json_open(&r.json, "problems", '[');
    }
    sqlite3 *db = rebuilt(s);
    for (int i = 0; i < s->ntables; i++) {
        const Table *t = &s->tables[i];
        if (t->is_virtual)
            continue;
        if (!table_pk_columns(t))
            problem(&r, "no-primary-key", t->name, t->name, "no primary key");
        check_columns(&r, t);
        check_quoted(&r, t);
        int broken = r.broken;
        for (int j = 0; j < t->nkeys; j++)
            check_key(&r, s, t, &t->keys[j]);
        /* a reason that the columns alone do not show */
        if (db && t->nkeys && r.broken == broken && sqlite_mismatch(db, t->name))
            problem(&r, "key-mismatch", t->name, t->name,
                    "SQLite reports \"foreign key mismatch\" for one of its "
                    "keys: check the collation and columns of the key it "
                    "refers to");
        check_indexes(&r, t);
    }
    sqlite3_close(db);

    if (options->json) {
        json_close(&r.json, ']');
        json_number(&r.json, "ignored", r.ignored);
        json_close(&r.json, '}');
        json_print(&r.json);
    } else {
        if (!r.count)
            printf("no problems found");
        else
            printf("%d problem%s", r.count, r.count == 1 ? "" : "s");
        if (r.ignored)
            printf(", %d ignored", r.ignored);
        puts("");
    }
    return r.count ? 1 : 0;
}
