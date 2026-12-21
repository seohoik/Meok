/* mk_stream.c: an fz_stream that reads a file in place (WP-2.4, design 4.3 "stream mode", carried C3).
 *
 * A file up to MK_MAX_FILE is read into memory once, so no handle is held and the file can be renamed, replaced or deleted while it is open
 * (C#23). A larger file (a 300 MB scan) is not put in memory: this stream reads it from disk in 128 KiB pieces through a handle that shares
 * read, write and delete, so another program can still rename or replace it and a save over it works. The document keeps the stream; MuPDF
 * seeks as it pleases (the cross-reference table is at the end), so a seek inside the piece already read costs nothing.
 *
 * All reads happen on the document thread: a display list holds the compressed bytes of its images once it is built, so the render threads
 * never touch this stream. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

#define MK_STREAM_PIECE (128u * 1024u)

typedef struct {
    void               *h;
    unsigned long long  size, off;           /* off: where the next read starts (the file offset of the end of the piece in the buffer) */
    unsigned char      *buf;
} mk_fstate;

static int fs_next(fz_context *ctx, fz_stream *stm, size_t max)
{
    mk_fstate *st = (mk_fstate *)stm->state;
    size_t got = 0;
    mk_oserr e;
    (void)max;
    if (st->off >= st->size) return EOF;
    memset(&e, 0, sizeof e);
    if (mk_os_file_read_at(st->h, st->off, st->buf, MK_STREAM_PIECE, &got, &e) != 0)
        fz_throw(ctx, FZ_ERROR_SYSTEM, "cannot read the file (%s, Windows error %u)", mk_os_err_name(e.cls), e.win);
    if (got == 0) return EOF;                                   /* the file is shorter than it was when opened */
    if (st->off + got > st->size) got = (size_t)(st->size - st->off);
    stm->rp = st->buf;
    stm->wp = st->buf + got;
    st->off += got;
    stm->pos = (int64_t)st->off;
    return *stm->rp++;
}

static void fs_seek(fz_context *ctx, fz_stream *stm, int64_t offset, int whence)
{
    mk_fstate *st = (mk_fstate *)stm->state;
    int64_t at = stm->pos - (int64_t)(stm->wp - stm->rp), target;       /* where the next byte read comes from */
    (void)ctx;
    target = whence == 0 ? offset : whence == 1 ? at + offset : (int64_t)st->size + offset;
    if (target < 0) target = 0;
    if (target > (int64_t)st->size) target = (int64_t)st->size;
    if (target >= stm->pos - (int64_t)(stm->wp - st->buf) && target <= stm->pos) {      /* inside the piece that is already read */
        stm->rp = stm->wp - (stm->pos - target);
        return;
    }
    st->off = (unsigned long long)target;
    stm->pos = target;
    stm->rp = stm->wp = st->buf;
}

static void fs_drop(fz_context *ctx, void *state)
{
    mk_fstate *st = (mk_fstate *)state;
    mk_os_file_close(st->h);
    fz_free(ctx, st->buf);
    fz_free(ctx, st);
}

fz_stream *mk_stream_from_handle(fz_context *ctx, void *handle, unsigned long long size)
{
    mk_fstate *st = NULL;
    fz_stream *stm = NULL;
    fz_try(ctx) {
        st = fz_malloc_struct(ctx, mk_fstate);
        st->h = handle;
        st->size = size;
        handle = NULL;                                          /* the state owns it from here: fs_drop closes it */
        st->buf = (unsigned char *)fz_malloc(ctx, MK_STREAM_PIECE);
        stm = fz_new_stream(ctx, st, fs_next, fs_drop);
        stm->seek = fs_seek;
        st = NULL;
    }
    fz_catch(ctx) {
        if (st) fs_drop(ctx, st);
        mk_os_file_close(handle);
        fz_rethrow(ctx);
    }
    return stm;
}

fz_stream *mk_stream_open_path(fz_context *ctx, const char *path_utf8, unsigned long long *size_out)
{
    unsigned long long size = 0;
    mk_oserr e;
    void *h;
    memset(&e, 0, sizeof e);
    h = mk_os_file_open_shared(path_utf8, &size, &e);
    if (!h) fz_throw(ctx, FZ_ERROR_SYSTEM, "cannot open the file (%s, Windows error %u)", mk_os_err_name(e.cls), e.win);
    if (size_out) *size_out = size;
    return mk_stream_from_handle(ctx, h, size);
}
