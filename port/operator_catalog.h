#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pure FIPS-180-4 SHA-256 hex digest (host-testable, used by HTTP atomic upload) */
void epass_sha256_hex(const uint8_t *data, size_t len, char out_hex[65]);

/* JSON string escaper for operator names/descriptions */
size_t operator_catalog_escape_json(const char *src, char *dst, size_t dst_sz);

#ifndef EPASS_HOST_TEST
/* Serialize current g_prts operators to JSON buffer (for HTTP /api/operators & .catalog.json) */
size_t operator_catalog_build_json(char *buf, size_t cap);

/* Write 1:/assets/.catalog.json cache (best-effort) */
bool operator_catalog_save_cache(void);

/* Delete a user operator directory (1:/assets/<dir> or 0:/assets/<dir>) safely */
int  operator_catalog_delete_index(int idx);
#endif
