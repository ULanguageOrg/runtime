/* u_compress.h — deflate / zlib / gzip via zlib.
 * HTTP effectively assumes this: `Accept-Encoding: gzip` is sent by every
 * client and honoured by every server, so a client without it either lies in
 * its headers or wastes bandwidth. All three container formats are exposed
 * because they are NOT interchangeable — gzip for HTTP and files, zlib for
 * PNG and protocols, raw deflate when the container is supplied elsewhere. */
#ifndef U_COMPRESS_H
#define U_COMPRESS_H
#include <zlib.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum { U_Z_RAW = -15, U_Z_ZLIB = 15, U_Z_GZIP = 31 } UZWindow;

/* Upper bound for a compressed payload, so callers can size a buffer once. */
static inline size_t u_z_bound(size_t n) { return compressBound((uLong)n) + 32; }

static inline long u_z_compress(const unsigned char* in, size_t n,
                                unsigned char* out, size_t cap,
                                int level, UZWindow window) {
    z_stream s; memset(&s, 0, sizeof(s));
    if (deflateInit2(&s, level, Z_DEFLATED, (int)window, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK) return -1;
    s.next_in = (Bytef*)in;  s.avail_in = (uInt)n;
    s.next_out = (Bytef*)out; s.avail_out = (uInt)cap;
    int rc = deflate(&s, Z_FINISH);
    long produced = (long)(cap - s.avail_out);
    deflateEnd(&s);
    return (rc == Z_STREAM_END) ? produced : -1;
}

static inline long u_z_decompress(const unsigned char* in, size_t n,
                                  unsigned char* out, size_t cap,
                                  UZWindow window) {
    z_stream s; memset(&s, 0, sizeof(s));
    if (inflateInit2(&s, (int)window) != Z_OK) return -1;
    s.next_in = (Bytef*)in;  s.avail_in = (uInt)n;
    s.next_out = (Bytef*)out; s.avail_out = (uInt)cap;
    int rc = inflate(&s, Z_FINISH);
    long produced = (long)(cap - s.avail_out);
    inflateEnd(&s);
    return (rc == Z_STREAM_END) ? produced : -1;
}

/* Convenience wrappers naming the container explicitly. */
static inline long u_gzip(const unsigned char* in, size_t n,
                          unsigned char* out, size_t cap) {
    return u_z_compress(in, n, out, cap, Z_DEFAULT_COMPRESSION, U_Z_GZIP);
}
static inline long u_gunzip(const unsigned char* in, size_t n,
                            unsigned char* out, size_t cap) {
    return u_z_decompress(in, n, out, cap, U_Z_GZIP);
}
static inline long u_deflate(const unsigned char* in, size_t n,
                             unsigned char* out, size_t cap) {
    return u_z_compress(in, n, out, cap, Z_DEFAULT_COMPRESSION, U_Z_ZLIB);
}
static inline long u_inflate(const unsigned char* in, size_t n,
                             unsigned char* out, size_t cap) {
    return u_z_decompress(in, n, out, cap, U_Z_ZLIB);
}
static inline uint32_t u_crc32(const unsigned char* d, size_t n) {
    return (uint32_t)crc32(crc32(0L, Z_NULL, 0), (const Bytef*)d, (uInt)n);
}

/* ── Streaming deflate/inflate (PHP deflate_init/deflate_add/inflate_init/inflate_add) ── */

typedef struct {
    z_stream    stream;
    int         window;   /* UZWindow value */
    int         level;
    int         init;     /* 1 if initialized */
} UZStream;

/* Create a streaming deflate context.  encoding: U_Z_RAW, U_Z_ZLIB, or U_Z_GZIP. */
static inline UZStream* u_z_deflate_init(int encoding, int level) {
    UZStream* ctx = (UZStream*)calloc(1, sizeof(UZStream));
    if (!ctx) return NULL;
    ctx->window = encoding;
    ctx->level = (level < 0) ? Z_DEFAULT_COMPRESSION : level;
    if (deflateInit2(&ctx->stream, ctx->level, Z_DEFLATED,
                     ctx->window, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        free(ctx);
        return NULL;
    }
    ctx->init = 1;
    return ctx;
}

/* Feed data to a streaming deflate context.  flush_mode: Z_NO_FLUSH, Z_SYNC_FLUSH, Z_FINISH.
 * Returns a newly allocated buffer of compressed data; sets *out_len. */
static inline unsigned char* u_z_deflate_add(UZStream* ctx, const unsigned char* in,
                                             size_t in_len, int flush_mode, size_t* out_len) {
    *out_len = 0;
    if (!ctx || !ctx->init) return NULL;
    size_t cap = deflateBound(&ctx->stream, (uLong)in_len) + 64;
    unsigned char* out = (unsigned char*)malloc(cap);
    if (!out) return NULL;

    ctx->stream.next_in  = (Bytef*)in;
    ctx->stream.avail_in = (uInt)in_len;
    ctx->stream.next_out = (Bytef*)out;
    ctx->stream.avail_out = (uInt)cap;

    int rc = deflate(&ctx->stream, flush_mode);
    if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
        free(out);
        return NULL;
    }
    *out_len = cap - ctx->stream.avail_out;
    return out;
}

/* Destroy a streaming deflate context. */
static inline void u_z_deflate_free(UZStream* ctx) {
    if (!ctx) return;
    if (ctx->init) deflateEnd(&ctx->stream);
    free(ctx);
}

/* Create a streaming inflate context.  encoding: U_Z_RAW, U_Z_ZLIB, or U_Z_GZIP. */
static inline UZStream* u_z_inflate_init(int encoding) {
    UZStream* ctx = (UZStream*)calloc(1, sizeof(UZStream));
    if (!ctx) return NULL;
    ctx->window = encoding;
    if (inflateInit2(&ctx->stream, ctx->window) != Z_OK) {
        free(ctx);
        return NULL;
    }
    ctx->init = 1;
    return ctx;
}

/* Feed data to a streaming inflate context.  flush_mode: Z_NO_FLUSH or Z_FINISH.
 * Returns a newly allocated buffer of decompressed data; sets *out_len. */
static inline unsigned char* u_z_inflate_add(UZStream* ctx, const unsigned char* in,
                                             size_t in_len, int flush_mode, size_t* out_len) {
    *out_len = 0;
    if (!ctx || !ctx->init) return NULL;
    /* Grow output dynamically — decompressed data can be much larger. */
    size_t cap = in_len * 4 + 4096;
    size_t total = 0;
    unsigned char* out = (unsigned char*)malloc(cap);
    if (!out) return NULL;

    ctx->stream.next_in  = (Bytef*)in;
    ctx->stream.avail_in = (uInt)in_len;

    for (;;) {
        ctx->stream.next_out  = (Bytef*)(out + total);
        ctx->stream.avail_out = (uInt)(cap - total);
        int rc = inflate(&ctx->stream, flush_mode);
        total = cap - ctx->stream.avail_out;
        if (rc == Z_STREAM_END) break;
        if (rc != Z_OK && rc != Z_BUF_ERROR) { free(out); return NULL; }
        if (ctx->stream.avail_out == 0) {
            cap *= 2;
            out = (unsigned char*)realloc(out, cap);
            if (!out) return NULL;
        }
        if (ctx->stream.avail_in == 0) break;
    }
    *out_len = total;
    return out;
}

/* Destroy a streaming inflate context. */
static inline void u_z_inflate_free(UZStream* ctx) {
    if (!ctx) return;
    if (ctx->init) inflateEnd(&ctx->stream);
    free(ctx);
}

/* ── Gzip file I/O (PHP gzopen/gzread/gzwrite/gzclose/gzgets/gzeof) ─── */

typedef struct {
    gzFile gz;
} UGzFile;

static inline UGzFile* u_gz_open(const char* path, const char* mode) {
    gzFile gz = gzopen(path, mode);
    if (!gz) return NULL;
    UGzFile* f = (UGzFile*)malloc(sizeof(UGzFile));
    f->gz = gz;
    return f;
}

/* Read up to len bytes. Returns bytes actually read, 0 on EOF, -1 on error. */
static inline long u_gz_read(UGzFile* f, unsigned char* buf, size_t len) {
    if (!f || !f->gz) return -1;
    int n = gzread(f->gz, buf, (unsigned)len);
    return (long)n;
}

/* Write len bytes. Returns bytes written or -1 on error. */
static inline long u_gz_write(UGzFile* f, const unsigned char* buf, size_t len) {
    if (!f || !f->gz) return -1;
    int n = gzwrite(f->gz, buf, (unsigned)len);
    return (long)n;
}

/* Read one line up to max_len-1 chars. Returns the line or NULL on EOF/error. */
static inline char* u_gz_gets(UGzFile* f, char* buf, int max_len) {
    if (!f || !f->gz) return NULL;
    return gzgets(f->gz, buf, max_len);
}

/* Write a NUL-terminated string. Returns bytes written or -1. */
static inline long u_gz_puts(UGzFile* f, const char* s) {
    if (!f || !f->gz) return -1;
    return (long)gzputs(f->gz, s);
}

static inline int u_gz_eof(UGzFile* f) {
    if (!f || !f->gz) return 1;
    return gzeof(f->gz);
}

static inline int u_gz_close(UGzFile* f) {
    if (!f) return -1;
    int rc = gzclose(f->gz);
    free(f);
    return rc == Z_OK ? 0 : -1;
}

/* Seek within a gzip file. whence: SEEK_SET, SEEK_CUR. Returns new offset or -1. */
static inline long u_gz_seek(UGzFile* f, long offset, int whence) {
    if (!f || !f->gz) return -1;
    return (long)gzseek(f->gz, (z_off_t)offset, whence);
}

static inline long u_gz_tell(UGzFile* f) {
    if (!f || !f->gz) return -1;
    return (long)gztell(f->gz);
}

/* Rewind to beginning. */
static inline int u_gz_rewind(UGzFile* f) {
    if (!f || !f->gz) return -1;
    return gzrewind(f->gz);
}

/* Convenience: compress an entire file to gzip. Returns compressed size or -1. */
static inline long u_gz_compress_file(const char* src, const char* dst) {
    FILE* fin = fopen(src, "rb");
    if (!fin) return -1;
    gzFile gzout = gzopen(dst, "wb9");
    if (!gzout) { fclose(fin); return -1; }
    unsigned char buf[65536];
    long total = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fin)) > 0) {
        int w = gzwrite(gzout, buf, (unsigned)n);
        if (w <= 0) { fclose(fin); gzclose(gzout); return -1; }
        total += w;
    }
    fclose(fin);
    gzclose(gzout);
    return total;
}

/* Convenience: decompress a gzip file. Returns decompressed size or -1. */
static inline long u_gz_decompress_file(const char* src, const char* dst) {
    gzFile gzin = gzopen(src, "rb");
    if (!gzin) return -1;
    FILE* fout = fopen(dst, "wb");
    if (!fout) { gzclose(gzin); return -1; }
    unsigned char buf[65536];
    long total = 0;
    int n;
    while ((n = gzread(gzin, buf, sizeof buf)) > 0) {
        if (fwrite(buf, 1, (size_t)n, fout) != (size_t)n) {
            fclose(fout); gzclose(gzin); return -1;
        }
        total += n;
    }
    fclose(fout);
    gzclose(gzin);
    return total;
}

#endif /* U_COMPRESS_H */
