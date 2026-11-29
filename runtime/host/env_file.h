// [XCDE] xcde_env.ini read by the game itself (env_file.c): the launcher's Diagnostics-tab variables reach every start.
#pragma once
#include <stdbool.h>
#include <stddef.h>

bool xcde_env_name_valid(const char *s);
// One line of the file (modified in place): true with name / value for a NAME=VALUE line, false for comments, blanks,
// lines without '=' and invalid names.
bool xcde_env_parse_line(char *line, char **name, char **value);
// The file this run would use (see env_file.c for the order): false when none exists.
bool xcde_env_file_path(char *out, size_t cap);
// Applies one file: the number of variables set (already-set ones are kept), -1 when it cannot be opened.
int xcde_env_file_apply_path(const char *path);
// Finds and applies the file (first thing in main); the log line is kept for after logging is up.
void xcde_env_file_apply(void);
const char *xcde_env_file_log_line(void);
