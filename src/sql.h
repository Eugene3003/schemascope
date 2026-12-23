/* Just enough reading of SQL text to compare two definitions. */
#ifndef SCHEMASCOPE_SQL_H
#define SCHEMASCOPE_SQL_H

/* Skip white space and comments. */
const char *sql_skip_blank(const char *p);

/* SQL reduced to its tokens, so that layout, comments, letter case and quoted
 * names do not count as differences. The caller frees it. */
char *sql_normalize(const char *sql);

/* One entry between the parentheses of CREATE TABLE. */
typedef struct {
    char *name; /* the column, or NULL for a table constraint */
    char *text; /* the definition as written, on one line, safe to print */
    char *key;  /* the definition normalized, to compare with */
} Item;

/* Split CREATE TABLE into its entries. Returns how many. */
int sql_items(const char *create_table, Item **items);
void sql_free_items(Item *items, int count);

#endif
