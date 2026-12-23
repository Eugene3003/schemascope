#include "commands.h"
#include "json.h"
#include "util.h"

/* Printed width of UTF-8 text: characters, not bytes. */
static int width(const char *s)
{
    int n = 0;
    for (; *s; s++)
        n += (*s & 0xC0) != 0x80;
    return n;
}

static void add_padded(Str *line, const char *text, int target)
{
    str_add(line, text);
    for (int n = width(text); n < target; n++)
        str_add(line, " ");
}

/* Print a line without the spaces that padding left at its end. */
static void print_line(Str *line)
{
    char *s = str_take(line);
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ')
        s[--n] = '\0';
    puts(s);
    free(s);
}

static void show_columns(const Table *t)
{
    int name_width = 0, type_width = 0;
    for (int i = 0; i < t->ncolumns; i++) {
        int name = width(t->columns[i].name), type = width(t->columns[i].type);
        name_width = name > name_width ? name : name_width;
        type_width = type > type_width ? type : type_width;
    }

    for (int i = 0; i < t->ncolumns; i++) {
        const Column *c = &t->columns[i];
        Str line = {0};
        str_add(&line, "  ");
        add_padded(&line, c->name, name_width + 2);
        add_padded(&line, c->type, type_width + 2);
        char *attributes = column_attributes(t, c);
        str_add(&line, attributes);
        free(attributes);
        print_line(&line);
    }
}

static void show_table(const Table *t)
{
    const char *options = table_options(t);
    if (*options)
        printf("table %s (%s)\n", t->name, options);
    else
        printf("table %s\n", t->name);

    if (t->unreadable) {
        puts("  columns unknown: this SQLite cannot load the table's module");
        return;
    }
    show_columns(t);

    for (int i = 0; i < t->nkeys; i++) {
        char *key = foreign_key_text(&t->keys[i]);
        printf("  foreign key %s\n", key);
        free(key);
    }
    for (int i = 0; i < t->nindexes; i++) {
        const Index *ix = &t->indexes[i];
        if (ix->origin != 'u')
            continue;
        char *columns = index_columns(ix);
        printf("  unique %s\n", columns);
        free(columns);
    }
    for (int i = 0; i < t->nindexes; i++) {
        const Index *ix = &t->indexes[i];
        if (ix->origin != 'c')
            continue;
        char *columns = index_columns(ix);
        printf("  index %s %s%s%s\n", ix->name, columns,
               ix->unique ? " unique" : "", ix->partial ? " partial" : "");
        free(columns);
    }
}

static const char *plural(int n)
{
    return n == 1 ? "" : "s";
}

/* ---- the same as JSON ---- */

static void json_column(Json *j, const Column *c)
{
    json_open(j, NULL, '{');
    json_string(j, "name", c->name);
    json_string(j, "type", c->type);
    json_bool(j, "not_null", c->notnull);
    json_string(j, "default", c->dflt);
    json_number(j, "primary_key", c->pk);
    json_bool(j, "generated", c->generated);
    json_close(j, '}');
}

static void json_names(Json *j, const char *key, char **names, int count)
{
    json_open(j, key, '[');
    for (int i = 0; i < count; i++)
        json_string(j, NULL, names[i]); /* NULL: the primary key is meant */
    json_close(j, ']');
}

static void json_key(Json *j, const ForeignKey *fk)
{
    json_open(j, NULL, '{');
    json_names(j, "columns", fk->from, fk->ncolumns);
    json_string(j, "parent", fk->parent);
    json_names(j, "parent_columns", fk->to, fk->ncolumns);
    json_string(j, "on_delete", fk->on_delete);
    json_string(j, "on_update", fk->on_update);
    json_close(j, '}');
}

static void json_index(Json *j, const Index *ix)
{
    json_open(j, NULL, '{');
    json_string(j, "name", ix->name);
    json_string(j, "origin", ix->origin == 'c'   ? "create index"
                             : ix->origin == 'u' ? "unique constraint"
                                                 : "primary key");
    json_bool(j, "unique", ix->unique);
    json_bool(j, "partial", ix->partial);
    json_open(j, "columns", '[');
    for (int i = 0; i < ix->ncolumns; i++) {
        json_open(j, NULL, '{');
        json_string(j, "name", ix->columns[i].name); /* NULL: an expression */
        json_string(j, "collation", ix->columns[i].coll);
        json_bool(j, "descending", ix->columns[i].desc);
        json_close(j, '}');
    }
    json_close(j, ']');
    json_string(j, "sql", ix->sql);
    json_close(j, '}');
}

static void json_table(Json *j, const Table *t)
{
    json_open(j, NULL, '{');
    json_string(j, "name", t->name);
    json_bool(j, "without_rowid", t->without_rowid);
    json_bool(j, "strict", t->strict);
    json_bool(j, "virtual", t->is_virtual);
    json_open(j, "columns", '[');
    for (int i = 0; i < t->ncolumns; i++)
        json_column(j, &t->columns[i]);
    json_close(j, ']');
    json_open(j, "foreign_keys", '[');
    for (int i = 0; i < t->nkeys; i++)
        json_key(j, &t->keys[i]);
    json_close(j, ']');
    json_open(j, "indexes", '[');
    for (int i = 0; i < t->nindexes; i++)
        json_index(j, &t->indexes[i]);
    json_close(j, ']');
    json_string(j, "sql", t->sql);
    json_close(j, '}');
}

static void json_objects(Json *j, const char *key, const Object *objects,
                         int count)
{
    json_open(j, key, '[');
    for (int i = 0; i < count; i++) {
        json_open(j, NULL, '{');
        json_string(j, "name", objects[i].name);
        if (objects[i].on)
            json_string(j, "table", objects[i].on);
        json_string(j, "sql", objects[i].sql);
        json_close(j, '}');
    }
    json_close(j, ']');
}

static void show_json(const Schema *s)
{
    Json j = {0};
    json_open(&j, NULL, '{');
    json_open(&j, "tables", '[');
    for (int i = 0; i < s->ntables; i++)
        json_table(&j, &s->tables[i]);
    json_close(&j, ']');
    json_objects(&j, "views", s->views, s->nviews);
    json_objects(&j, "triggers", s->triggers, s->ntriggers);
    json_close(&j, '}');
    json_print(&j);
}

int cmd_show(const Schema *s, int json)
{
    if (json) {
        show_json(s);
        return 0;
    }
    for (int i = 0; i < s->ntables; i++) {
        if (i)
            puts("");
        show_table(&s->tables[i]);
    }
    if (s->ntables && (s->nviews || s->ntriggers))
        puts("");
    for (int i = 0; i < s->nviews; i++)
        printf("view %s\n", s->views[i].name);
    for (int i = 0; i < s->ntriggers; i++)
        printf("trigger %s on %s\n", s->triggers[i].name, s->triggers[i].on);

    if (s->ntables || s->nviews || s->ntriggers)
        puts("");
    printf("%d table%s, %d view%s, %d trigger%s\n", s->ntables,
           plural(s->ntables), s->nviews, plural(s->nviews), s->ntriggers,
           plural(s->ntriggers));
    return 0;
}
