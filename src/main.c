#include "commands.h"
#include "util.h"

#include <sqlite3.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#endif

#define VERSION "0.4.0"

static const char USAGE[] =
    "Usage: schemascope show <schema>        list what is in a database\n"
    "       schemascope diff <old> <new>     what changed from old to new\n"
    "       schemascope lint <schema>        find common design mistakes\n"
    "       schemascope check <database> <new>\n"
    "                                        would its data fit that schema?\n"
    "       schemascope migrate <old> <new> [-o <file>]\n"
    "                                        write SQL that turns old into new\n"
    "\n"
    "<schema>, <old> and <new> are SQLite database files or SQL scripts.\n"
    "diff, check and migrate take --rename old=new for a renamed table and\n"
    "--rename table.column=new for a renamed column, as often as needed.\n"
    "Exit code: 0 nothing to report, 1 differences or problems, 2 error.\n";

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

    const char *command = argc > 1 ? argv[1] : "";
    if (argc == 2 && (!strcmp(command, "--help") || !strcmp(command, "-h"))) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (argc == 2 && !strcmp(command, "--version")) {
        printf("schemascope %s (SQLite %s)\n", VERSION, sqlite3_libversion());
        return 0;
    }

    int migrating = !strcmp(command, "migrate");
    int checking = !strcmp(command, "check");
    int wanted = !strcmp(command, "show") || !strcmp(command, "lint") ? 1
                 : !strcmp(command, "diff") || migrating || checking ? 2
                                                                     : 0;
    const char *files[2] = {0}, *output = NULL;
    const char **specs = xmalloc((size_t)argc * sizeof *specs);
    int nfiles = 0, nspecs = 0, usage = !wanted;
    for (int i = 2; i < argc && !usage; i++) {
        const char *arg = argv[i];
        if (migrating && !output && !strcmp(arg, "-o") && i + 1 < argc)
            output = argv[++i];
        else if (wanted == 2 && !strcmp(arg, "--rename") && i + 1 < argc)
            specs[nspecs++] = argv[++i];
        else if ((arg[0] == '-' && arg[1]) || nfiles == wanted)
            usage = 1;
        else
            files[nfiles++] = arg;
    }
    if (usage || nfiles != wanted) {
        fputs(USAGE, stderr);
        return 2;
    }

    Schema first = {0}, second = {0};
    sqlite3 *database = NULL; /* kept open for check, which reads its rows */
    int loaded, code = 2;
    if (checking) {
        database = schema_open(files[0]);
        loaded = database && schema_read(database, files[0], &first) == 0;
    } else {
        loaded = schema_load(files[0], &first) == 0;
    }
    Renames renames = {0};
    if (loaded && wanted == 2)
        loaded = schema_load(files[1], &second) == 0 &&
                 renames_parse(&renames, specs, nspecs, &first, &second) == 0;
    if (loaded) {
        if (migrating) {
#ifdef _WIN32
            if (!output) /* keep line ends as they are inside SQL strings */
                _setmode(_fileno(stdout), _O_BINARY);
#endif
            code = cmd_migrate(&first, &second, &renames, output);
        } else if (checking)
            code = cmd_check(database, &first, &second, &renames);
        else if (wanted == 2)
            code = cmd_diff(&first, &second, &renames);
        else if (!strcmp(command, "show"))
            code = cmd_show(&first);
        else
            code = cmd_lint(&first);
    }
    sqlite3_close(database);
    renames_free(&renames);
    free(specs);
    schema_free(&first);
    schema_free(&second);
    return code;
}
