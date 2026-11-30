/* ds2lzx - minimal C wrapper exposing libmspack's LZX decoder for
 * Xbox 360 XMemCompress ("LZXD") blocks, callable from Python via ctypes.
 *
 * libmspack (mspack/*.c, mspack/*.h) is LGPL 2.1 - it is used here as a
 * library through its public API; this wrapper file is separate.
 *
 * Xbox 360 block framing inside an LZXD payload:
 *   0xFF, u16be uncompressedSize, u16be compressedSize, <compressed bytes>
 *   or   u16be compressedSize, <compressed bytes>
 */
#include <stdlib.h>
#include <string.h>

#include "mspack/mspack.h"
#include "mspack/lzx.h"

struct mspack_file {
    unsigned char *buf;
    int size;
    int pos;
    int rest;
};

static int ds2_read(struct mspack_file *f, void *buffer, int bytes)
{
    if (f->rest <= 0) {
        if (f->pos >= f->size) return 0;
        if (f->buf[f->pos] == 0xFF) {
            if (f->pos + 5 > f->size) return 0;
            /* [1,2] uncompressed size (unused here), [3,4] compressed size */
            f->rest = (f->buf[f->pos + 3] << 8) | f->buf[f->pos + 4];
            f->pos += 5;
        } else {
            if (f->pos + 2 > f->size) return 0;
            f->rest = (f->buf[f->pos + 0] << 8) | f->buf[f->pos + 1];
            f->pos += 2;
        }
        if (f->rest > f->size - f->pos) f->rest = f->size - f->pos;
    }
    if (bytes > f->rest) bytes = f->rest;
    if (bytes <= 0) return 0;
    memcpy(buffer, f->buf + f->pos, bytes);
    f->pos += bytes;
    f->rest -= bytes;
    return bytes;
}

static int ds2_write(struct mspack_file *f, void *buffer, int bytes)
{
    if (bytes < 0) return 0;
    if (f->pos + bytes > f->size) bytes = f->size - f->pos;
    if (bytes <= 0) return 0;
    memcpy(f->buf + f->pos, buffer, bytes);
    f->pos += bytes;
    return bytes;
}

static void *ds2_alloc(struct mspack_system *self, size_t bytes) { (void)self; return malloc(bytes); }
static void  ds2_free(void *p) { free(p); }
static void  ds2_copy(void *src, void *dst, size_t bytes) { memcpy(dst, src, bytes); }

static struct mspack_system ds2_sys = {
    NULL, NULL, ds2_read, ds2_write, NULL, NULL, NULL,
    ds2_alloc, ds2_free, ds2_copy
};

/* Returns number of bytes written to out, or a negative libmspack error. */
__declspec(dllexport)
int ds2_lzx_decompress(unsigned char *in, int inSize,
                       unsigned char *out, int outSize,
                       int windowBits)
{
    struct mspack_file src, dst;
    struct lzxd_stream *lzx;
    int err;

    src.buf = in;   src.size = inSize;  src.pos = 0; src.rest = 0;
    dst.buf = out;  dst.size = outSize; dst.pos = 0; dst.rest = 0;

    if (windowBits <= 0) windowBits = 17;

    lzx = lzxd_init(&ds2_sys, &src, &dst, windowBits, 0, 256 * 1024,
                    (off_t)outSize);
    if (!lzx) return -1000;

    err = lzxd_decompress(lzx, (off_t)outSize);
    lzxd_free(lzx);

    if (err != MSPACK_ERR_OK && dst.pos == 0) return -err;
    return dst.pos;
}
