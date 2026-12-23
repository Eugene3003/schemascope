#include "sql.h"
#include "util.h"

#include <ctype.h>
#include <sqlite3.h>

const char *sql_skip_blank(const char *p)
{
    for (;;) {
        if (isspace((unsigned char)*p)) {
            p++;
        } else if (p[0] == '-' && p[1] == '-') {
            while (*p && *p != '\n')
                p++;
        } else if (p[0] == '/' && p[1] == '*') {
            const char *end = strstr(p + 2, "*/");
            p = end ? end + 2 : p + strlen(p);
        } else {
            return p;
        }
    }
}

static int is_word(unsigned char c)
{
    return isalnum(c) || c == '_' || c == '$' || c >= 0x80;
}

static int is_quote(char c)
{
    return c == '\'' || c == '"' || c == '`' || c == '[';
}

/* Where the token starting at p ends: a quoted text, a word or one symbol. */
static const char *token_end(const char *p)
{
    if (is_quote(*p)) {
        char close = *p == '[' ? ']' : *p;
        for (p++; *p; p++) {
            if (*p != close)
                continue;
            if (close == ']' || p[1] != close)
                return p + 1;
            p++; /* a doubled quote stands for one */
        }
        return p;
    }
    if (is_word((unsigned char)*p)) {
        while (is_word((unsigned char)*p))
            p++;
        return p;
    }
    return p + 1;
}

static void add_lower(Str *s, const char *p, const char *end)
{
    for (; p < end; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        str_addn(s, &c, 1);
    }
}

/* The text of a quoted name: no quotes, doubled quotes made single. */
static void add_unquoted(Str *s, const char *p, const char *end)
{
    char close = *p == '[' ? ']' : *p;
    for (p++; p < end; p++) {
        if (*p == close && (close == ']' || p[1] != close))
            break;
        if (*p == close)
            p++;
        str_addn(s, p, 1);
    }
}

static char *normalize(const char *p, const char *end)
{
    Str out = {0};
    while ((p = sql_skip_blank(p)) < end && *p) {
        const char *next = token_end(p);
        if (out.len)
            str_add(&out, "\x1f"); /* keeps "a b" apart from a b */

        if (*p == '\'') { /* a string value: keep it exactly */
            str_addn(&out, p, (size_t)(next - p));
        } else if (is_quote(*p)) {
            Str name = {0};
            add_unquoted(&name, p, next);
            char *text = str_take(&name);
            add_lower(&out, text, text + strlen(text));
            free(text);
        } else {
            add_lower(&out, p, next);
        }
        p = next;
    }
    return str_take(&out);
}

char *sql_normalize(const char *sql)
{
    if (!sql)
        sql = "";
    return normalize(sql, sql + strlen(sql));
}

/* The same text on one line: comments gone, each gap a single space. */
static char *tidy(const char *p, const char *end)
{
    Str out = {0};
    const char *last = NULL;
    while ((p = sql_skip_blank(p)) < end && *p) {
        const char *next = token_end(p);
        if (last && p != last)
            str_add(&out, " ");
        str_addn(&out, p, (size_t)(next - p));
        p = last = next;
    }
    char *text = str_take(&out);
    char *safe = xstrclean(text);
    free(text);
    return safe;
}

static int is_constraint(const char *p, const char *end)
{
    static const char *const words[] = {"constraint", "primary", "unique",
                                        "check", "foreign"};
    size_t length = (size_t)(end - p);
    for (size_t i = 0; i < sizeof words / sizeof *words; i++)
        if (strlen(words[i]) == length &&
            sqlite3_strnicmp(p, words[i], (int)length) == 0)
            return 1;
    return 0;
}

static void add_item(const char *p, const char *end, Item **items, int *count)
{
    p = sql_skip_blank(p);
    if (p >= end)
        return;
    Item *item = PUSH(*items, *count);
    const char *after_name = token_end(p);

    if (is_constraint(p, after_name)) {
        item->text = tidy(p, end);
        item->key = normalize(p, end);
        return;
    }
    if (is_quote(*p)) {
        Str name = {0};
        add_unquoted(&name, p, after_name);
        char *raw = str_take(&name);
        item->name = xstrclean(raw);
        free(raw);
    } else {
        Str name = {0};
        str_addn(&name, p, (size_t)(after_name - p));
        char *raw = str_take(&name);
        item->name = xstrclean(raw);
        free(raw);
    }
    item->text = tidy(after_name, end);
    item->key = normalize(after_name, end);
}

int sql_items(const char *create_table, Item **items)
{
    *items = NULL;
    int count = 0, depth = 0;
    const char *start = NULL;
    const char *p = create_table ? create_table : "";

    while (*(p = sql_skip_blank(p))) {
        if (*p == '(' && ++depth == 1) {
            start = p + 1;
        } else if (*p == ')' && --depth == 0) {
            add_item(start, p, items, &count);
            break;
        } else if (*p == ',' && depth == 1) {
            add_item(start, p, items, &count);
            start = p + 1;
        }
        p = token_end(p);
    }
    return count;
}

void sql_free_items(Item *items, int count)
{
    for (int i = 0; i < count; i++) {
        free(items[i].name);
        free(items[i].text);
        free(items[i].key);
    }
    free(items);
}
