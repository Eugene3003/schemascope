CREATE TABLE users (
    id       INTEGER PRIMARY KEY,
    email    TEXT,
    nickname TEXT
);
CREATE TABLE sessions (
    id      TEXT PRIMARY KEY,
    user_id INTEGER REFERENCES users(id)
);
CREATE TABLE posts (
    id      INTEGER PRIMARY KEY,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    title   TEXT NOT NULL
);
CREATE INDEX posts_by_user ON posts (user_id);
CREATE INDEX posts_titled ON posts (title) WHERE title <> '';
CREATE VIEW titles AS SELECT title FROM posts;
