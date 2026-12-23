#include "commands.h"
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

int cmd_show(const Schema *s)
{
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
