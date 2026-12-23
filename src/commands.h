#ifndef SCHEMASCOPE_COMMANDS_H
#define SCHEMASCOPE_COMMANDS_H

#include "schema.h"

/* Each prints its result and returns the exit code of the program. */
int cmd_show(const Schema *s);
int cmd_diff(const Schema *before, const Schema *after);
int cmd_lint(const Schema *s);

#endif
