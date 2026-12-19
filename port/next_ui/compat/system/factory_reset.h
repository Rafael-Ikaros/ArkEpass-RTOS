#pragma once

#include <stdbool.h>
#include <stddef.h>

#define factory_reset_probe   next_factory_reset_probe
#define factory_reset_capable next_factory_reset_capable
#define factory_reset_reason  next_factory_reset_reason
#define factory_reset_arm     next_factory_reset_arm

typedef struct {
    bool capable;
    char reason[128];
} factory_reset_t;

void factory_reset_probe(factory_reset_t *state);
bool factory_reset_capable(const factory_reset_t *state);
const char *factory_reset_reason(const factory_reset_t *state);
int factory_reset_arm(const factory_reset_t *state, char *error, size_t error_size);
