#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "cli_shell.h"

extern void fido_security_lock_set(bool active);
extern bool fido_security_lock_is_active(void);

static void append_out(const char *s, void *ctx)
{
    char *dst = (char *)ctx;
    strcat(dst, s);
}

int main(void)
{
    char buf[256];
    char *argv[8];
    char out[4096];

    strcpy(buf, "  oc   528  ");
    assert(cli_shell_tokenize(buf, argv, 8) == 2);
    assert(strcmp(argv[0], "oc") == 0);
    assert(strcmp(argv[1], "528") == 0);

    strcpy(buf, "echo 'hello world' \"foo bar\"");
    assert(cli_shell_tokenize(buf, argv, 8) == 3);
    assert(strcmp(argv[1], "hello world") == 0);
    assert(strcmp(argv[2], "foo bar") == 0);

    out[0] = '\0';
    cli_shell_process_line("help", append_out, out);
    assert(strstr(out, "ArkEPass FreeRTOS CLI") != NULL);

    out[0] = '\0';
    cli_shell_process_line("info", append_out, out);
    assert(strcmp(out, "OK:info:1\n") == 0);

    /* Verify hardware security lock blocks ALL CLI commands */
    fido_security_lock_set(true);
    assert(fido_security_lock_is_active());
    const char *blocked_cmds[] = { "help", "ls", "usb status", "mpy demo", "cat 1:/fido/vault.bin" };
    for (size_t i = 0; i < sizeof(blocked_cmds) / sizeof(blocked_cmds[0]); i++) {
        out[0] = '\0';
        cli_shell_process_line(blocked_cmds[i], append_out, out);
        assert(strstr(out, "[fido] CLI locked") != NULL);
    }
    fido_security_lock_set(false);
    assert(!fido_security_lock_is_active());

    out[0] = '\0';
    cli_shell_process_line("help", append_out, out);
    assert(strstr(out, "ArkEPass FreeRTOS CLI") != NULL);

    printf("test_cli_shell: ALL PASSED\n");
    return 0;
}
