/* The schema of one database, read into memory. */
#ifndef SCHEMASCOPE_SCHEMA_H
#define SCHEMASCOPE_SCHEMA_H

#include <sqlite3.h>

typedef struct {
    char *name;
    char *type; /* declared type, "" if none */
    char *dflt; /* default expression, or NULL */
    int notnull;
    int pk; /* position in the primary key, 0 if not part of it */
    int generated;
} Column;

typedef struct {
    char *name; /* NULL when the index is on an expression */
    char *coll;
    int desc;
} IndexColumn;

typedef struct {
    char *name;
    char *sql;   /* NULL for the indexes SQLite makes itself */
    char origin; /* 'c' CREATE INDEX, 'u' UNIQUE, 'p' PRIMARY KEY */
    int unique;
    int partial;
    IndexColumn *columns;
    int ncolumns;
} Index;

typedef struct {
    char *parent;
    char **from;
    char **to; /* entries are NULL when the parent's primary key is meant */
    int ncolumns;
    char *on_update;
    char *on_delete;
} ForeignKey;

typedef struct {
    char *name;
    char *sql;
    int without_rowid;
    int strict;
    int is_virtual;
    int unreadable; /* SQLite cannot describe its columns */
    int order;      /* place in the database: the order of creation */
    Column *columns;
    int ncolumns;
    Index *indexes;
    int nindexes;
    ForeignKey *keys;
    int nkeys;
} Table;

typedef struct { /* a view or a trigger */
    char *name;
    char *on; /* the table a trigger belongs to; NULL for a view */
    char *sql;
    int order;
} Object;

typedef struct {
    Table *tables;
    int ntables;
    Object *views;
    int nviews;
    Object *triggers;
    int ntriggers;
    int control_names; /* a name holds control characters, shown here as ? */
} Schema;

/* 1: a database file (an empty file is an empty database), 0: something else,
 * -1: it cannot be read, and the reason has been printed. */
int schema_file_is_database(const char *path);

/* Open a database file read-only, or run an SQL script into a database in
 * memory. NULL after saying why. */
sqlite3 *schema_open(const char *path);

/* Run an SQL script into a database in memory, with `name` for its messages.
 * The text is written to and put back. NULL after saying why. */
sqlite3 *schema_open_script(const char *name, char *script);

/* Read the schema of an open database; `path` is only used in messages.
 * Returns 0, or -1 after saying why. Tables, views, triggers and indexes come
 * sorted by name. */
int schema_read(sqlite3 *db, const char *path, Schema *s);

/* Both of the above, then close. */
int schema_load(const char *path, Schema *s);
void schema_free(Schema *s);

/* Can every definition be copied into a script as it is? A database that was
 * edited by hand can hold text that would do something else there. */
int schema_is_safe_to_write(const Schema *s);

/* Make the tables and indexes of a schema again in a database in memory, and
 * with `views` its views and triggers too. NULL with *why to be freed. */
sqlite3 *schema_rebuild(const Schema *s, int views, char **why);

/* The tables, views or triggers in the order they were made. The caller frees
 * the list. */
const Table **schema_tables_in_order(const Schema *s);
const Object **schema_objects_in_order(const Object *objects, int count);

const Table *schema_table(const Schema *s, const char *name);
const Column *table_column(const Table *t, const char *name);
int table_pk_columns(const Table *t);
/* The INTEGER PRIMARY KEY column that is the row id, or NULL. */
const Column *table_rowid_column(const Table *t);
/* An index made with CREATE INDEX, or NULL. */
const Index *table_index(const Table *t, const char *name);

/* Text forms shared by the commands. */
const char *table_options(const Table *t); /* "strict", "virtual", ... or "" */

/* The caller frees these. */
char *column_attributes(const Table *t, const Column *c); /* "not null, ..." */
char *index_columns(const Index *ix);                     /* "(a, b desc)" */
char *foreign_key_text(const ForeignKey *fk);             /* "(a) -> t(b)" */

#endif
