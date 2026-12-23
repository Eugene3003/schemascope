#include "json.h"

/* A comma unless this is the first member, a new line, and the name. */
static void start(Json *j, const char *key)
{
    if (j->depth) {
        char last = j->text.data[j->text.len - 1];
        if (last != '{' && last != '[')
            str_add(&j->text, ",");
        str_add(&j->text, "\n");
        for (int i = 0; i < j->depth; i++)
            str_add(&j->text, "  ");
    }
    if (key) {
        str_add_json(&j->text, key);
        str_add(&j->text, ": ");
    }
}

void json_open(Json *j, const char *key, char bracket)
{
    start(j, key);
    str_addn(&j->text, &bracket, 1);
    j->depth++;
}

void json_close(Json *j, char bracket)
{
    char last = j->text.data[j->text.len - 1];
    j->depth--;
    if (last != '{' && last != '[') {
        str_add(&j->text, "\n");
        for (int i = 0; i < j->depth; i++)
            str_add(&j->text, "  ");
    }
    str_addn(&j->text, &bracket, 1);
}

void json_string(Json *j, const char *key, const char *value)
{
    start(j, key);
    if (value)
        str_add_json(&j->text, value);
    else
        str_add(&j->text, "null");
}

void json_number(Json *j, const char *key, long long value)
{
    start(j, key);
    str_addf(&j->text, "%lld", value);
}

void json_bool(Json *j, const char *key, int value)
{
    start(j, key);
    str_add(&j->text, value ? "true" : "false");
}

void json_empty(Json *j, const char *key)
{
    json_open(j, key, '[');
    json_close(j, ']');
}

void json_print(Json *j)
{
    char *text = str_take(&j->text);
    puts(text);
    free(text);
    *j = (Json){0};
}
