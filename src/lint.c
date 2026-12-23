/* Design mistakes that SQLite accepts without a word. */
#include "commands.h"
#include "util.h"

#include <sqlite3.h>
#include <stdarg.h>

static void problem(int *count, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    putchar('\n');
    (*count)++;
}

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

/* Would SQLite answer "foreign key mismatch" for this key? */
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

static void check_key(const Schema *s, const Table *t, const ForeignKey *fk,
                      int *count)
{
    Str names = {0};
    for (int i = 0; i < fk->ncolumns; i++)
        str_addf(&names, "%s%s", i ? ", " : "", fk->from[i]);
    char *from = str_take(&names);

    const Table *parent = schema_table(s, fk->parent);
    if (!parent) {
        problem(count, "%s(%s): refers to missing table %s", t->name, from,
                fk->parent);
        free(from);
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
            problem(count, "%s(%s): refers to missing column %s.%s", t->name,
                    from, parent->name, missing);
        else if (is_mismatch(parent, fk) && fk->to[0])
            problem(count,
                    "%s(%s): %s(%s) is not a primary key or UNIQUE, so SQLite "
                    "reports \"foreign key mismatch\"",
                    t->name, from, parent->name, to);
        else if (is_mismatch(parent, fk))
            problem(count,
                    "%s(%s): the primary key of %s does not match, so SQLite "
                    "reports \"foreign key mismatch\"",
                    t->name, from, parent->name);
        free(to);
    }

    if (!has_index_for(t, fk))
        problem(count,
                "%s(%s): no index for this foreign key, so deleting from %s "
                "scans all of %s",
                t->name, from, parent->name, t->name);
    free(from);
}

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

static void check_indexes(const Table *t, int *count)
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
                problem(count,
                        "%s: index %s is not needed, index %s already covers it",
                        t->name, a->name, b->name);
            else
                problem(count, "%s: index %s is not needed, %s already covers it",
                        t->name, a->name,
                        b->origin == 'p' ? "the primary key"
                                         : "a UNIQUE constraint");
            break;
        }
    }
}

int cmd_lint(const Schema *s)
{
    int count = 0;
    for (int i = 0; i < s->ntables; i++) {
        const Table *t = &s->tables[i];
        if (t->is_virtual)
            continue;
        if (!table_pk_columns(t))
            problem(&count, "%s: no primary key", t->name);
        for (int j = 0; j < t->ncolumns; j++)
            if (!*t->columns[j].type)
                problem(&count, "%s.%s: no column type", t->name,
                        t->columns[j].name);
        for (int j = 0; j < t->nkeys; j++)
            check_key(s, t, &t->keys[j], &count);
        check_indexes(t, &count);
    }

    if (!count) {
        puts("no problems found");
        return 0;
    }
    printf("%d problem%s\n", count, count == 1 ? "" : "s");
    return 1;
}
