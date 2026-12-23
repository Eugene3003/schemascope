-- Nothing here should be reported.
CREATE TABLE teams (id INTEGER PRIMARY KEY, name TEXT NOT NULL UNIQUE);
CREATE TABLE members (
    team_id INTEGER NOT NULL REFERENCES teams(id),
    email   TEXT NOT NULL,
    PRIMARY KEY (team_id, email)
);
CREATE TABLE profiles (
    team_id INTEGER PRIMARY KEY REFERENCES teams,
    bio     TEXT
);
CREATE TABLE tasks (
    id      INTEGER PRIMARY KEY,
    team_id INTEGER NOT NULL,
    email   TEXT NOT NULL,
    FOREIGN KEY (team_id, email) REFERENCES members(team_id, email)
);
CREATE INDEX tasks_by_member ON tasks (email, team_id);
