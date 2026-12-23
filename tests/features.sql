-- A bit of everything, for `show`.
CREATE TABLE authors (
    id    INTEGER PRIMARY KEY,
    name  TEXT NOT NULL UNIQUE,
    born  INTEGER
);

CREATE TABLE books (
    author_id INTEGER NOT NULL REFERENCES authors(id) ON DELETE CASCADE,
    title     TEXT NOT NULL,
    price     INTEGER DEFAULT 0,
    label     TEXT GENERATED ALWAYS AS (upper(title)) VIRTUAL,
    PRIMARY KEY (author_id, title)
) WITHOUT ROWID;

CREATE INDEX books_by_price ON books (price DESC) WHERE price > 0;
CREATE INDEX books_by_title ON books (title COLLATE NOCASE);
CREATE INDEX books_by_length ON books (length(title));

CREATE TABLE settings (key TEXT PRIMARY KEY, value ANY) STRICT;

CREATE VIRTUAL TABLE notes USING fts5(body);

CREATE VIEW cheap_books AS SELECT title FROM books WHERE price < 10;

CREATE TRIGGER authors_gone AFTER DELETE ON authors BEGIN
    DELETE FROM settings WHERE key = 'author:' || old.id;
END;
