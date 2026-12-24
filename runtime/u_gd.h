/*
 * u_gd.h — libgd bindings for the U runtime
 *
 * Linked when the stdlib's Graphics/GD.u module is imported.
 * Provides the C implementations that stdlib_bind.py's GD.*
 * entries expand to. Requires -lgd at link time.
 *
 * Design: each function wraps a libgd call, mapping U's GD.Image
 * handle (which carries an opaque _ptr to a gdImagePtr) to the
 * native struct. The slot table lets us pass integer handles across
 * the U/C boundary safely.
 */

#ifndef U_GD_H
#define U_GD_H

#include <gd.h>
#include <stdlib.h>
#include <string.h>

/* ── Handle table ──────────────────────────────────────────────── */

#define U_GD_MAX_IMAGES 1024
static gdImagePtr u_gd_images[U_GD_MAX_IMAGES];

static int32_t u_gd_slot_alloc(gdImagePtr img) {
    for (int i = 1; i < U_GD_MAX_IMAGES; i++) {
        if (!u_gd_images[i]) {
            u_gd_images[i] = img;
            return (int32_t)i;
        }
    }
    return 0;
}

static gdImagePtr u_gd_get(int32_t slot) {
    if (slot < 1 || slot >= U_GD_MAX_IMAGES) return NULL;
    return u_gd_images[slot];
}

/* ── Image creation ────────────────────────────────────────────── */

static int32_t u_gd_imagecreatetruecolor(int32_t w, int32_t h) {
    gdImagePtr img = gdImageCreateTrueColor(w, h);
    if (!img) return 0;
    return u_gd_slot_alloc(img);
}

static int32_t u_gd_imagecreatefromjpeg(const char *filename) {
    FILE *f = fopen(filename, "rb");
    if (!f) return 0;
    gdImagePtr img = gdImageCreateFromJpeg(f);
    fclose(f);
    if (!img) return 0;
    return u_gd_slot_alloc(img);
}

static int32_t u_gd_imagecreatefrompng(const char *filename) {
    FILE *f = fopen(filename, "rb");
    if (!f) return 0;
    gdImagePtr img = gdImageCreateFromPng(f);
    fclose(f);
    if (!img) return 0;
    return u_gd_slot_alloc(img);
}

static int32_t u_gd_imagecreatefromwebp(const char *filename) {
    FILE *f = fopen(filename, "rb");
    if (!f) return 0;
    gdImagePtr img = gdImageCreateFromWebp(f);
    fclose(f);
    if (!img) return 0;
    return u_gd_slot_alloc(img);
}

static int32_t u_gd_imagecreatefromgif(const char *filename) {
    FILE *f = fopen(filename, "rb");
    if (!f) return 0;
    gdImagePtr img = gdImageCreateFromGif(f);
    fclose(f);
    if (!img) return 0;
    return u_gd_slot_alloc(img);
}

static int32_t u_gd_imagecreatefromstring(const uint8_t *data, int32_t len) {
    gdImagePtr img = gdImageCreateFromPngPtr(len, (void *)data);
    if (!img) img = gdImageCreateFromJpegPtr(len, (void *)data);
    if (!img) img = gdImageCreateFromGifPtr(len, (void *)data);
    if (!img) img = gdImageCreateFromWebpPtr(len, (void *)data);
    if (!img) return 0;
    return u_gd_slot_alloc(img);
}

/* ── Image output ──────────────────────────────────────────────── */

static int32_t u_gd_imagejpeg(int32_t slot, const char *filename, int32_t quality) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    if (filename && filename[0]) {
        FILE *f = fopen(filename, "wb");
        if (!f) return 0;
        gdImageJpeg(img, f, quality);
        fclose(f);
        return 1;
    }
    /* TODO: return bytes when filename is empty */
    return 0;
}

static int32_t u_gd_imagepng(int32_t slot, const char *filename, int32_t quality) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    if (filename && filename[0]) {
        FILE *f = fopen(filename, "wb");
        if (!f) return 0;
        gdImagePngEx(img, f, quality);
        fclose(f);
        return 1;
    }
    return 0;
}

static int32_t u_gd_imagewebp(int32_t slot, const char *filename, int32_t quality) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    if (filename && filename[0]) {
        FILE *f = fopen(filename, "wb");
        if (!f) return 0;
        gdImageWebp(img, f, quality);
        fclose(f);
        return 1;
    }
    return 0;
}

static int32_t u_gd_imagegif(int32_t slot, const char *filename) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    if (filename && filename[0]) {
        FILE *f = fopen(filename, "wb");
        if (!f) return 0;
        gdImageGif(img, f);
        fclose(f);
        return 1;
    }
    return 0;
}

/* ── Color ─────────────────────────────────────────────────────── */

static int32_t u_gd_imagecolorallocate(int32_t slot, int32_t r, int32_t g, int32_t b) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return -1;
    return gdImageColorAllocate(img, r, g, b);
}

static int32_t u_gd_imagecolorallocatealpha(int32_t slot, int32_t r, int32_t g, int32_t b, int32_t a) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return -1;
    return gdImageColorAllocateAlpha(img, r, g, b, a);
}

/* ── Copy / resize ─────────────────────────────────────────────── */

static int32_t u_gd_imagecopy(int32_t dst, int32_t src,
                               int32_t dx, int32_t dy, int32_t sx, int32_t sy,
                               int32_t w, int32_t h) {
    gdImagePtr d = u_gd_get(dst), s = u_gd_get(src);
    if (!d || !s) return 0;
    gdImageCopy(d, s, dx, dy, sx, sy, w, h);
    return 1;
}

static int32_t u_gd_imagecopyresampled(int32_t dst, int32_t src,
                                        int32_t dx, int32_t dy, int32_t sx, int32_t sy,
                                        int32_t dw, int32_t dh, int32_t sw, int32_t sh) {
    gdImagePtr d = u_gd_get(dst), s = u_gd_get(src);
    if (!d || !s) return 0;
    gdImageCopyResampled(d, s, dx, dy, sx, sy, dw, dh, sw, sh);
    return 1;
}

static int32_t u_gd_imagecopyresized(int32_t dst, int32_t src,
                                      int32_t dx, int32_t dy, int32_t sx, int32_t sy,
                                      int32_t dw, int32_t dh, int32_t sw, int32_t sh) {
    gdImagePtr d = u_gd_get(dst), s = u_gd_get(src);
    if (!d || !s) return 0;
    gdImageCopyResized(d, s, dx, dy, sx, sy, dw, dh, sw, sh);
    return 1;
}

/* ── Dimensions ────────────────────────────────────────────────── */

static int32_t u_gd_imagesx(int32_t slot) {
    gdImagePtr img = u_gd_get(slot);
    return img ? gdImageSX(img) : 0;
}

static int32_t u_gd_imagesy(int32_t slot) {
    gdImagePtr img = u_gd_get(slot);
    return img ? gdImageSY(img) : 0;
}

/* ── Transforms ────────────────────────────────────────────────── */

static int32_t u_gd_imagerotate(int32_t slot, double angle, int32_t bg) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImagePtr rotated = gdImageRotateInterpolated(img, (float)angle, bg);
    if (!rotated) return 0;
    return u_gd_slot_alloc(rotated);
}

static int32_t u_gd_imageflip(int32_t slot, int32_t mode) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    if (mode == 1) gdImageFlipHorizontal(img);
    else if (mode == 2) gdImageFlipVertical(img);
    else if (mode == 3) gdImageFlipBoth(img);
    return 1;
}

/* ── Drawing ───────────────────────────────────────────────────── */

static int32_t u_gd_imagesetpixel(int32_t slot, int32_t x, int32_t y, int32_t color) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageSetPixel(img, x, y, color);
    return 1;
}

static int32_t u_gd_imageline(int32_t slot, int32_t x1, int32_t y1,
                               int32_t x2, int32_t y2, int32_t color) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageLine(img, x1, y1, x2, y2, color);
    return 1;
}

static int32_t u_gd_imagerectangle(int32_t slot, int32_t x1, int32_t y1,
                                    int32_t x2, int32_t y2, int32_t color) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageRectangle(img, x1, y1, x2, y2, color);
    return 1;
}

static int32_t u_gd_imagefilledrectangle(int32_t slot, int32_t x1, int32_t y1,
                                          int32_t x2, int32_t y2, int32_t color) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageFilledRectangle(img, x1, y1, x2, y2, color);
    return 1;
}

static int32_t u_gd_imageellipse(int32_t slot, int32_t cx, int32_t cy,
                                  int32_t w, int32_t h, int32_t color) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageEllipse(img, cx, cy, w, h, color);
    return 1;
}

static int32_t u_gd_imagefilledellipse(int32_t slot, int32_t cx, int32_t cy,
                                        int32_t w, int32_t h, int32_t color) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageFilledEllipse(img, cx, cy, w, h, color);
    return 1;
}

static int32_t u_gd_imagefill(int32_t slot, int32_t x, int32_t y, int32_t color) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageFill(img, x, y, color);
    return 1;
}

/* ── Cleanup ───────────────────────────────────────────────────── */

static int32_t u_gd_imagedestroy(int32_t slot) {
    gdImagePtr img = u_gd_get(slot);
    if (!img) return 0;
    gdImageDestroy(img);
    u_gd_images[slot] = NULL;
    return 1;
}

/* ── Image info (getimagesize without loading full image) ───────── */

static int32_t u_gd_detect_type(const char *filename) {
    FILE *f = fopen(filename, "rb");
    if (!f) return 0;
    unsigned char magic[12];
    size_t n = fread(magic, 1, 12, f);
    fclose(f);
    if (n < 4) return 0;
    if (magic[0] == 0xFF && magic[1] == 0xD8) return 2;       /* JPEG */
    if (magic[0] == 0x89 && magic[1] == 'P' && magic[2] == 'N' && magic[3] == 'G') return 3; /* PNG */
    if (magic[0] == 'G' && magic[1] == 'I' && magic[2] == 'F') return 1; /* GIF */
    if (magic[0] == 'B' && magic[1] == 'M') return 6;         /* BMP */
    if (n >= 12 && magic[0] == 'R' && magic[1] == 'I' && magic[2] == 'F' && magic[3] == 'F'
        && magic[8] == 'W' && magic[9] == 'E' && magic[10] == 'B' && magic[11] == 'P') return 18; /* WebP */
    return 0;
}

#endif /* U_GD_H */
