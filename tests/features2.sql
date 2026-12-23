-- features.sql after a round of changes, for `migrate`.
CREATE TABLE authors (
    id      INTEGER PRIMARY KEY,
    name    TEXT NOT NULL UNIQUE,
    born    INTEGER CHECK (born > 0),
    country TEXT
);
CREATE TABLE books (
    author_id INTEGER NOT NULL REFERENCES authors(id) ON DELETE CASCADE,
    title     TEXT NOT NULL,
    price     INTEGER NOT NULL DEFAULT 0,
    label     TEXT GENERATED ALWAYS AS (lower(title)) VIRTUAL,
    PRIMARY KEY (author_id, title)
) WITHOUT ROWID;
CREATE INDEX books_by_price ON books (price) WHERE price > 10;
CREATE TABLE settings (key TEXT PRIMARY KEY, value ANY, changed INTEGER) STRICT;
CREATE VIRTUAL TABLE notes USING fts5(body);
CREATE VIEW cheap_books AS SELECT title, price FROM books WHERE price < 20;
CREATE VIEW cheapest AS SELECT * FROM cheap_books ORDER BY price LIMIT 1;
CREATE TRIGGER authors_gone AFTER DELETE ON authors BEGIN
    DELETE FROM settings WHERE key = 'author:' || old.id;
END;
