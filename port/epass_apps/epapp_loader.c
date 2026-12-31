/*
 * ArkEPass ARM926 Dynamic Relocatable App Loader (".epapp" = EPAP + ELF32 ET_REL)
 *
 * Loads optional native C applications (bilibili, usb_cast, pc_monitor,
 * video_player, image_viewer, ebook_reader, or future third-party apps)
 * straight from Flash/TF FATFS into regular SDRAM heap, applies ARM32 ELF
 * relocations against the base firmware's sorted symbol export table (with
 * automatic 8-byte `ldr pc, [pc, #-4]` veneers for >32 MiB branches), flushes
 * D-Cache / invalidates I-Cache, runs the app at native 600 MHz ARM926 speed,
 * and frees 100% of module RAM on exit.
 */

#include "epapp_loader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EPASS_HOST_TEST
#include "arm926_mem.h"
#include "ff.h"
#endif

/* Standard ELF32 constants (self-contained so host/ARM builds need no <elf.h>) */
#define EI_NIDENT       16
#define ET_REL          1
#define EM_ARM          40
#define ELFCLASS32      1
#define ELFDATA2LSB     1

#define SHT_NULL        0
#define SHT_PROGBITS    1
#define SHT_SYMTAB      2
#define SHT_STRTAB      3
#define SHT_NOBITS      8
#define SHT_REL         9
#define SHT_INIT_ARRAY  14
#define SHT_FINI_ARRAY  15

#define SHF_ALLOC       0x2U
#define SHN_UNDEF       0U
#define SHN_ABS         0xFFF1U
#define SHN_COMMON      0xFFF2U

/* ARM32 Relocation types */
#define R_ARM_NONE      0U
#define R_ARM_PC24      1U
#define R_ARM_ABS32     2U
#define R_ARM_REL32     3U
#define R_ARM_CALL      28U
#define R_ARM_JUMP24    29U
#define R_ARM_TARGET1   38U
#define R_ARM_V4BX      40U
#define R_ARM_PREL31    42U

static inline uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline size_t align_up(size_t v, size_t a)
{
    if (a <= 1U) return v;
    return (v + (a - 1U)) & ~(a - 1U);
}

static void set_err(char *buf, size_t cap, const char *msg)
{
    if (buf && cap > 0U) {
        snprintf(buf, cap, "%s", msg ? msg : "");
    }
}

uint32_t epapp_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320U) : (crc >> 1);
        }
    }
    return ~crc;
}

bool epapp_parse_hdr(const uint8_t *buf, size_t len, epapp_hdr_t *out)
{
    if (!buf || !out || len < EPAPP_HDR_SIZE) return false;
    memset(out, 0, sizeof(*out));
    out->magic     = rd32(buf + 0);
    out->version   = rd16(buf + 4);
    out->abi_ver   = rd16(buf + 6);
    out->flags     = rd32(buf + 8);
    out->elf_size  = rd32(buf + 12);
    out->elf_crc32 = rd32(buf + 16);
    memcpy(out->entry_sym, buf + 20, 23);
    out->entry_sym[23] = '\0';
    memcpy(out->slug, buf + 44, 19);
    out->slug[19] = '\0';

    if (out->magic != EPAPP_MAGIC || out->version != EPAPP_VERSION ||
        out->abi_ver != EPAPP_ABI_VER || out->elf_size < 52U) {
        return false;
    }
    if (EPAPP_HDR_SIZE + (size_t)out->elf_size > len) {
        return false;
    }
    return true;
}

uintptr_t epapp_lookup_symbol(const epapp_sym_t *symtab, size_t symtab_count, const char *name)
{
    if (!symtab || symtab_count == 0U || !name || !name[0]) return 0U;
    size_t lo = 0U, hi = symtab_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2U;
        int cmp = strcmp(symtab[mid].name, name);
        if (cmp == 0) return (uintptr_t)symtab[mid].addr;
        if (cmp < 0) lo = mid + 1U;
        else hi = mid;
    }
    return 0U;
}

typedef struct {
    uint32_t sh_name;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_addr;
    uint32_t sh_offset;
    uint32_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint32_t sh_addralign;
    uint32_t sh_entsize;
} elf32_shdr_t;

static void read_shdr(const uint8_t *p, elf32_shdr_t *s)
{
    s->sh_name      = rd32(p + 0);
    s->sh_type      = rd32(p + 4);
    s->sh_flags     = rd32(p + 8);
    s->sh_addr      = rd32(p + 12);
    s->sh_offset    = rd32(p + 16);
    s->sh_size      = rd32(p + 20);
    s->sh_link      = rd32(p + 24);
    s->sh_info      = rd32(p + 28);
    s->sh_addralign = rd32(p + 32);
    s->sh_entsize   = rd32(p + 36);
}

int epapp_load_mem(const uint8_t *pkg, size_t pkg_len,
                   const epapp_sym_t *symtab, size_t symtab_count,
                   epapp_loaded_t *out, char *err_buf, size_t err_cap)
{
    if (!pkg || !out) return -1;
    memset(out, 0, sizeof(*out));

    epapp_hdr_t hdr;
    if (!epapp_parse_hdr(pkg, pkg_len, &hdr)) {
        set_err(err_buf, err_cap, "invalid EPAP header");
        return -2;
    }

    const uint8_t *elf = pkg + EPAPP_HDR_SIZE;
    size_t elf_len = (size_t)hdr.elf_size;
    if (epapp_crc32(elf, elf_len) != hdr.elf_crc32) {
        set_err(err_buf, err_cap, "EPAP CRC32 mismatch");
        return -3;
    }

    /* Validate ELF32 ARM ET_REL header */
    if (elf_len < 52U || elf[0] != 0x7FU || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F' ||
        elf[4] != ELFCLASS32 || elf[5] != ELFDATA2LSB ||
        rd16(elf + 16) != ET_REL || rd16(elf + 18) != EM_ARM) {
        set_err(err_buf, err_cap, "not an ARM32 ET_REL ELF");
        return -4;
    }

    uint32_t e_shoff     = rd32(elf + 32);
    uint16_t e_shentsize = rd16(elf + 46);
    uint16_t e_shnum     = rd16(elf + 48);
    if (e_shnum == 0U || e_shentsize < 40U ||
        (size_t)e_shoff + (size_t)e_shnum * (size_t)e_shentsize > elf_len) {
        set_err(err_buf, err_cap, "corrupt section header table");
        return -4;
    }

    elf32_shdr_t *shdrs = (elf32_shdr_t *)calloc(e_shnum, sizeof(elf32_shdr_t));
    size_t *sec_off = (size_t *)calloc(e_shnum, sizeof(size_t));
    if (!shdrs || !sec_off) {
        free(shdrs);
        free(sec_off);
        set_err(err_buf, err_cap, "OOM parsing sections");
        return -5;
    }

    int symtab_idx = -1;
    int strtab_idx = -1;
    size_t total_alloc = 0U;

    /* Pass 1: Read section headers and compute allocatable image layout */
    for (uint16_t i = 0; i < e_shnum; i++) {
        read_shdr(elf + e_shoff + (size_t)i * e_shentsize, &shdrs[i]);
        if (shdrs[i].sh_type == SHT_SYMTAB) {
            symtab_idx = (int)i;
            strtab_idx = (int)shdrs[i].sh_link;
        }
        if ((shdrs[i].sh_flags & SHF_ALLOC) != 0U && shdrs[i].sh_size > 0U) {
            size_t al = (shdrs[i].sh_addralign > 8U) ? shdrs[i].sh_addralign : 8U;
            total_alloc = align_up(total_alloc, al);
            sec_off[i] = total_alloc;
            total_alloc += shdrs[i].sh_size;
        }
    }

    if (symtab_idx < 0 || strtab_idx < 0 || strtab_idx >= (int)e_shnum) {
        free(shdrs);
        free(sec_off);
        set_err(err_buf, err_cap, "missing symtab/strtab");
        return -6;
    }

    const elf32_shdr_t *sym_sh = &shdrs[symtab_idx];
    const elf32_shdr_t *str_sh = &shdrs[strtab_idx];
    if (sym_sh->sh_entsize < 16U ||
        sym_sh->sh_offset + sym_sh->sh_size > elf_len ||
        str_sh->sh_offset + str_sh->sh_size > elf_len) {
        free(shdrs);
        free(sec_off);
        set_err(err_buf, err_cap, "corrupt symtab/strtab bounds");
        return -6;
    }

    uint32_t sym_count = sym_sh->sh_size / sym_sh->sh_entsize;
    const uint8_t *sym_data = elf + sym_sh->sh_offset;
    const char *str_data = (const char *)(elf + str_sh->sh_offset);

    /* Count SHN_COMMON symbols & reserve space for ARM32 >32MiB call veneers */
    size_t common_base = align_up(total_alloc, 8U);
    size_t common_cursor = common_base;
    uint32_t max_veneers = 0U;
    for (uint32_t i = 0; i < sym_count; i++) {
        const uint8_t *sp = sym_data + (size_t)i * sym_sh->sh_entsize;
        uint16_t shndx = rd16(sp + 14);
        if (shndx == SHN_COMMON) {
            uint32_t al = rd32(sp + 4);
            uint32_t sz = rd32(sp + 8);
            common_cursor = align_up(common_cursor, al > 8U ? al : 8U);
            common_cursor += sz;
        } else if (shndx == SHN_UNDEF && i > 0U) {
            max_veneers++;
        }
    }

    size_t veneer_base = align_up(common_cursor, 8U);
    size_t final_size = veneer_base + (size_t)max_veneers * 8U;

    void *mem_raw = malloc(final_size + 32U);
    uintptr_t *sym_addrs = (uintptr_t *)calloc(sym_count, sizeof(uintptr_t));
    uintptr_t *sym_veneers = (uintptr_t *)calloc(sym_count, sizeof(uintptr_t));
    if (!mem_raw || !sym_addrs || !sym_veneers) {
        free(mem_raw);
        free(sym_addrs);
        free(sym_veneers);
        free(shdrs);
        free(sec_off);
        set_err(err_buf, err_cap, "OOM allocating module image");
        return -7;
    }

    uint8_t *mem_base = (uint8_t *)align_up((uintptr_t)mem_raw, 32U);
    memset(mem_base, 0, final_size);

    /* Pass 2: Copy PROGBITS / INIT_ARRAY into image (NOBITS already zeroed) */
    for (uint16_t i = 0; i < e_shnum; i++) {
        if ((shdrs[i].sh_flags & SHF_ALLOC) != 0U && shdrs[i].sh_size > 0U &&
            shdrs[i].sh_type != SHT_NOBITS) {
            if (shdrs[i].sh_offset + shdrs[i].sh_size > elf_len) {
                set_err(err_buf, err_cap, "section exceeds ELF size");
                goto fail;
            }
            memcpy(mem_base + sec_off[i], elf + shdrs[i].sh_offset, shdrs[i].sh_size);
        }
    }

    /* Pass 3: Resolve all symbols (internal + SHN_COMMON + external host export table) */
    common_cursor = common_base;
    uintptr_t entry_addr = 0U;
    for (uint32_t i = 1U; i < sym_count; i++) {
        const uint8_t *sp = sym_data + (size_t)i * sym_sh->sh_entsize;
        uint32_t st_name  = rd32(sp + 0);
        uint32_t st_value = rd32(sp + 4);
        uint32_t st_size  = rd32(sp + 8);
        uint8_t  st_info  = sp[12];
        uint16_t st_shndx = rd16(sp + 14);
        const char *sname = (st_name < str_sh->sh_size) ? (str_data + st_name) : "";

        if (st_shndx == SHN_UNDEF) {
            if (!sname[0]) {
                sym_addrs[i] = 0U;
                continue;
            }
            uintptr_t resolved = epapp_lookup_symbol(symtab, symtab_count, sname);
            if (resolved == 0U && (st_info >> 4) != 2U /* not STB_WEAK */) {
                char eb[96];
                snprintf(eb, sizeof(eb), "unresolved symbol: %s", sname);
                set_err(err_buf, err_cap, eb);
                goto fail;
            }
            sym_addrs[i] = resolved;
        } else if (st_shndx == SHN_ABS) {
            sym_addrs[i] = (uintptr_t)st_value;
        } else if (st_shndx == SHN_COMMON) {
            common_cursor = align_up(common_cursor, st_value > 8U ? st_value : 8U);
            sym_addrs[i] = (uintptr_t)(mem_base + common_cursor);
            common_cursor += st_size;
        } else if (st_shndx < e_shnum) {
            sym_addrs[i] = (uintptr_t)(mem_base + sec_off[st_shndx] + st_value);
            if (sname[0] && strcmp(sname, hdr.entry_sym) == 0) {
                entry_addr = sym_addrs[i];
            }
        }
    }

    if (entry_addr == 0U) {
        char eb[96];
        snprintf(eb, sizeof(eb), "entry symbol not found: %s", hdr.entry_sym);
        set_err(err_buf, err_cap, eb);
        goto fail;
    }

    /* Pass 4: Apply ARM32 SHT_REL relocations */
    size_t veneer_cursor = veneer_base;
    uint32_t reloc_cnt = 0U;
    uint32_t veneer_cnt = 0U;

    for (uint16_t i = 0; i < e_shnum; i++) {
        if (shdrs[i].sh_type != SHT_REL) continue;
        uint32_t target_sec = shdrs[i].sh_info;
        if (target_sec >= e_shnum || (shdrs[target_sec].sh_flags & SHF_ALLOC) == 0U) {
            continue; /* Skip debug/non-alloc section relocations */
        }
        if (shdrs[i].sh_entsize < 8U || shdrs[i].sh_offset + shdrs[i].sh_size > elf_len) {
            set_err(err_buf, err_cap, "corrupt SHT_REL section");
            goto fail;
        }

        uint32_t rcount = shdrs[i].sh_size / shdrs[i].sh_entsize;
        const uint8_t *rdata = elf + shdrs[i].sh_offset;
        uint8_t *tbase = mem_base + sec_off[target_sec];

        for (uint32_t r = 0; r < rcount; r++) {
            const uint8_t *rp = rdata + (size_t)r * shdrs[i].sh_entsize;
            uint32_t r_offset = rd32(rp + 0);
            uint32_t r_info   = rd32(rp + 4);
            uint32_t r_type   = r_info & 0xFFU;
            uint32_t r_sym    = r_info >> 8;

            if (r_sym >= sym_count || r_offset + 4U > shdrs[target_sec].sh_size) {
                set_err(err_buf, err_cap, "relocation out of bounds");
                goto fail;
            }

            uint8_t *loc = tbase + r_offset;
            uintptr_t P = (uintptr_t)loc;
            uintptr_t S = sym_addrs[r_sym];

            switch (r_type) {
                case R_ARM_NONE:
                case R_ARM_V4BX:
                    break;
                case R_ARM_ABS32:
                case R_ARM_TARGET1: {
                    uint32_t a = rd32(loc);
                    wr32(loc, (uint32_t)(a + (uint32_t)S));
                    break;
                }
                case R_ARM_REL32: {
                    uint32_t a = rd32(loc);
                    wr32(loc, (uint32_t)(a + (uint32_t)S - (uint32_t)P));
                    break;
                }
                case R_ARM_PREL31: {
                    uint32_t orig = rd32(loc);
                    int32_t a = (int32_t)(orig & 0x7FFFFFFFU);
                    if (a & 0x40000000) a |= (int32_t)0x80000000;
                    int32_t v = a + (int32_t)((intptr_t)S - (intptr_t)P);
                    wr32(loc, (orig & 0x80000000U) | ((uint32_t)v & 0x7FFFFFFFU));
                    break;
                }
                case R_ARM_PC24:
                case R_ARM_CALL:
                case R_ARM_JUMP24: {
                    uint32_t insn = rd32(loc);
                    int32_t addend = (int32_t)(insn & 0x00FFFFFFU);
                    if (addend & 0x00800000) addend |= (int32_t)0xFF000000;
                    intptr_t disp = ((intptr_t)S - (intptr_t)P) + ((intptr_t)addend << 2);

                    /* If external target is >32 MiB away (e.g. 64 MiB DRAM), auto-emit 8-byte veneer */
                    if (disp < -33554432 || disp > 33554428) {
                        uintptr_t vaddr = sym_veneers[r_sym];
                        if (vaddr == 0U) {
                            if (veneer_cursor + 8U > final_size) {
                                set_err(err_buf, err_cap, "veneer table exhausted");
                                goto fail;
                            }
                            uint8_t *vp = mem_base + veneer_cursor;
                            wr32(vp + 0, 0xE51FF004U); /* ldr pc, [pc, #-4] */
                            wr32(vp + 4, (uint32_t)S);
                            vaddr = (uintptr_t)vp;
                            sym_veneers[r_sym] = vaddr;
                            veneer_cursor += 8U;
                            veneer_cnt++;
                        }
                        disp = ((intptr_t)vaddr - (intptr_t)P) - 8;
                        if (disp < -33554432 || disp > 33554428) {
                            set_err(err_buf, err_cap, "veneer branch out of range");
                            goto fail;
                        }
                    }
                    uint32_t imm24 = ((uint32_t)(disp >> 2)) & 0x00FFFFFFU;
                    wr32(loc, (insn & 0xFF000000U) | imm24);
                    break;
                }
                default: {
                    char eb[64];
                    snprintf(eb, sizeof(eb), "unsupported ARM reloc type %lu", (unsigned long)r_type);
                    set_err(err_buf, err_cap, eb);
                    goto fail;
                }
            }
            reloc_cnt++;
        }
    }

    free(sym_veneers);
    free(sym_addrs);
    free(shdrs);
    free(sec_off);

    out->mem_raw      = mem_raw;
    out->mem_base     = mem_base;
    out->mem_size     = final_size;
    out->entry_addr   = entry_addr;
    out->flags        = hdr.flags;
    out->reloc_count  = reloc_cnt;
    out->veneer_count = veneer_cnt;
    return 0;

fail:
    free(mem_raw);
    free(sym_veneers);
    free(sym_addrs);
    free(shdrs);
    free(sec_off);
    return -8;
}

void epapp_unload(epapp_loaded_t *mod)
{
    if (!mod) return;
    if (mod->mem_raw) {
        free(mod->mem_raw);
    }
    memset(mod, 0, sizeof(*mod));
}

#ifndef EPASS_HOST_TEST

int epapp_run_file_ex(const char *ff_path, int argc, char **argv, char *err_buf, size_t err_cap)
{
    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }
    if (!ff_path || !ff_path[0]) {
        set_err(err_buf, err_cap, "应用文件路径无效");
        return -1;
    }

    FIL f;
    FRESULT ofr = f_open(&f, ff_path, FA_READ);
    if (ofr != FR_OK) {
        printf("[epapp] open failed (fr=%d): %s\n", (int)ofr, ff_path);
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "无法打开文件 (fr=%d)", (int)ofr);
        }
        return -2;
    }
    FSIZE_t fsz = f_size(&f);
    if (fsz < EPAPP_HDR_SIZE || fsz > 2U * 1024U * 1024U) {
        f_close(&f);
        printf("[epapp] invalid file size %lu: %s\n", (unsigned long)fsz, ff_path);
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "文件尺寸异常 (%lu B)", (unsigned long)fsz);
        }
        return -3;
    }

    uint8_t *pkg = (uint8_t *)malloc((size_t)fsz);
    if (!pkg) {
        f_close(&f);
        printf("[epapp] OOM reading %lu B: %s\n", (unsigned long)fsz, ff_path);
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "内存不足（需 %lu KB）", (unsigned long)((fsz + 1023U) / 1024U));
        }
        return -4;
    }
    UINT br = 0;
    FRESULT fr = f_read(&f, pkg, (UINT)fsz, &br);
    f_close(&f);
    if (fr != FR_OK || br != (UINT)fsz) {
        free(pkg);
        printf("[epapp] read error fr=%d (%u/%lu): %s\n", (int)fr, br, (unsigned long)fsz, ff_path);
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "读取失败 (fr=%d)", (int)fr);
        }
        return -5;
    }

    epapp_loaded_t mod;
    char err[128] = {0};
    int rc = epapp_load_mem(pkg, (size_t)fsz, g_epapp_symtab, g_epapp_symtab_count,
                            &mod, err, sizeof(err));
    free(pkg);
    if (rc != 0) {
        printf("[epapp] load failed (%d) %s: %s\n", rc, ff_path, err);
        if (err_buf && err_cap > 0U) {
            if (rc == -2) {
                snprintf(err_buf, err_cap, "应用头部无效或 ABI 版本不匹配");
            } else if (rc == -3) {
                snprintf(err_buf, err_cap, "CRC32 校验失败（包已损坏）");
            } else if (strncmp(err, "unresolved symbol:", 18) == 0) {
                const char *sym = err + 18;
                while (*sym == ' ') sym++;
                snprintf(err_buf, err_cap, "符号不兼容: %s", sym);
            } else if (strstr(err, "OOM") != NULL) {
                snprintf(err_buf, err_cap, "内存不足（模块分配失败）");
            } else {
                snprintf(err_buf, err_cap, "%s", err[0] ? err : "模块加载失败");
            }
        }
        return rc;
    }

    /* Flush D-Cache & invalidate I-Cache before jumping to newly relocated ARM code! */
    arm926_dcache_clean_all();
    arm926_icache_invalidate_all();

    printf("[epapp] running %s @ 0x%08lX (mem=%lu B, relocs=%lu, veneers=%lu)\n",
           ff_path, (unsigned long)mod.entry_addr, (unsigned long)mod.mem_size,
           (unsigned long)mod.reloc_count, (unsigned long)mod.veneer_count);

    int app_rc = 0;
    if (mod.flags & EPAPP_FLAG_ARGV) {
        typedef int (*epapp_argv_fn_t)(int, char **);
        epapp_argv_fn_t fn = (epapp_argv_fn_t)mod.entry_addr;
        app_rc = fn(argc, argv);
    } else {
        typedef int (*epapp_void_fn_t)(void);
        epapp_void_fn_t fn = (epapp_void_fn_t)mod.entry_addr;
        app_rc = fn();
    }

    epapp_unload(&mod);
    printf("[epapp] unloaded %s (rc=%d)\n", ff_path, app_rc);
    return app_rc;
}

int epapp_run_file(const char *ff_path, int argc, char **argv)
{
    return epapp_run_file_ex(ff_path, argc, argv, NULL, 0U);
}

#endif /* !EPASS_HOST_TEST */
