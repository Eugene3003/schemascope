#include "sql.h"

#include <ctype.h>
#include <sqlite3.h>

void sql_add_name(Str *out, const char *name)
{
    str_add(out, "\"");
    for (; *name; name++)
        str_addn(out, *name == '"' ? "\"\"" : name, *name == '"' ? 2 : 1);
    str_add(out, "\"");
}

size_t sql_statement_length(char *script)
{
    char *p = script;
    for (; *p; p++) {
        if (*p != ';')
            continue;
        char next = p[1];
        p[1] = '\0';
        int whole = sqlite3_complete(script); /* not inside a string or BEGIN */
        p[1] = next;
        if (whole)
            return (size_t)(p + 1 - script);
    }
    return (size_t)(p - script);
}

int sql_has_control(const char *sql)
{
    const unsigned char *p = (const unsigned char *)sql;
    for (; p && *p; p++)
        if ((*p < 0x20 && *p != '\t' && *p != '\n' && *p != '\r') ||
            *p == 0x7f || (p[0] == 0xc2 && p[1] >= 0x80 && p[1] <= 0x9f))
            return 1;
    return 0;
}

void sql_add_statement(Str *out, const char *sql)
{
    str_add(out, sql);
    str_add(out, strstr(sql, "--") ? "\n;\n" : ";\n");
}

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
const char *sql_token_end(const char *p)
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

int sql_parentheses_match(const char *sql)
{
    int depth = 0;
    for (const char *p = sql; depth >= 0 && *(p = sql_skip_blank(p));
         p = sql_token_end(p))
        depth += (*p == '(') - (*p == ')');
    return depth == 0;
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
        const char *next = sql_token_end(p);
        if (out.len)
            str_addn(&out, &(char){SQL_SEPARATOR}, 1); /* "a b" is not a b */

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

char *sql_unquote(const char *start, const char *end)
{
    Str name = {0};
    add_unquoted(&name, start, end);
    return str_take(&name);
}

char *sql_normalize(const char *sql)
{
    if (!sql)
        sql = "";
    return normalize(sql, sql + strlen(sql));
}

int sql_same(const char *a, const char *b)
{
    if (!a || !b)
        return a == b;
    char *x = sql_normalize(a), *y = sql_normalize(b);
    int same = strcmp(x, y) == 0;
    free(x);
    free(y);
    return same;
}

int sql_mentions(const char *sql, const char *name)
{
    Str lower = {0};
    add_lower(&lower, name, name + strlen(name));
    char *wanted = str_take(&lower), *text = sql_normalize(sql);
    size_t length = strlen(wanted);

    int found = 0;
    for (const char *t = text; t && !found;) {
        const char *end = strchr(t, SQL_SEPARATOR);
        size_t size = end ? (size_t)(end - t) : strlen(t);
        found = size == length && memcmp(t, wanted, length) == 0;
        t = end ? end + 1 : NULL;
    }
    free(wanted);
    free(text);
    return found;
}

/* The rules of https://sqlite.org/datatype3.html */
const char *sql_affinity(const char *type, int strict)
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

const char *sql_body(const char *create_table)
{
    const char *p = create_table;
    while (*(p = sql_skip_blank(p)) && *p != '(')
        p = sql_token_end(p);
    return p;
}

/* The same text on one line: comments gone, each gap a single space. */
static char *join(const char *p, const char *end)
{
    Str out = {0};
    const char *last = NULL;
    while ((p = sql_skip_blank(p)) < end && *p) {
        const char *next = sql_token_end(p);
        if (last && p != last)
            str_add(&out, " ");
        str_addn(&out, p, (size_t)(next - p));
        p = last = next;
    }
    return str_take(&out);
}

/* join() made safe to print. */
static char *tidy(const char *p, const char *end)
{
    char *text = join(p, end);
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
    const char *after_name = sql_token_end(p);
    item->sql = join(p, end);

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
        p = sql_token_end(p);
    }
    return count;
}

void sql_free_items(Item *items, int count)
{
    for (int i = 0; i < count; i++) {
        free(items[i].name);
        free(items[i].text);
        free(items[i].key);
        free(items[i].sql);
    }
    free(items);
}
