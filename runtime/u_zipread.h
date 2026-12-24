/*
 * u_zipread.h — Read files from a zip archive appended to this binary.
 * The binary is an ELF+ZIP polyglot (like redbean).
 *
 * Usage:
 *   u_zip_init(argv[0])           — open self, find zip tail
 *   u_zip_extract(name, &len)     — extract a file by name, returns malloc'd buf
 *   u_zip_has(name)               — check if a file exists in the zip
 *   u_zip_list()                  — list all files in the zip
 */
#ifndef U_ZIPREAD_H
#define U_ZIPREAD_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define EOCD_SIG 0x06054b50
#define CD_SIG   0x02014b50
#define LF_SIG   0x04034b50

typedef struct {
    char* name;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint32_t local_header_offset; /* adjusted to absolute file position */
    uint16_t compression;
} UZipEntry;

typedef struct {
    FILE* fp;
    UZipEntry* entries;
    int count;
    int valid;
} UZipSelf;

static UZipSelf _g_zip = {0};

static uint16_t _zip_u16(const uint8_t* p) { return p[0] | (p[1] << 8); }
static uint32_t _zip_u32(const uint8_t* p) { return p[0] | (p[1]<<8) | (p[2]<<16) | ((uint32_t)p[3]<<24); }

static int u_zip_init(const char* argv0) {
    FILE* fp = fopen(argv0, "rb");
    if (!fp) fp = fopen("/proc/self/exe", "rb");
    if (!fp) return 0;

    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    int search = fsize < 65536 ? (int)fsize : 65536;
    uint8_t* buf = (uint8_t*)malloc(search);
    fseek(fp, fsize - search, SEEK_SET);
    fread(buf, 1, search, fp);

    /* Find EOCD scanning backwards */
    int eocd_off = -1;
    for (int i = search - 22; i >= 0; i--) {
        if (_zip_u32(buf + i) == EOCD_SIG) { eocd_off = i; break; }
    }
    if (eocd_off < 0) { free(buf); fclose(fp); return 0; }

    uint16_t num_entries = _zip_u16(buf + eocd_off + 10);
    uint32_t cd_size = _zip_u32(buf + eocd_off + 12);
    uint32_t cd_offset_raw = _zip_u32(buf + eocd_off + 16);
    free(buf);

    /* Compute absolute position of EOCD in the file */
    long eocd_abs = (fsize - search) + eocd_off;

    /* The central directory sits just before the EOCD.
       In an appended zip, cd_offset_raw is relative to the zip start,
       but the CD's actual position is eocd_abs - cd_size.
       The delta tells us where the zip's "offset 0" is in the file. */
    long cd_abs = eocd_abs - cd_size;
    long zip_base = cd_abs - (long)cd_offset_raw;  /* adjustment for appended zip */

    /* Verify CD signature at computed position */
    fseek(fp, cd_abs, SEEK_SET);
    uint8_t sig[4];
    fread(sig, 1, 4, fp);
    if (_zip_u32(sig) != CD_SIG) { fclose(fp); return 0; }

    _g_zip.entries = (UZipEntry*)calloc(num_entries, sizeof(UZipEntry));
    _g_zip.count = num_entries;
    _g_zip.fp = fp;
    _g_zip.valid = 1;

    fseek(fp, cd_abs, SEEK_SET);
    uint8_t cdbuf[46];
    for (int i = 0; i < num_entries; i++) {
        fread(cdbuf, 1, 46, fp);
        if (_zip_u32(cdbuf) != CD_SIG) break;
        uint16_t name_len = _zip_u16(cdbuf + 28);
        uint16_t extra_len = _zip_u16(cdbuf + 30);
        uint16_t comment_len = _zip_u16(cdbuf + 32);

        _g_zip.entries[i].compression = _zip_u16(cdbuf + 10);
        _g_zip.entries[i].compressed_size = _zip_u32(cdbuf + 20);
        _g_zip.entries[i].uncompressed_size = _zip_u32(cdbuf + 24);
        /* Adjust local header offset by the zip base */
        _g_zip.entries[i].local_header_offset = _zip_u32(cdbuf + 42) + (uint32_t)zip_base;

        _g_zip.entries[i].name = (char*)malloc(name_len + 1);
        fread(_g_zip.entries[i].name, 1, name_len, fp);
        _g_zip.entries[i].name[name_len] = 0;
        fseek(fp, extra_len + comment_len, SEEK_CUR);
    }
    return num_entries;
}

static int u_zip_has(const char* name) {
    for (int i = 0; i < _g_zip.count; i++)
        if (_g_zip.entries[i].name && strcmp(_g_zip.entries[i].name, name) == 0) return 1;
    return 0;
}

static char* u_zip_extract(const char* name, int* out_len) {
    if (!_g_zip.valid) return NULL;
    for (int i = 0; i < _g_zip.count; i++) {
        if (!_g_zip.entries[i].name || strcmp(_g_zip.entries[i].name, name) != 0) continue;
        if (_g_zip.entries[i].compression != 0) return NULL; /* only STORE */

        fseek(_g_zip.fp, _g_zip.entries[i].local_header_offset, SEEK_SET);
        uint8_t lh[30];
        fread(lh, 1, 30, _g_zip.fp);
        if (_zip_u32(lh) != LF_SIG) return NULL;
        uint16_t lh_name_len = _zip_u16(lh + 26);
        uint16_t lh_extra_len = _zip_u16(lh + 28);
        fseek(_g_zip.fp, lh_name_len + lh_extra_len, SEEK_CUR);

        uint32_t sz = _g_zip.entries[i].uncompressed_size;
        char* data = (char*)malloc(sz + 1);
        fread(data, 1, sz, _g_zip.fp);
        data[sz] = 0;
        if (out_len) *out_len = (int)sz;
        return data;
    }
    return NULL;
}

static void u_zip_list(void) {
    for (int i = 0; i < _g_zip.count; i++) {
        if (_g_zip.entries[i].name)
            printf("  %8u  %s\n", _g_zip.entries[i].uncompressed_size, _g_zip.entries[i].name);
    }
    printf("  %d files in embedded zip\n", _g_zip.count);
}

#endif
