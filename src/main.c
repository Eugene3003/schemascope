#include "commands.h"
#include "util.h"

#include <sqlite3.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#endif

#define VERSION "0.7.0"

static const char USAGE[] =
    "Usage: schemascope show <schema>        list what is in a database\n"
    "       schemascope diff <old> <new>     what changed from old to new\n"
    "       schemascope lint <schema> [--ignore <rule>]\n"
    "                                        find common design mistakes\n"
    "       schemascope export <schema> [-o <file>]\n"
    "                                        write it as an SQL script\n"
    "       schemascope check <database> <new>\n"
    "                                        would its data fit that schema?\n"
    "       schemascope migrate <old> <new> [-o <file>]\n"
    "                                        write SQL that turns old into new\n"
    "       schemascope apply <database> <new>\n"
    "                                        back it up and migrate it\n"
    "\n"
    "<schema>, <old> and <new> are SQLite database files or SQL scripts.\n"
    "diff, check, migrate and apply take --rename old=new for a renamed table\n"
    "and --rename table.column=new for a renamed column, as often as needed.\n"
    "check, migrate and apply take --set table.column=expression for the value\n"
    "a column gets, made from the columns of the old row.\n"
    "apply also takes --allow-data-loss, --backup <file> and --no-backup.\n"
    "show, diff, lint and check take --json. lint takes --ignore rule or\n"
    "table:rule, as often as needed.\n"
    "Exit code: 0 nothing to report, 1 differences or problems, 2 error.\n";

typedef enum {
    SHOW,
    LINT,
    DIFF,
    CHECK,
    MIGRATE,
    APPLY,
    EXPORT,
    UNKNOWN
} Command;

typedef struct {
    Command command;
    const char *files[2];
    const char *output; /* export -o, migrate -o */
    int json;           /* --json */
    Instructions told;  /* --rename and --set */
    LintOptions lint;
    ApplyOptions apply;
} Arguments;

static Command command_named(const char *name)
{
    static const char *const names[] = {"show",    "lint",  "diff",  "check",
                                        "migrate", "apply", "export"};
    for (int i = 0; i < UNKNOWN; i++)
        if (!strcmp(name, names[i]))
            return (Command)i;
    return UNKNOWN;
}

/* The lists that options given more than once are collected in, each with
 * room for argc entries. */
typedef struct {
    const char **renames, **sets, **ignored;
} Lists;

/* Returns 0, or -1 when the command line makes no sense. */
static int parse(int argc, char **argv, const Lists *lists, Arguments *a)
{
    *a = (Arguments){.command = command_named(argc > 1 ? argv[1] : "")};
    const char **renames = lists->renames, **sets = lists->sets;
    a->told.renames = renames;
    a->told.sets = sets;
    a->lint.ignore = lists->ignored;
    if (a->command == UNKNOWN)
        return -1;
    int wanted = a->command == SHOW || a->command == LINT ||
                         a->command == EXPORT
                     ? 1
                     : 2;
    int writes = a->command == EXPORT || a->command == MIGRATE;
    int has_json = a->command == SHOW || a->command == LINT ||
                   a->command == DIFF || a->command == CHECK;
    int applying = a->command == APPLY;
    ApplyOptions *how = &a->apply;

    int nfiles = 0;
    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (writes && !a->output && value && !strcmp(arg, "-o"))
            a->output = argv[++i];
        else if (has_json && !strcmp(arg, "--json"))
            a->json = 1;
        else if (a->command == LINT && value && !strcmp(arg, "--ignore"))
            lists->ignored[a->lint.nignore++] = argv[++i];
        else if (wanted == 2 && value && !strcmp(arg, "--rename"))
            renames[a->told.nrenames++] = argv[++i];
        else if (wanted == 2 && a->command != DIFF && value &&
                 !strcmp(arg, "--set"))
            sets[a->told.nsets++] = argv[++i];
        else if (applying && !strcmp(arg, "--allow-data-loss"))
            how->allow_data_loss = 1;
        else if (applying && !how->backup && !strcmp(arg, "--no-backup"))
            how->no_backup = 1;
        else if (applying && value && !how->backup && !how->no_backup &&
                 !strcmp(arg, "--backup"))
            how->backup = argv[++i];
        else if ((arg[0] == '-' && arg[1]) || nfiles == wanted)
            return -1;
        else
            a->files[nfiles++] = arg;
    }
    return nfiles == wanted ? 0 : -1;
}

/* Keep line ends as they are inside SQL strings. */
static void keep_line_ends(const char *output)
{
#ifdef _WIN32
    if (!output)
        _setmode(_fileno(stdout), _O_BINARY);
#else
    (void)output;
#endif
}

/* Read the schemas the command wants, then run it. */
static int run(const Arguments *a)
{
    Schema first = {0}, second = {0};
    int code = 2;

    if (a->command == APPLY) {
        /* it reads the database itself, once it has locked it */
        if (schema_load(a->files[1], &second) == 0)
            code = cmd_apply(a->files[0], &second, &a->told, &a->apply);
        schema_free(&second);
        return code;
    }

    /* check goes on to read the rows, so it keeps the database open */
    sqlite3 *database = schema_open(a->files[0]);
    int loaded = database && schema_read(database, a->files[0], &first) == 0;
    if (a->command != CHECK) {
        sqlite3_close(database);
        database = NULL;
    }
    if (loaded && a->files[1])
        loaded = schema_load(a->files[1], &second) == 0;

    if (loaded && (a->command == EXPORT || a->command == MIGRATE))
        keep_line_ends(a->output);

    if (loaded && a->command == SHOW) {
        code = cmd_show(&first, a->json);
    } else if (loaded && a->command == LINT) {
        LintOptions options = a->lint;
        options.json = a->json;
        code = cmd_lint(&first, &options);
    } else if (loaded && a->command == DIFF) {
        code = cmd_diff(&first, &second, &a->told, a->json);
    } else if (loaded && a->command == CHECK) {
        code = cmd_check(database, &first, &second, &a->told, a->json);
    } else if (loaded && a->command == MIGRATE) {
        code = cmd_migrate(&first, &second, &a->told, a->output);
    } else if (loaded && a->command == EXPORT) {
        code = cmd_export(&first, a->output);
    }

    sqlite3_close(database);
    schema_free(&first);
    schema_free(&second);
    return code;
}

#ifdef _WIN32
static UINT old_code_page;

static void restore_code_page(void)
{
    fflush(stdout);
    SetConsoleOutputCP(old_code_page);
}

/* main() gets paths in the local code page, but SQLite wants UTF-8. */
static char **utf8_arguments(int *argc)
{
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), argc);
    if (!wide)
        return NULL;
    char **argv = xmalloc((size_t)(*argc + 1) * sizeof *argv);
    for (int i = 0; i < *argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL,
                                    NULL);
        argv[i] = xmalloc((size_t)n);
        WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, argv[i], n, NULL, NULL);
    }
    argv[*argc] = NULL;
    LocalFree(wide);
    return argv;
}
#endif

int main(int argc, char **argv)
{
#ifdef _WIN32
    argv = utf8_arguments(&argc);
    if (!argv)
        return 2;
    old_code_page = GetConsoleOutputCP();
    if (old_code_page && SetConsoleOutputCP(CP_UTF8))
        atexit(restore_code_page);
#endif

    const char *first = argc == 2 ? argv[1] : "";
    if (!strcmp(first, "--help") || !strcmp(first, "-h")) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (!strcmp(first, "--version")) {
        printf("schemascope %s (SQLite %s)\n", VERSION, sqlite3_libversion());
        return 0;
    }

    size_t room = (size_t)argc * sizeof(char *);
    Lists lists = {xmalloc(room), xmalloc(room), xmalloc(room)};
    Arguments arguments;
    int code = 2;
    if (parse(argc, argv, &lists, &arguments) != 0)
        fputs(USAGE, stderr);
    else
        code = run(&arguments);
    free(lists.renames);
    free(lists.sets);
    free(lists.ignored);
    return code;
}
