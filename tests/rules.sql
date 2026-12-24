-- One of each mistake the other rules find.
CREATE TABLE codes (
    code  TEXT PRIMARY KEY,               -- accepts NULL
    label TEXT DEFAULT "none"             -- a string in double quotes
);
CREATE TABLE items (
    id    INTEGER PRIMARY KEY,
    code  INTEGER REFERENCES codes(code), -- numbers that point at text
    owner INTEGER NOT NULL REFERENCES owners(id) ON DELETE SET NULL,
    kind  TEXT CHECK ("kind" IN ("new", "used", "new")),
    note  TEXT COLLATE "nocase" CHECK (CAST("note" AS "TEXT") <> '')
);
CREATE TABLE owners (id INTEGER PRIMARY KEY);
-- mismatches that only SQLite's own rules show
CREATE TABLE twice (a TEXT NOT NULL, b TEXT NOT NULL, PRIMARY KEY (a, b, b));
CREATE TABLE words (w TEXT NOT NULL);
CREATE UNIQUE INDEX words_w ON words (w COLLATE NOCASE);
CREATE TABLE uses (
    a TEXT, b TEXT, w TEXT REFERENCES words (w),
    FOREIGN KEY (a, b) REFERENCES twice
);
CREATE INDEX uses_ab ON uses (a, b);
CREATE INDEX uses_w ON uses (w);
CREATE INDEX items_code ON items (code);
CREATE INDEX items_owner ON items (owner);
