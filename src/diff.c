/* What changed from one schema to another: + added, - removed, ~ changed. */
#include "commands.h"
#include "sql.h"
#include "util.h"

#include <sqlite3.h>

/* ---- columns and table constraints, as written in CREATE TABLE ---- */

static const Item *find_column(const Item *items, int count, const char *name)
{
    for (int i = 0; i < count; i++)
        if (items[i].name && sqlite3_stricmp(items[i].name, name) == 0)
            return &items[i];
    return NULL;
}

/* Constraints are matched by what they say, not by their place. */
static int has_constraint(const Item *items, int count, const char *key)
{
    for (int i = 0; i < count; i++)
        if (!items[i].name && strcmp(items[i].key, key) == 0)
            return 1;
    return 0;
}

static void add_item(Str *out, char sign, const Item *item)
{
    if (item->name)
        str_addf(out, "    %c column %s%s%s\n", sign, item->name,
                 *item->text ? " " : "", item->text);
    else
        str_addf(out, "    %c constraint %s\n", sign, item->text);
}

static const char *definition(const Item *item)
{
    return *item->text ? item->text : "(no type)";
}

static void diff_items(const Item *a, int na, const Item *b, int nb, Str *out)
{
    int last = -1, moved = 0;
    for (int i = 0; i < na; i++) {
        if (!a[i].name) {
            if (!has_constraint(b, nb, a[i].key))
                add_item(out, '-', &a[i]);
            continue;
        }
        const Item *after = find_column(b, nb, a[i].name);
        if (!after) {
            add_item(out, '-', &a[i]);
            continue;
        }
        if (strcmp(a[i].key, after->key) != 0)
            str_addf(out, "    ~ column %s: %s -> %s\n", a[i].name,
                     definition(&a[i]), definition(after));
        int position = (int)(after - b);
        moved |= position < last;
        last = position;
    }
    for (int i = 0; i < nb; i++)
        if (b[i].name ? !find_column(a, na, b[i].name)
                      : !has_constraint(a, na, b[i].key))
            add_item(out, '+', &b[i]);
    if (moved)
        str_add(out, "    ~ column order changed\n");
}

/* ---- indexes made with CREATE INDEX ---- */

static char *index_text(const Index *ix)
{
    Str s = {0};
    char *columns = index_columns(ix);
    str_addf(&s, "%s%s%s", columns, ix->unique ? " unique" : "",
             ix->partial ? " partial" : "");
    free(columns);
    return str_take(&s);
}

static void diff_indexes(const Table *a, const Table *b, Str *out)
{
    for (int i = 0; i < a->nindexes; i++) {
        const Index *before = &a->indexes[i];
        if (before->origin != 'c')
            continue;
        const Index *after = table_index(b, before->name);
        if (after && sql_same(before->sql, after->sql))
            continue;

        char *x = index_text(before);
        char *y = after ? index_text(after) : NULL;
        if (!y)
            str_addf(out, "    - index %s %s\n", before->name, x);
        else if (strcmp(x, y) != 0)
            str_addf(out, "    ~ index %s: %s -> %s\n", before->name, x, y);
        else
            str_addf(out, "    ~ index %s: definition changed\n", before->name);
        free(x);
        free(y);
    }
    for (int i = 0; i < b->nindexes; i++) {
        const Index *after = &b->indexes[i];
        if (after->origin != 'c' || table_index(a, after->name))
            continue;
        char *y = index_text(after);
        str_addf(out, "    + index %s %s\n", after->name, y);
        free(y);
    }
}

/* ---- the whole schema ---- */

void table_definition_changes(const Table *a, const Table *b, Str *out)
{
    size_t start = out->len;
    const char *x = table_options(a), *y = table_options(b);
    if (strcmp(x, y) != 0)
        str_addf(out, "    ~ options: %s -> %s\n", *x ? x : "none",
                 *y ? y : "none");

    if (!a->is_virtual && !b->is_virtual) {
        Item *before, *after;
        int nbefore = sql_items(a->sql, &before);
        int nafter = sql_items(b->sql, &after);
        diff_items(before, nbefore, after, nafter, out);
        sql_free_items(before, nbefore);
        sql_free_items(after, nafter);
    }
    /* The safety net: never call two different definitions the same. */
    if (out->len == start && !sql_same(a->sql, b->sql))
        str_add(out, "    ~ definition changed\n");
}

static int diff_table(const Table *a, const Table *b)
{
    Str out = {0};
    table_definition_changes(a, b, &out);
    diff_indexes(a, b, &out);

    char *lines = str_take(&out);
    int changed = *lines != '\0';
    if (changed)
        printf("~ table %s\n%s", a->name, lines);
    free(lines);
    return changed;
}

/* Both lists are sorted by name, so walk them side by side. */
static int diff_tables(const Schema *a, const Schema *b)
{
    int i = 0, j = 0, changes = 0;
    while (i < a->ntables || j < b->ntables) {
        int order = i == a->ntables   ? 1
                    : j == b->ntables ? -1
                    : sqlite3_stricmp(a->tables[i].name, b->tables[j].name);
        if (order < 0) {
            printf("- table %s\n", a->tables[i++].name);
            changes++;
        } else if (order > 0) {
            printf("+ table %s\n", b->tables[j++].name);
            changes++;
        } else {
            changes += diff_table(&a->tables[i++], &b->tables[j++]);
        }
    }
    return changes;
}

static int diff_objects(const char *kind, const Object *a, int na,
                        const Object *b, int nb)
{
    int i = 0, j = 0, changes = 0;
    while (i < na || j < nb) {
        int order = i == na   ? 1
                    : j == nb ? -1
                              : sqlite3_stricmp(a[i].name, b[j].name);
        if (order < 0) {
            printf("- %s %s\n", kind, a[i++].name);
            changes++;
        } else if (order > 0) {
            printf("+ %s %s\n", kind, b[j++].name);
            changes++;
        } else {
            if (!sql_same(a[i].sql, b[j].sql)) {
                printf("~ %s %s (definition changed)\n", kind, a[i].name);
                changes++;
            }
            i++;
            j++;
        }
    }
    return changes;
}

static void print_renames(const Renames *renames)
{
    for (int columns = 0; columns <= 1; columns++)
        for (int i = 0; i < renames->count; i++) {
            const Rename *x = &renames->list[i];
            if (!x->column != !columns)
                continue;
            if (!x->column)
                printf("> table %s -> %s\n", x->table, x->to);
            else
                printf("> column %s.%s -> %s\n", x->table, x->column, x->to);
        }
}

int cmd_diff(const Schema *before, const Schema *after,
             const Instructions *told)
{
    Renames renames = {0};
    Schema renamed = {0};
    if (renames_parse(&renames, told->renames, told->nrenames, before,
                      after) != 0)
        return 2;
    if (renames.count) {
        if (renames_apply(&renames, before, &renamed) != 0) {
            renames_free(&renames);
            return 2;
        }
        print_renames(&renames);
        before = &renamed;
    }
    /* Separate statements: they print, so their order matters. */
    int changes = renames.count + diff_tables(before, after);
    changes += diff_objects("view", before->views, before->nviews,
                            after->views, after->nviews);
    changes += diff_objects("trigger", before->triggers, before->ntriggers,
                            after->triggers, after->ntriggers);
    if (!changes)
        puts("no differences");
    schema_free(&renamed);
    renames_free(&renames);
    return changes ? 1 : 0;
}
