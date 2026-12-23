#include "commands.h"
#include "util.h"

#include <sqlite3.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#endif

#define VERSION "0.2.0"

static const char USAGE[] =
    "Usage: schemascope show <schema>        list what is in a database\n"
    "       schemascope diff <old> <new>     what changed from old to new\n"
    "       schemascope lint <schema>        find common design mistakes\n"
    "       schemascope migrate <old> <new> [-o <file>]\n"
    "                                        write SQL that turns old into new\n"
    "\n"
    "<schema> is a SQLite database file or an SQL script.\n"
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
    int files = !strcmp(command, "show") || !strcmp(command, "lint") ? 1
                : !strcmp(command, "diff") || migrating              ? 2
                                                                     : 0;
    const char *output = NULL;
    if (migrating && argc == 6 && !strcmp(argv[4], "-o")) {
        output = argv[5];
        argc = 4;
    }
    if (!files || argc != files + 2) {
        fputs(USAGE, stderr);
        return 2;
    }

    Schema first = {0}, second = {0};
    int code = 2;
    if (schema_load(argv[2], &first) == 0 &&
        (files == 1 || schema_load(argv[3], &second) == 0)) {
        if (migrating) {
#ifdef _WIN32
            if (!output) /* keep line ends as they are inside SQL strings */
                _setmode(_fileno(stdout), _O_BINARY);
#endif
            code = cmd_migrate(&first, &second, output);
        } else if (files == 2)
            code = cmd_diff(&first, &second);
        else if (!strcmp(command, "show"))
            code = cmd_show(&first);
        else
            code = cmd_lint(&first);
    }
    schema_free(&first);
    schema_free(&second);
    return code;
}
