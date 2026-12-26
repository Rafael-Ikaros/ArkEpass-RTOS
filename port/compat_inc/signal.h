#pragma once

#include_next <signal.h>

#ifndef EPASS_HOST_TEST

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SIGINT
#define SIGINT 2
#endif

#ifndef SIGTERM
#define SIGTERM 15
#endif

#ifndef sigemptyset
static inline int sigemptyset(sigset_t *set)
{
    if (set) {
        *set = 0;
    }
    return 0;
}
#endif

static inline int epass_rtos_sigaction_stub(int signum,
                                            const struct sigaction *act,
                                            struct sigaction *oldact)
{
    (void)signum;
    (void)act;
    if (oldact) {
        oldact->sa_handler = SIG_DFL;
        oldact->sa_mask = 0;
        oldact->sa_flags = 0;
    }
    return 0;
}

#undef sigaction
#define sigaction(signum, act, oldact) \
    epass_rtos_sigaction_stub((signum), (act), (oldact))

#ifdef __cplusplus
}
#endif

#endif /* !EPASS_HOST_TEST */
