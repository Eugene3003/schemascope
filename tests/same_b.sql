-- The same schema as same_a.sql, written differently.
create table "teams" (
    id integer primary key
);
create table [people] (
    `id`    integer primary key, -- a comment
    "name"  text not null default 'x',
    team_id integer references "teams" (id), /* another comment */
    check ("name" <> '')
);
create index people_by_team on "people" ("team_id");
create view names as
    select name
    from people;
