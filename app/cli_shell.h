#pragma once

#include <stddef.h>

typedef void (*cli_write_fn_t)(const char *s, void *ctx);

void cli_shell_process_line(const char *line, cli_write_fn_t out, void *ctx);
int cli_shell_tokenize(char *buf, char **argv, int max_args);
void cli_shell_start_task(void);
