/* Feeds odd SQL to everything that reads SQL text, and checks one promise: a
 * migration between two schemas, run on empty tables, ends at the second one.
 *
 * An input is a script, or two with the line "-- to" between them.
 *
 *   clang -fsanitize=fuzzer,address,undefined ...   a libFuzzer target
 *   -DSTANDALONE                                    mutates the files given
 */
#include "commands.h"
#include "run.h"
#include "sql.h"

#include <signal.h>
#include <sqlite3.h>
#include <stdint.h>

/* ---- a script must not run for ever, or take all the memory ---- */

static long steps;

static int too_long(void *unused)
{
    (void)unused;
    return ++steps > 2000;
}

static int limit(sqlite3 *db, char **error,
                 const sqlite3_api_routines *api)
{
    (void)error;
    (void)api;
    sqlite3_progress_handler(db, 1000, too_long, NULL);
    sqlite3_limit(db, SQLITE_LIMIT_LENGTH, 1 << 20);
    return SQLITE_OK;
}

static void set_up(void)
{
    static int done;
    if (done++)
        return;
    sqlite3_auto_extension((void (*)(void))limit);
    sqlite3_hard_heap_limit64((sqlite3_int64)1 << 28);
}

/* ---- the text functions, on any bytes ---- */

static void read_text(char *text)
{
    free(sql_normalize(text));
    sql_parentheses_match(text);
    sql_has_control(text);
    sql_body(text);
    sql_mentions(text, "a");

    Item *items;
    int count = sql_items(text, &items);
    sql_free_items(items, count);

    for (char *p = text; *p;)
        p += sql_statement_length(p);

    Str json = {0};
    str_add_json(&json, text);
    free(json.data);
}

/* ---- schemas ---- */

static long loaded, migrated; /* to see that the inputs get that far */

static int load(const char *name, char *text, Schema *s)
{
    steps = 0;
    sqlite3 *db = schema_open_script(name, text);
    int ok = db && schema_read(db, name, s) == 0;
    sqlite3_close(db);
    loaded += ok;
    return ok;
}

/* Standard output is closed while fuzzing, so this goes to a file. */
static void note(const char *what, const char *why, const char *script)
{
    FILE *f = fopen("fuzz-notes.txt", "ab");
    if (f) {
        fprintf(f, "== %s: %s\n%s\n", what, why, script);
        fclose(f);
    }
}

/* Migrate empty tables from `before` to `after`, and compare. */
static void migrate(const Schema *before, const Schema *after)
{
    Instructions nothing = {0};
    Plan plan;
    if (plan_make(before, after, &nothing, &plan) != 0)
        return;

    char *why = NULL;
    steps = 0;
    sqlite3 *db = schema_rebuild(before, 1, &why);
    if (db && !plan.nothing && !plan.by_hand) {
        Str script = {0};
        str_add(&script, PLAN_BEGIN);
        str_add(&script, plan.sql.data);
        str_add(&script, PLAN_END);
        char *statement = NULL, *error = NULL;
        Schema now;
        if (db_run(db, script.data, &statement, &error) != 0) {
            /* limits of this harness, and of SQLite, are not of interest */
            if (!strstr(error, "interrupted") && !strstr(error, "too big") &&
                !strstr(error, "out of memory") &&
                !strstr(error, "database or disk is full"))
                note("could not run", error, script.data);
        } else if (schema_read(db, "migrated", &now) == 0) {
            migrated++;
            if (cmd_diff(&now, after, &nothing, 0) != 0) {
                note("did not arrive", "the migration ended elsewhere",
                     script.data);
                abort();
            }
            schema_free(&now);
        }
        free(statement);
        free(error);
        free(script.data);
    }
    free(why);
    sqlite3_close(db);
    plan_free(&plan);
}

static void use(const Schema *s)
{
    LintOptions lint = {0};
    cmd_show(s, 0);
    cmd_show(s, 1);
    cmd_lint(s, &lint);
    lint.json = 1;
    cmd_lint(s, &lint);
    cmd_export(s, NULL);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    set_up();
    char *text = xmalloc(size + 1);
    if (size)
        memcpy(text, data, size);
    text[size] = '\0';
    read_text(text);

    char *second = strstr(text, "\n-- to\n");
    if (second) {
        *second = '\0';
        second += 7;
    }
    Schema a = {0}, b = {0}, empty = {0};
    if (load("first", text, &a)) {
        use(&a);
        if (second && load("second", second, &b)) {
            Instructions nothing = {0};
            cmd_diff(&a, &b, &nothing, 0);
            cmd_diff(&a, &b, &nothing, 1);
            migrate(&a, &b);
            migrate(&b, &a);
        }
        migrate(&empty, &a);
        migrate(&a, &empty);
    }
    schema_free(&a);
    schema_free(&b);
    free(text);
    return 0;
}

#ifdef STANDALONE
/* ---- a small mutator, for compilers without libFuzzer ---- */

static uint8_t input[1 << 16];
static size_t input_size;

static void save_input(int signal_number)
{
    FILE *f = fopen("fuzz-crash.sql", "wb");
    if (f) {
        fwrite(input, 1, input_size, f);
        fclose(f);
    }
    signal(signal_number, SIG_DFL);
    raise(signal_number);
}

static uint64_t state;

static size_t below(size_t n)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return n ? (size_t)(state % n) : 0;
}

static const char *const WORDS[] = {
    " NOT NULL", " UNIQUE", " PRIMARY KEY", " REFERENCES t", " REFERENCES u(a)",
    " DEFAULT 1", " DEFAULT 'x'", " CHECK (a > 0)", " COLLATE NOCASE",
    " AS (a)", " STORED", " WITHOUT ROWID", " STRICT", " INTEGER", " TEXT",
    " REAL", " ANY", ", b", ", c INT", "(a)", "\"", "'", "`", "[", "]", "(",
    ")", ",", ";", "--", "/*", "*/", " ON DELETE CASCADE", " DEFERRABLE",
    " AUTOINCREMENT", "CREATE TABLE u(a);", "CREATE INDEX i ON t(a);",
    "CREATE VIEW v AS SELECT * FROM t;", "\n-- to\n", " IF NOT EXISTS ",
    "CREATE TRIGGER g AFTER INSERT ON t BEGIN SELECT 1; END;", "t", "u", "a",
    " ON CONFLICT REPLACE", "CREATE VIRTUAL TABLE f USING fts5(a);", " WHERE a",
    " DESC", ".",
};

typedef struct {
    uint8_t *data;
    size_t size;
} Seed;

/* Put a piece of another input in. */
static void splice(const Seed *from)
{
    size_t start = below(from->size + 1), length = 1 + below(120);
    size_t at = below(input_size + 1);
    if (length > from->size - start)
        length = from->size - start;
    if (input_size + length >= sizeof input)
        return;
    memmove(input + at + length, input + at, input_size - at);
    memcpy(input + at, from->data + start, length);
    input_size += length;
}

static void mutate(const Seed *seeds, int nseeds)
{
    for (size_t changes = 1 + below(4); changes; changes--) {
        size_t at = below(input_size + 1), length = 1 + below(24);
        if (length > input_size - at)
            length = input_size - at;
        const char *word = WORDS[below(sizeof WORDS / sizeof *WORDS)];
        size_t added = strlen(word);
        switch (below(6)) {
        case 0: /* take a piece out */
            memmove(input + at, input + at + length, input_size - at - length);
            input_size -= length;
            break;
        case 1: /* say a piece twice */
            if (input_size + length < sizeof input) {
                memmove(input + at + length, input + at, input_size - at);
                input_size += length;
            }
            break;
        case 2: /* change one byte */
            if (input_size && at < input_size)
                input[at] = (uint8_t)(1 + below(255));
            break;
        case 3:
            splice(&seeds[below((size_t)nseeds)]);
            break;
        default: /* put a word in */
            if (input_size + added < sizeof input) {
                memmove(input + at + added, input + at, input_size - at);
                memcpy(input + at, word, added);
                input_size += added;
            }
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fputs("usage: fuzz <cases> <seed file>...\n", stderr);
        return 2;
    }
    long cases = atol(argv[1]);
    int nseeds = argc - 2;
    Seed *seeds = xmalloc((size_t)nseeds * sizeof *seeds);
    for (int i = 0; i < nseeds; i++) {
        FILE *f = fopen(argv[i + 2], "rb");
        if (!f) {
            perror(argv[i + 2]);
            return 2;
        }
        seeds[i].data = xmalloc(sizeof input);
        seeds[i].size = fread(seeds[i].data, 1, sizeof input / 2, f);
        fclose(f);
    }

    signal(SIGSEGV, save_input);
    signal(SIGILL, save_input);
    signal(SIGABRT, save_input);
    signal(SIGFPE, save_input);
#ifdef _WIN32
    const char *nowhere = "NUL";
#else
    const char *nowhere = "/dev/null";
#endif
    /* what the commands print is not of interest */
    if (!freopen(nowhere, "w", stderr) || !freopen(nowhere, "w", stdout))
        return 2;

    const char *from = getenv("FUZZ_FIRST"); /* for other cases than last time */
    long first = from ? atol(from) : 0;
    for (long n = first; n < first + cases; n++) {
        state = 0x9e3779b97f4a7c15u * (uint64_t)(n + 1);
        const Seed *a = &seeds[below((size_t)nseeds)];
        memcpy(input, a->data, a->size);
        input_size = a->size;
        if (below(3) == 0) { /* two scripts, to migrate between */
            const Seed *b = &seeds[below((size_t)nseeds)];
            if (input_size + b->size + 7 < sizeof input) {
                memcpy(input + input_size, "\n-- to\n", 7);
                memcpy(input + input_size + 7, b->data, b->size);
                input_size += b->size + 7;
            }
        }
        if (n >= nseeds)
            mutate(seeds, nseeds);
        LLVMFuzzerTestOneInput(input, input_size);
    }
    FILE *summary = fopen("fuzz-summary.txt", "w");
    if (summary) {
        fprintf(summary, "%ld cases, %ld scripts loaded, %ld migrations run\n",
                cases, loaded, migrated);
        fclose(summary);
    }
    for (int i = 0; i < nseeds; i++)
        free(seeds[i].data);
    free(seeds);
    return 0;
}
#endif
