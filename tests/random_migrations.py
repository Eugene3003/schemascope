"""Random schemas with rows, random changes, renames and values to fill in,
then `check` and `migrate`.

    python tests/random_migrations.py ./schemascope [cases] [first seed]

For every case: `check` says whether the data fits without touching the
database, and running the script of `migrate`, or `apply`, agrees with it. A migration that
succeeds leaves no difference and keeps every row and column it should. One
that fails changes nothing, for a reason the data really can cause.

Needs the sqlite3 command. A failing case stays on disk for a closer look.
"""
import collections
import copy
import json
import os
import random
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile

TABLES = ["ventas", "ciudad", "año", "mi tabla", "pedido"]
COLUMNS = ["id", "nombre", "precio", "código", "nota", "total", "a b", "order"]
# names that only a rename brings in
NEW_TABLES = ["cliente", "orden 2024"]
NEW_COLUMNS = ["fecha", "clave", "monto", "detalle largo"]
TYPES = ["INTEGER", "TEXT", "REAL", "BLOB", "", "NUMERIC", "VARCHAR(10)", "INT"]
STRICT_TYPES = ["INTEGER", "TEXT", "REAL", "BLOB", "ANY", "INT"]

# a line of `check` saying that data is deleted or altered
LOSS = re.compile(r"^(deleted|replaced|changed): .*?\b[1-9]\d* (row|value)s?\b",
                  re.MULTILINE)

# what a refused migration may say: each is something the rows can cause
EXPECTED = ("NOT NULL constraint failed", "UNIQUE constraint failed",
            "CHECK constraint failed", "datatype mismatch", "cannot store",
            "broken_foreign_keys")


def q(name):
    return '"' + name.replace('"', '""') + '"'


# ---- schemas, as data that can be changed and written out ----

def new_column(name, rng):
    return dict(
        name=name,
        type=rng.choice(TYPES),
        notnull=rng.random() < 0.15,
        default=rng.choice([None] * 6 + ["0", "'x'", "'ñ; -- no'", "NULL", "-1",
                                         "CURRENT_TIMESTAMP", "(1+1)"]),
        unique=rng.random() < 0.06,
        check=rng.random() < 0.06,
        nocase=rng.random() < 0.08,
        gen=None,
        fk=None,
    )


def new_table(name, rng, others):
    cols = [new_column(n, rng)
            for n in rng.sample(COLUMNS[1:], rng.randint(1, 4))]
    pk = rng.choice(["none", "rowid", "rowid", "auto", "text", "pair"])
    if pk in ("rowid", "auto"):
        ident = new_column("id", rng)
        ident.update(type="INTEGER", default=None, unique=False, notnull=False,
                     check=False, nocase=False, ident=True)
        cols.insert(0, ident)
    if others and rng.random() < 0.3:
        col = rng.choice([c for c in cols if c["name"] != "id"] or cols)
        col["fk"] = (rng.choice(others), rng.choice(["", " ON DELETE CASCADE"]))
    if rng.random() < 0.12 and len(cols) > 1:
        source = cols[0]["name"]
        extra = [n for n in COLUMNS[1:] if n not in [c["name"] for c in cols]]
        g = new_column(rng.choice(extra), rng)
        g.update(gen=(rng.choice(["VIRTUAL", "STORED"]), source), default=None,
                 unique=False, notnull=False, check=False)
        cols.append(g)
    return dict(name=name, cols=cols, pk=pk,
                without_rowid=rng.random() < 0.12,
                strict=rng.random() < 0.1,
                table_unique=rng.random() < 0.1,
                table_check=rng.random() < 0.08,
                conflict=rng.choice([""] * 6 + [" ON CONFLICT REPLACE",
                                                " ON CONFLICT IGNORE"]))


def new_index(tables, rng, number):
    t = rng.choice(list(tables.values()))
    names = [c["name"] for c in t["cols"]]
    cols = rng.sample(names, min(len(names), rng.randint(1, 2)))
    return dict(name="ix%d" % number, table=t["name"], cols=cols,
                unique=rng.random() < 0.12, partial=rng.random() < 0.15)


def new_schema(rng):
    tables = {}
    for name in rng.sample(TABLES, rng.randint(1, 3)):
        tables[name] = new_table(name, rng, list(tables))
    s = dict(tables=tables, indexes=[], views=[], triggers=[])
    for i in range(rng.randint(0, 3)):
        s["indexes"].append(new_index(tables, rng, i))
    for i in range(rng.choice([0, 0, 1, 2])):
        source = rng.choice(list(tables))
        s["views"].append(dict(name="v%d" % i, source=source, width=2))
    if len(s["views"]) == 2 and rng.random() < 0.5:
        s["views"][1]["source"] = "v0"
    for i in range(rng.choice([0, 0, 1, 2])):
        s["triggers"].append(dict(
            name="tg%d" % i, table=rng.choice(list(tables)),
            event=rng.choice(["INSERT", "DELETE", "UPDATE"]),
            body=rng.randint(0, 9)))
    return s


def mutate(s, rng):
    tables = s["tables"]
    for _ in range(rng.randint(1, 4)):
        kind = rng.choice([
            "add_col", "add_col", "add_col", "drop_col", "type", "notnull",
            "default", "unique", "check", "fk", "new_table", "drop_table",
            "index", "drop_index", "view", "trigger", "drop_trigger", "rowid",
            "strict", "reorder", "table_unique", "table_check", "pk",
            "conflict",
        ])
        if not tables:
            kind = "new_table"
        t = rng.choice(list(tables.values())) if tables else None
        if kind == "add_col":
            used = [c["name"] for c in t["cols"]]
            free = [n for n in COLUMNS if n not in used]
            if free:
                c = new_column(rng.choice(free), rng)
                at = (len(t["cols"]) if rng.random() < 0.75
                      else rng.randrange(len(t["cols"]) + 1))
                if rng.random() < 0.1:
                    c.update(gen=("VIRTUAL", t["cols"][0]["name"]),
                             default=None)
                t["cols"].insert(at, c)
        elif kind == "drop_col" and len(t["cols"]) > 1:
            t["cols"].remove(rng.choice(t["cols"]))
        elif kind == "type":
            rng.choice(t["cols"])["type"] = rng.choice(TYPES)
        elif kind == "notnull":
            c = rng.choice(t["cols"])
            c["notnull"] = not c["notnull"]
        elif kind == "default":
            rng.choice(t["cols"])["default"] = rng.choice(
                [None, "5", "'y'", "'a''b'"])
        elif kind == "unique":
            c = rng.choice(t["cols"])
            c["unique"] = not c["unique"]
        elif kind == "check":
            c = rng.choice(t["cols"])
            c["check"] = not c["check"]
        elif kind == "fk":
            c = rng.choice(t["cols"])
            c["fk"] = None if c["fk"] else (rng.choice(list(tables)), "")
        elif kind == "new_table":
            free = [n for n in TABLES if n not in tables]
            if free:
                name = rng.choice(free)
                tables[name] = new_table(name, rng, list(tables))
        elif kind == "drop_table" and len(tables) > 1:
            del tables[t["name"]]
        elif kind == "index":
            number = rng.randint(0, 5)
            s["indexes"] = [i for i in s["indexes"]
                            if i["name"] != "ix%d" % number]
            s["indexes"].append(new_index(tables, rng, number))
        elif kind == "drop_index" and s["indexes"]:
            s["indexes"].remove(rng.choice(s["indexes"]))
        elif kind == "view":
            if s["views"] and rng.random() < 0.6:
                v = rng.choice(s["views"])
                v["width"] = rng.randint(1, 3)
            else:
                s["views"].append(dict(name="v%d" % rng.randint(2, 4),
                                       source=rng.choice(list(tables)),
                                       width=1))
        elif kind == "trigger":
            name = "tg%d" % rng.randint(0, 3)
            s["triggers"] = [x for x in s["triggers"] if x["name"] != name]
            s["triggers"].append(dict(name=name, table=t["name"],
                                      event="INSERT",
                                      body=rng.randint(10, 19)))
        elif kind == "drop_trigger" and s["triggers"]:
            s["triggers"].remove(rng.choice(s["triggers"]))
        elif kind == "rowid":
            t["without_rowid"] = not t["without_rowid"]
        elif kind == "strict":
            t["strict"] = not t["strict"]
        elif kind == "reorder":
            rng.shuffle(t["cols"])
        elif kind == "table_unique":
            t["table_unique"] = not t["table_unique"]
        elif kind == "table_check":
            t["table_check"] = not t["table_check"]
        elif kind == "pk":
            t["pk"] = rng.choice(["none", "rowid", "auto", "text", "pair"])
        elif kind == "conflict":
            t["conflict"] = rng.choice(
                ["", " ON CONFLICT REPLACE", " ON CONFLICT IGNORE"])


def rename(s, rng):
    """Rename a few columns and tables of s. Returns the new names by the old:
    {table: name} and {(table, column): name}."""
    tables, columns = {}, {}
    if rng.random() < 0.3:
        for _ in range(rng.choice([1, 1, 2])):
            t = rng.choice(list(s["tables"].values()))
            c = rng.choice(t["cols"])
            old = c["name"]
            used = [x["name"] for x in t["cols"]]
            free = [n for n in NEW_COLUMNS if n not in used]
            if old in NEW_COLUMNS or not free:
                continue
            new = columns[(t["name"], old)] = rng.choice(free)
            c["name"] = new
            for i in s["indexes"]:
                if i["table"] == t["name"]:
                    i["cols"] = [new if x == old else x for x in i["cols"]]
            for x in t["cols"]:
                if x["gen"] and x["gen"][1] == old:
                    x["gen"] = (x["gen"][0], new)
    if rng.random() < 0.15:
        old = rng.choice(list(s["tables"]))
        free = [n for n in NEW_TABLES if n not in s["tables"]]
        if free:
            new = tables[old] = rng.choice(free)
            t = s["tables"].pop(old)
            t["name"] = new
            s["tables"][new] = t
            for i in s["indexes"] + s["triggers"]:
                if i["table"] == old:
                    i["table"] = new
            for v in s["views"]:
                if v["source"] == old:
                    v["source"] = new
            for other in s["tables"].values():
                for c in other["cols"]:
                    if c["fk"] and c["fk"][0] == old:
                        c["fk"] = (new, c["fk"][1])
    return tables, columns


def still_renamed(s, tables, columns):
    """Drop the renames that later changes undid; returns the arguments."""
    specs = []
    for old, new in list(tables.items()):
        if new in s["tables"]:
            specs += ["--rename", "%s=%s" % (old, new)]
        else:
            del tables[old]
    for (table, old), new in list(columns.items()):
        t = s["tables"].get(tables.get(table, table))
        if t and new in [c["name"] for c in t["cols"]]:
            specs += ["--rename", "%s.%s=%s" % (table, old, new)]
        else:
            del columns[(table, old)]
    return specs


LITERALS = {"INTEGER": "7", "INT": "7", "REAL": "1.5", "BLOB": "x'00ff'"}


def fill_columns(old, new, tables, columns, rng):
    """Give some columns of the new schema values with --set. Returns the
    arguments, and {(table, column): literal} for those given a constant."""
    args, constants = [], {}
    was = {new_name: old_name for old_name, new_name in tables.items()}
    for name, t in new["tables"].items():
        source = old["tables"].get(was.get(name, name))
        if not source:
            continue
        readable = [columns.get((source["name"], c["name"]), c["name"])
                    for c in source["cols"] if not c["gen"]]
        for c in t["cols"]:
            if c["gen"] or c.get("ident"):
                continue
            needed = (c["name"] not in readable and c["notnull"]
                      and c["default"] is None)
            if rng.random() >= (0.6 if needed else 0.03):
                continue
            kind = c["type"]
            if t["strict"] and kind not in STRICT_TYPES:
                kind = "TEXT"
            if rng.random() < 0.4:
                cast = kind if kind in ("INTEGER", "REAL", "BLOB") else "TEXT"
                value = "CAST(coalesce(%s, 0) AS %s)" % (
                    q(rng.choice(readable)), cast)
            else:
                value = LITERALS.get(kind, "'relleno'")
                constants[(name, c["name"])] = (kind, value)
            args += ["--set", "%s.%s=%s" % (name, c["name"], value)]
    return args, constants


def stored(kind, literal):
    """What a column of this type holds after being given the literal."""
    db = sqlite3.connect(":memory:")
    db.execute("CREATE TABLE t(v %s)" % kind)
    db.execute("INSERT INTO t VALUES (%s)" % literal)
    value = db.execute("SELECT v FROM t").fetchone()[0]
    db.close()
    return value


def not_filled(after, constants):
    """A column given a constant that some row does not hold, or None."""
    for (table, column), (kind, literal) in constants.items():
        wanted = stored(kind, literal)
        for row in after[table]["rows"]:
            if row[column] != wanted:
                return "%s.%s holds %r, not %r" % (table, column, row[column],
                                                  wanted)
    return None


def primary_key(t):
    """(column names, autoincrement) for this table as it can be written."""
    names = [c["name"] for c in t["cols"] if not c["gen"]]
    ident = next((c["name"] for c in t["cols"] if c.get("ident")), None)
    if t["pk"] in ("rowid", "auto") and ident:
        return [ident], t["pk"] == "auto" and not t["without_rowid"]
    if t["pk"] == "text" and names:
        return [names[-1]], False
    if t["pk"] == "pair" and len(names) > 1:
        return names[:2], False
    return [], False


def render_table(s, t):
    pk, auto = primary_key(t)
    names = [c["name"] for c in t["cols"]]
    parts = []
    for c in t["cols"]:
        ctype = c["type"]
        if t["strict"] and ctype not in STRICT_TYPES:
            ctype = "TEXT"
        if pk == [c["name"]] and c.get("ident") and t["pk"] != "text":
            ctype = "INTEGER"
        text = q(c["name"]) + (" " + ctype if ctype else "")
        if pk == [c["name"]]:
            text += " PRIMARY KEY"
            if auto and ctype == "INTEGER":
                text += " AUTOINCREMENT"
        if c["gen"]:
            usable = [x["name"] for x in t["cols"] if not x["gen"]]
            source = c["gen"][1]
            if source not in usable:
                source = usable[0] if usable else None
            if source:
                text += " GENERATED ALWAYS AS (%s) %s" % (q(source),
                                                          c["gen"][0])
        if c["notnull"]:
            text += " NOT NULL"
        if c["default"] is not None and not c["gen"]:
            text += " DEFAULT " + c["default"]
        if c["unique"]:
            text += " UNIQUE" + t["conflict"]
        if c["check"]:
            text += " CHECK (length(%s) < 40)" % q(c["name"])
        if c["nocase"]:
            text += " COLLATE NOCASE"
        if c["fk"] and c["fk"][0] in s["tables"]:
            parent = s["tables"][c["fk"][0]]
            ppk, _ = primary_key(parent)
            if len(ppk) == 1:
                text += " REFERENCES %s(%s)%s" % (
                    q(parent["name"]), q(ppk[0]), c["fk"][1])
        parts.append(text)
    if len(pk) > 1:
        parts.append("PRIMARY KEY (%s)" % ", ".join(map(q, pk)))
    if t["table_unique"] and len(names) > 1:
        parts.append("UNIQUE (%s, %s)%s" % (q(names[0]), q(names[1]),
                                            t["conflict"]))
    if t["table_check"]:
        parts.append("CHECK (%s IS NOT 'nunca')" % q(names[0]))
    options = []
    if t["without_rowid"] and pk:
        options.append("WITHOUT ROWID")
    if t["strict"]:
        options.append("STRICT")
    return "CREATE TABLE %s (\n    %s\n)%s;" % (
        q(t["name"]), ",\n    ".join(parts),
        " " + ", ".join(options) if options else "")


def render(s):
    out = [render_table(s, t) for t in s["tables"].values()]

    for i in s["indexes"]:
        t = s["tables"].get(i["table"])
        if not t:
            continue
        have = [x["name"] for x in t["cols"]]
        cols = [c for c in i["cols"] if c in have]
        if not cols:
            continue
        where = " WHERE %s IS NOT NULL" % q(cols[0]) if i["partial"] else ""
        out.append("CREATE %sINDEX %s ON %s (%s)%s;" % (
            "UNIQUE " if i["unique"] else "", i["name"], q(t["name"]),
            ", ".join(map(q, cols)), where))

    made = {}
    for v in s["views"]:
        if v["source"] in s["tables"]:
            cols = [c["name"] for c in s["tables"][v["source"]]["cols"]]
        elif v["source"] in made:
            cols = made[v["source"]]
        else:
            continue
        if v["name"] in made:
            continue
        made[v["name"]] = cols[: v["width"]]
        out.append("CREATE VIEW %s AS SELECT %s FROM %s;" % (
            v["name"], ", ".join(map(q, made[v["name"]])), q(v["source"])))

    done = set()
    for g in s["triggers"]:
        t = s["tables"].get(g["table"])
        if not t or g["name"] in done:
            continue
        done.add(g["name"])
        out.append(
            "CREATE TRIGGER %s AFTER %s ON %s BEGIN\n    SELECT %d; -- ;\nEND;"
            % (g["name"], g["event"], q(t["name"]), g["body"]))
    return "\n".join(out) + "\n"


# ---- databases ----

def valid(sql):
    db = sqlite3.connect(":memory:")
    try:
        db.executescript(sql)
        views = db.execute("SELECT name FROM sqlite_master WHERE type='view'")
        for (name,) in views.fetchall():
            db.execute("SELECT * FROM " + q(name)).fetchall()
        return True
    except sqlite3.Error:
        return False
    finally:
        db.close()


def fill(path, rng):
    db = sqlite3.connect(path, isolation_level=None)
    tables = [r[0] for r in db.execute(
        "SELECT name FROM sqlite_master "
        "WHERE type='table' AND name NOT LIKE 'sqlite_%'")]
    for t in tables:
        cols = [r[1] for r in db.execute("PRAGMA table_xinfo(%s)" % q(t))
                if r[6] == 0]
        for _ in range(rng.choice([0, 1, 4, 8])):
            values = []
            for c in cols:
                if c == "id":
                    values.append(rng.choice([None, None, rng.randint(1, 50)]))
                else:
                    values.append(rng.choice([
                        None, 1, 2, 3, rng.randint(1, 1000), "007", "ñandú",
                        "x", "palabra%d" % rng.randint(1, 1000), 2.5,
                        b"\x00\x01", ""]))
            try:
                db.execute("INSERT OR IGNORE INTO %s (%s) VALUES (%s)" % (
                    q(t), ", ".join(map(q, cols)),
                    ", ".join("?" * len(cols))), values)
            except sqlite3.Error:
                pass
    # leave gaps in the row ids
    for t in tables:
        try:
            db.execute("DELETE FROM %s WHERE rowid IN "
                       "(SELECT rowid FROM %s ORDER BY random() LIMIT 1)"
                       % (q(t), q(t)))
        except sqlite3.Error:
            pass
    db.close()


def describe(path):
    """Each table: its columns (name, type, hidden), rowid or not, and rows."""
    db = sqlite3.connect(path)
    result = {}
    for name, sql in db.execute(
            "SELECT name, sql FROM sqlite_master "
            "WHERE type='table' AND name NOT LIKE 'sqlite_%'").fetchall():
        info = db.execute("PRAGMA table_xinfo(%s)" % q(name)).fetchall()
        cols = {r[1]: dict(type=r[2].upper(), hidden=r[6], pk=r[5])
                for r in info}
        without = db.execute("SELECT wr FROM pragma_table_list WHERE name=?",
                             (name,)).fetchone()[0]
        select = [] if without else ["_rowid_ AS __rowid"]
        cursor = db.execute("SELECT %s FROM %s" % (
            ", ".join(select + [q(c) for c in cols]), q(name)))
        keys = [d[0] for d in cursor.description]
        rows = [dict(zip(keys, r)) for r in cursor.fetchall()]
        result[name] = dict(cols=cols, without=without, rows=rows,
                            strict="STRICT" in sql.rsplit(")", 1)[-1])
    db.close()
    return result


def everything(path):
    db = sqlite3.connect(path)
    schema = db.execute("SELECT type, name, sql FROM sqlite_master "
                        "ORDER BY type, name").fetchall()
    data = []
    for kind, name, _ in schema:
        if kind == "table":
            rows = db.execute("SELECT * FROM " + q(name)).fetchall()
            data.append((name, sorted(map(repr, rows))))
    db.close()
    return schema, data


def affinity(kind, strict):
    if strict and kind == "ANY":
        return "blob"
    if "INT" in kind:
        return "integer"
    if any(w in kind for w in ("CHAR", "CLOB", "TEXT")):
        return "text"
    if not kind or "BLOB" in kind:
        return "blob"
    if any(w in kind for w in ("REAL", "FLOA", "DOUB")):
        return "real"
    return "numeric"


def rowid_column(t):
    pk = [n for n, c in t["cols"].items() if c["pk"]]
    if not t["without"] and len(pk) == 1 and t["cols"][pk[0]]["type"] == "INTEGER":
        return pk[0]
    return None


def as_renamed(before, tables, columns):
    """The description of the old database under its new names."""
    result = {}
    for name, t in before.items():
        names = {c: columns.get((name, c), c) for c in t["cols"]}
        result[tables.get(name, name)] = dict(
            t,
            cols={names[c]: v for c, v in t["cols"].items()},
            rows=[{names.get(k, k): v for k, v in r.items()}
                  for r in t["rows"]])
    return result


def lost(before, after, filled):
    """The reason the data did not survive, or None. Columns in `filled` were
    given new values."""
    for name, old in before.items():
        new = after.get(name)
        if new is None:
            continue
        shared = [c for c in old["cols"]
                  if c in new["cols"] and new["cols"][c]["hidden"] == 0]
        if not shared:
            continue
        if len(old["rows"]) != len(new["rows"]):
            return "%s: %d rows became %d" % (name, len(old["rows"]),
                                              len(new["rows"]))
        same = [c for c in shared
                if (name, c) not in filled
                and affinity(new["cols"][c]["type"], new["strict"]) in
                ("blob", affinity(old["cols"][c]["type"], old["strict"]))]
        ident = rowid_column(new)
        keep_ids = (not old["without"] and not new["without"]
                    and (ident is None or ident not in old["cols"]
                         or ident == rowid_column(old)))
        keys = (["__rowid"] if keep_ids else []) + same
        if ident in same and ident != rowid_column(old):
            continue  # NULLs there are given numbers, which is what was asked

        def pick(rows):
            return sorted(repr([r[k] for k in keys]) for r in rows)

        if pick(old["rows"]) != pick(new["rows"]):
            return "%s: values changed in %s\n%s\n%s" % (
                name, keys, pick(old["rows"]), pick(new["rows"]))
    return None


# ---- one case ----

class Problem(Exception):
    pass


class Runner:
    def __init__(self, program, shell, work):
        self.program, self.shell, self.work = program, shell, work

    def run(self, args, cwd):
        p = subprocess.run(args, cwd=cwd, capture_output=True,
                           encoding="utf-8", errors="replace")
        return p.returncode, p.stdout, p.stderr

    def scope(self, cwd, *args):
        return self.run([self.program, *args], cwd)

    def parsed(self, cwd, *args):
        """The exit code and the JSON that a command printed."""
        code, out, err = self.scope(cwd, *args)
        if code not in (0, 1):
            raise Problem("%s exit %d: %s" % (args[0], code, err))
        try:
            return code, json.loads(out)
        except ValueError as e:
            raise Problem("%s did not print JSON: %s" % (args[0], e))

    def reading(self, d):
        """The commands that only look."""
        code, _, err = self.scope(d, "export", "app.db", "-o", "exported.sql")
        if code != 0:
            raise Problem("export exit %d: %s" % (code, err))
        code, out, err = self.scope(d, "diff", "app.db", "exported.sql")
        if code != 0:
            raise Problem("export differs from its database:\n" + out + err)
        for args in (["show", "app.db"], ["lint", "app.db"],
                     ["lint", "new.sql"], ["diff", "app.db", "new.sql"]):
            self.parsed(d, *args, "--json")

    def case(self, seed):
        """Returns what happened; raises Problem."""
        rng = random.Random(seed)
        old = new_schema(rng)
        new = copy.deepcopy(old)
        tables, columns = rename(new, rng)
        mutate(new, rng)
        specs = still_renamed(new, tables, columns)
        sets, constants = fill_columns(old, new, tables, columns, rng)
        specs += sets
        old_sql, new_sql = render(old), render(new)
        if not (valid(old_sql) and valid(new_sql)):
            return "skipped: the generator made invalid SQL"

        d = os.path.join(self.work, str(seed))
        os.makedirs(d)
        path = os.path.join(d, "app.db")
        for name, sql in (("old.sql", old_sql), ("new.sql", new_sql)):
            with open(os.path.join(d, name), "w", encoding="utf-8") as f:
                f.write(sql)
        db = sqlite3.connect(path)
        db.executescript(old_sql)
        db.close()
        fill(path, rng)
        # this Python may use an older SQLite than the shell, which checks more
        _, out, err = self.run([self.shell, "app.db", "PRAGMA integrity_check"],
                               d)
        if out.strip() != "ok":
            return "skipped: the rows already break the old schema"
        before, whole = describe(path), everything(path)

        self.reading(d)
        verdict, report, err = self.scope(d, "check", "app.db", "new.sql",
                                          *specs)
        # SQLite cannot rename the INTEGER PRIMARY KEY of a WITHOUT ROWID
        # table that a UNIQUE constraint also names
        if (verdict == 2 and "cannot rename" in err
                and "expressions prohibited" in err):
            return "skipped: SQLite cannot do this rename"
        if verdict not in (0, 1):
            raise Problem("check exit %d: %s" % (verdict, err))
        code, found = self.parsed(d, "check", "app.db", "new.sql", "--json",
                                  *specs)
        if code != verdict or found["fits"] != (verdict == 0):
            raise Problem("check --json disagrees:\n%s\n%s" % (report, found))
        if everything(path) != whole:
            raise Problem("check changed the database")

        if rng.random() < 0.4:
            how = self.apply(d, path, specs, verdict, report, whole)
            if how:
                return how
            code = 0
        else:
            how = "by script"
            code, _, err = self.scope(d, "migrate", "app.db", "new.sql",
                                      "-o", "m.sql", *specs)
            if code != 0:
                raise Problem("migrate exit %d: %s" % (code, err))
            code, _, err = self.run([self.shell, "app.db", ".read m.sql"], d)
        if code != 0:
            line = err.strip().splitlines()[0] if err.strip() else "?"
            reason = next((e for e in EXPECTED if e in line), None)
            if not reason:
                raise Problem("unexpected error: " + line)
            if everything(path) != whole:
                raise Problem("failed but changed the database: " + line)
            if verdict != 1:
                raise Problem("check said it fits, but: " + line)
            if "would stop and change nothing" not in report:
                raise Problem("check gave no verdict:\n" + report)
            if "SQLite says" in report:
                raise Problem("check could not say which rows:\n" + report)
            return "refused: " + reason

        if verdict != 0:
            raise Problem("check said it does not fit, but it did:\n" + report)
        after = describe(path)
        filled = {tuple(a.split("=", 1)[0].split(".", 1)) for a in sets[1::2]}
        why = (lost(as_renamed(before, tables, columns), after, filled)
               or not_filled(after, constants))
        if why:
            raise Problem(why)
        code, out, err = self.scope(d, "diff", "app.db", "new.sql")
        if code != 0:
            raise Problem("diff after migrating:\n" + out + err)
        _, out, _ = self.scope(d, "migrate", "app.db", "new.sql")
        if out.strip() != "-- nothing to change":
            raise Problem("a second migration is not empty:\n" + out)
        notes = [n for n, given in (("renames", specs[: len(specs) - len(sets)]),
                                    ("--set", sets)) if given]
        return "migrated with " + " and ".join(notes) if notes else "migrated"

    def apply(self, d, path, specs, verdict, report, whole):
        """`apply` in place of the script. Returns what happened when it
        refused, or None when it went through."""
        args = ["apply", "app.db", "new.sql", "--no-backup", *specs]
        code, out, err = self.scope(d, *args)
        loses = bool(LOSS.search(report))
        if code == 0:
            if loses:
                raise Problem("apply lost data without permission:\n" + report)
            if verdict != 0:
                raise Problem("apply went through, check did not:\n" + report)
            return None
        if code != 1 or "nothing was changed" not in out:
            raise Problem("apply exit %d:\n%s%s" % (code, out, err))
        if everything(path) != whole:
            raise Problem("apply refused but changed the database")
        if verdict != 0:
            return "apply refused: the data does not fit"
        if "--allow-data-loss" not in out:
            raise Problem("apply refused what check accepted:\n" + out)
        code, out, err = self.scope(d, *args, "--allow-data-loss")
        if code != 0:
            raise Problem("apply exit %d:\n%s%s" % (code, out, err))
        return None


def main():
    if len(sys.argv) < 2:
        sys.exit("usage: python tests/random_migrations.py <schemascope> [cases] [seed]")
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    shell = os.environ.get("SQLITE3") or shutil.which("sqlite3")
    if not shell:
        sys.exit("tests/random_migrations.py: no sqlite3 command")
    cases = int(sys.argv[2]) if len(sys.argv) > 2 else 300
    first = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    work = tempfile.mkdtemp(prefix="schemascope-random-")
    runner = Runner(os.path.abspath(sys.argv[1]), shell, work)

    counts = collections.Counter()
    problems = []
    for seed in range(first, first + cases):
        try:
            counts[runner.case(seed)] += 1
        except Problem as problem:
            problems.append((seed, str(problem)))
            continue
        shutil.rmtree(os.path.join(work, str(seed)), ignore_errors=True)

    for kind, n in sorted(counts.items()):
        print("%6d  %s" % (n, kind))
    if not problems:
        shutil.rmtree(work, ignore_errors=True)
        print("all %d random cases passed" % cases)
        return 0

    print("%6d  PROBLEMS, kept in %s" % (len(problems), work))
    kinds = collections.OrderedDict()
    for seed, why in problems:
        key = re.sub(r"\d+|\"[^\"]*\"", "#", why.splitlines()[0])
        kinds.setdefault(key, []).append((seed, why))
    for found in list(kinds.values())[:12]:
        print("\n=== %d x, such as seed %d\n%s" % (len(found), found[0][0],
                                                   found[0][1][:1500]))
    return 1


if __name__ == "__main__":
    sys.exit(main())
