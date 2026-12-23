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
CREATE INDEX items_code ON items (code);
CREATE INDEX items_owner ON items (owner);
