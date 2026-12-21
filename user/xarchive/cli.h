#pragma once
#include <sys/types.h>

// Returns the conventional process exit status: 0 success, 1 I/O/format error,
// 2 invalid arguments. GUI and host tests call this same parser.
int xa_command_line(int argc, char **argv);

bool xa_prompt_password(char *password, size_t capacity);
