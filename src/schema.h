/* The schema of one database, read into memory. */
#ifndef SCHEMASCOPE_SCHEMA_H
#define SCHEMASCOPE_SCHEMA_H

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
} Schema;

/* Read a database file or an SQL script. Returns 0, or -1 after saying why.
 * Tables, views, triggers and indexes come sorted by name. */
int schema_load(const char *path, Schema *s);
void schema_free(Schema *s);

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
