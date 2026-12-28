#pragma once

#include "common.h"

bool     mem_init(void);
uintptr_t mem_image_base(void);
size_t   mem_image_size(void);

/* Rebase a link-time address (default 0x00400000) to live image base */
uintptr_t mem_rebase(uint32_t link_addr);

/* VirtualQuery-safe byte pattern scan over the main module image.
 * mask: 'x' = exact byte match, '?' = wildcard. */
void *mem_scan(const uint8_t *pattern, const char *mask, size_t len);

/* Scan a specific address range safely */
void *mem_scan_range(uintptr_t start, size_t size, const uint8_t *pattern, const char *mask, size_t len);

/* Safely write bytes (restores valid oldProt, flushes icache if exec) */
bool mem_write(void *dst, const void *src, size_t len, bool is_code);

/* One-time PAGE_READWRITE unlock for mutable data locations */
bool mem_make_writable(void *addr, size_t len);

/* Install a 5-byte relative JMP (E9 rel32) + optional NOP padding */
bool mem_install_jmp(void *src, void *dst, size_t patch_len);

/* Install a 5-byte relative CALL (E8 rel32) + optional NOP padding */
bool mem_install_call(void *src, void *dst, size_t patch_len);

/* Create an executable trampoline for stolen_len bytes (>=5), relocating
 * any leading relative E8/E9 if present, and patch src to JMP to hook. */
void *mem_hook_trampoline(void *src, size_t stolen_len, void *hook);
