#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ArkEPass Dynamic Native App Package (".epapp") v1
 *
 * Binary layout:
 *   [0..63]   epapp_hdr_t (64 bytes, little-endian)
 *   [64..]    Relocatable ARM32 ELF (ET_REL, produced by arm-none-eabi-ld -r)
 */

#define EPAPP_MAGIC        0x50415045U /* "EPAP" LE */
#define EPAPP_VERSION      1U
#define EPAPP_ABI_VER      1U
#define EPAPP_HDR_SIZE     64U

#define EPAPP_FLAG_ARGV    (1U << 0)   /* Entry signature: int entry(int argc, char **argv) */

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t abi_ver;
    uint32_t flags;
    uint32_t elf_size;
    uint32_t elf_crc32;
    char     entry_sym[24];
    char     slug[20];
} epapp_hdr_t;

typedef struct {
    const char *name;
    const void *addr;
} epapp_sym_t;

typedef struct {
    void     *mem_raw;
    uint8_t  *mem_base;
    size_t    mem_size;
    uintptr_t entry_addr;
    uint32_t  flags;
    uint32_t  reloc_count;
    uint32_t  veneer_count;
} epapp_loaded_t;

/* Generated sorted symbol table in base firmware (weakly defaulted in host tests) */
extern const epapp_sym_t g_epapp_symtab[];
extern const size_t      g_epapp_symtab_count;

uint32_t epapp_crc32(const uint8_t *data, size_t len);
bool     epapp_parse_hdr(const uint8_t *buf, size_t len, epapp_hdr_t *out);

/* Lookup exported host symbol by name (binary search over sorted table) */
uintptr_t epapp_lookup_symbol(const epapp_sym_t *symtab, size_t symtab_count, const char *name);

/*
 * Load, relocate, and resolve an in-memory .epapp package using the given symbol table.
 * Works both on ARM926 target and in x86_64 host unit tests!
 * Returns 0 on success, negative error code on failure.
 */
int epapp_load_mem(const uint8_t *pkg, size_t pkg_len,
                   const epapp_sym_t *symtab, size_t symtab_count,
                   epapp_loaded_t *out, char *err_buf, size_t err_cap);

void epapp_unload(epapp_loaded_t *mod);

#ifndef EPASS_HOST_TEST
/* Load .epapp from FatFs path (e.g. "1:/apps/bilibili/app.epapp"), flush caches, run, and unload.
 * epapp_run_file_ex writes a human-readable error message to err_buf if loading fails before app entry. */
int epapp_run_file_ex(const char *ff_path, int argc, char **argv, char *err_buf, size_t err_cap);
int epapp_run_file(const char *ff_path, int argc, char **argv);
#endif

#ifdef __cplusplus
}
#endif
