CREATE TABLE teams (id INTEGER PRIMARY KEY);
CREATE TABLE people (id INTEGER PRIMARY KEY, name TEXT NOT NULL DEFAULT 'x', team_id INTEGER REFERENCES teams(id), CHECK (name <> ''));
CREATE INDEX people_by_team ON people(team_id);
CREATE VIEW names AS SELECT name FROM people;
