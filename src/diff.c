/* What changed from one schema to another: + added, - removed, ~ changed. */
#include "commands.h"
#include "json.h"
#include "sql.h"
#include "util.h"

#include <sqlite3.h>

/* ---- collecting the differences inside a table ---- */

static void add_delta(Deltas *d, char sign, const char *kind, const char *name,
                      const char *before, const char *after)
{
    Delta *x = PUSH(d->list, d->count);
    x->sign = sign;
    x->kind = kind;
    x->name = xstrdup(name);
    x->before = xstrdup(before);
    x->after = xstrdup(after);
}

void deltas_free(Deltas *d)
{
    for (int i = 0; i < d->count; i++) {
        free(d->list[i].name);
        free(d->list[i].before);
        free(d->list[i].after);
    }
    free(d->list);
    *d = (Deltas){0};
}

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

static void add_item(Deltas *out, char sign, const Item *item)
{
    add_delta(out, sign, item->name ? "column" : "constraint", item->name,
              sign == '-' ? item->text : NULL, sign == '+' ? item->text : NULL);
}

static void diff_items(const Item *a, int na, const Item *b, int nb,
                       Deltas *out)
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
            add_delta(out, '~', "column", a[i].name, a[i].text, after->text);
        int position = (int)(after - b);
        moved |= position < last;
        last = position;
    }
    for (int i = 0; i < nb; i++)
        if (b[i].name ? !find_column(a, na, b[i].name)
                      : !has_constraint(a, na, b[i].key))
            add_item(out, '+', &b[i]);
    if (moved)
        add_delta(out, '~', "column order", NULL, NULL, NULL);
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

static void diff_indexes(const Table *a, const Table *b, Deltas *out)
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
        add_delta(out, y ? '~' : '-', "index", before->name, x, y);
        free(x);
        free(y);
    }
    for (int i = 0; i < b->nindexes; i++) {
        const Index *after = &b->indexes[i];
        if (after->origin != 'c' || table_index(a, after->name))
            continue;
        char *y = index_text(after);
        add_delta(out, '+', "index", after->name, NULL, y);
        free(y);
    }
}

void table_definition_changes(const Table *a, const Table *b, Deltas *out)
{
    int start = out->count;
    const char *x = table_options(a), *y = table_options(b);
    if (strcmp(x, y) != 0)
        add_delta(out, '~', "options", NULL, *x ? x : "none",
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
    if (out->count == start && !sql_same(a->sql, b->sql))
        add_delta(out, '~', "definition", NULL, NULL, NULL);
}

/* ---- writing one difference ---- */

static const char *definition(const char *text)
{
    return *text ? text : "(no type)";
}

static void print_delta(const Delta *d)
{
    const char *text = d->sign == '-' ? d->before : d->after;
    if (!strcmp(d->kind, "column") && d->sign == '~')
        printf("    ~ column %s: %s -> %s\n", d->name, definition(d->before),
               definition(d->after));
    else if (!strcmp(d->kind, "column"))
        printf("    %c column %s%s%s\n", d->sign, d->name, *text ? " " : "",
               text);
    else if (!strcmp(d->kind, "constraint"))
        printf("    %c constraint %s\n", d->sign, text);
    else if (!strcmp(d->kind, "options"))
        printf("    ~ options: %s -> %s\n", d->before, d->after);
    else if (!strcmp(d->kind, "index") && d->sign != '~')
        printf("    %c index %s %s\n", d->sign, d->name, text);
    else if (!strcmp(d->kind, "index") && strcmp(d->before, d->after) != 0)
        printf("    ~ index %s: %s -> %s\n", d->name, d->before, d->after);
    else if (!strcmp(d->kind, "index"))
        printf("    ~ index %s: definition changed\n", d->name);
    else
        printf("    ~ %s changed\n", d->kind); /* definition, column order */
}

static const char *change_word(char sign)
{
    return sign == '+' ? "added" : sign == '-' ? "removed" : "changed";
}

/* A table, view or trigger that differs. `json` is NULL for text. */
static void report(Json *json, char sign, const char *kind, const char *name,
                   const Deltas *details)
{
    if (!json) {
        if (sign == '~' && !details)
            printf("~ %s %s (definition changed)\n", kind, name);
        else
            printf("%c %s %s\n", sign, kind, name);
        for (int i = 0; details && i < details->count; i++)
            print_delta(&details->list[i]);
        return;
    }
    json_open(json, NULL, '{');
    json_string(json, "change", change_word(sign));
    json_string(json, "kind", kind);
    json_string(json, "name", name);
    if (details) {
        json_open(json, "details", '[');
        for (int i = 0; i < details->count; i++) {
            const Delta *d = &details->list[i];
            json_open(json, NULL, '{');
            json_string(json, "change", change_word(d->sign));
            json_string(json, "kind", d->kind);
            if (d->name)
                json_string(json, "name", d->name);
            if (d->before)
                json_string(json, "before", d->before);
            if (d->after)
                json_string(json, "after", d->after);
            json_close(json, '}');
        }
        json_close(json, ']');
    }
    json_close(json, '}');
}

/* ---- the whole schema ---- */

static int diff_table(Json *json, const Table *a, const Table *b)
{
    Deltas details = {0};
    table_definition_changes(a, b, &details);
    diff_indexes(a, b, &details);

    int changed = details.count > 0;
    if (changed)
        report(json, '~', "table", a->name, &details);
    deltas_free(&details);
    return changed;
}

/* Both lists are sorted by name, so walk them side by side. */
static int diff_tables(Json *json, const Schema *a, const Schema *b)
{
    int i = 0, j = 0, changes = 0;
    while (i < a->ntables || j < b->ntables) {
        int order = i == a->ntables   ? 1
                    : j == b->ntables ? -1
                    : sqlite3_stricmp(a->tables[i].name, b->tables[j].name);
        if (order < 0) {
            report(json, '-', "table", a->tables[i++].name, NULL);
            changes++;
        } else if (order > 0) {
            report(json, '+', "table", b->tables[j++].name, NULL);
            changes++;
        } else {
            changes += diff_table(json, &a->tables[i++], &b->tables[j++]);
        }
    }
    return changes;
}

static int diff_objects(Json *json, const char *kind, const Object *a, int na,
                        const Object *b, int nb)
{
    int i = 0, j = 0, changes = 0;
    while (i < na || j < nb) {
        int order = i == na   ? 1
                    : j == nb ? -1
                              : sqlite3_stricmp(a[i].name, b[j].name);
        if (order < 0) {
            report(json, '-', kind, a[i++].name, NULL);
            changes++;
        } else if (order > 0) {
            report(json, '+', kind, b[j++].name, NULL);
            changes++;
        } else {
            if (!sql_same(a[i].sql, b[j].sql)) {
                report(json, '~', kind, a[i].name, NULL);
                changes++;
            }
            i++;
            j++;
        }
    }
    return changes;
}

/* Tables first, then columns, in the order they are renamed. */
static void report_renames(Json *json, const Renames *renames)
{
    for (int columns = 0; columns <= 1; columns++)
        for (int i = 0; i < renames->count; i++) {
            const Rename *x = &renames->list[i];
            if (!x->column != !columns)
                continue;
            Str name = {0};
            str_add(&name, x->table);
            if (x->column)
                str_addf(&name, ".%s", x->column);
            const char *kind = x->column ? "column" : "table";
            if (json) {
                json_open(json, NULL, '{');
                json_string(json, "change", "renamed");
                json_string(json, "kind", kind);
                json_string(json, "name", name.data);
                json_string(json, "to", x->to);
                json_close(json, '}');
            } else {
                printf("> %s %s -> %s\n", kind, name.data, x->to);
            }
            free(name.data);
        }
}

int cmd_diff(const Schema *before, const Schema *after,
             const Instructions *told, int as_json)
{
    Renames renames = {0};
    Schema renamed = {0};
    if (renames_parse(&renames, told->renames, told->nrenames, before,
                      after) != 0)
        return 2;
    if (renames.count && renames_apply(&renames, before, &renamed) != 0) {
        renames_free(&renames);
        return 2;
    }

    Json buffer = {0}, *json = as_json ? &buffer : NULL;
    if (json) {
        json_open(json, NULL, '{');
        json_open(json, "changes", '[');
    }
    report_renames(json, &renames);
    if (renames.count)
        before = &renamed;

    /* Separate statements: they report, so their order matters. */
    int changes = renames.count + diff_tables(json, before, after);
    changes += diff_objects(json, "view", before->views, before->nviews,
                            after->views, after->nviews);
    changes += diff_objects(json, "trigger", before->triggers,
                            before->ntriggers, after->triggers,
                            after->ntriggers);
    if (json) {
        json_close(json, ']');
        json_bool(json, "different", changes != 0);
        json_close(json, '}');
        json_print(json);
    } else if (!changes) {
        puts("no differences");
    }
    schema_free(&renamed);
    renames_free(&renames);
    return changes ? 1 : 0;
}
