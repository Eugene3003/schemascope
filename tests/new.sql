CREATE TABLE users (
    id         INTEGER PRIMARY KEY,
    email      TEXT NOT NULL UNIQUE,
    created_at TEXT DEFAULT CURRENT_TIMESTAMP
);
CREATE TABLE posts (
    id      INTEGER PRIMARY KEY,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    title   TEXT NOT NULL CHECK (title <> '')
);
CREATE INDEX posts_by_user ON posts (user_id, title);
CREATE INDEX posts_titled ON posts (title) WHERE title > 'a';
CREATE TABLE tags (name TEXT NOT NULL PRIMARY KEY);
CREATE VIEW titles AS SELECT id, title FROM posts;
CREATE TRIGGER posts_trim AFTER INSERT ON posts BEGIN
    UPDATE posts SET title = trim(title) WHERE id = new.id;
END;
