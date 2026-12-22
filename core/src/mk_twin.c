/* mk_twin.c: a second document that holds what the session holds now, for a save to take apart (1.0.1).
 *
 * A full rewrite drops the objects nobody uses and numbers the rest from 1, and MuPDF does both in the document it is given. The save used to hand it the session's own document, inside a
 * journal operation that was abandoned when the save was refused later (the file is locked, the check or the verifier says no). Abandoning brings the changed objects back; it does not
 * bring back their numbers. The session went on with a document whose undo history named other objects than the ones it held: "undo" reported success and changed nothing, and the
 * organiser, which undoes its page changes after a refused save, kept them.
 *
 * So the save works on a twin. The session's document is the file as it was loaded plus the objects changed since, and MuPDF can write the second part alone (pdf_write_snapshot, as
 * the recovery copy does, mk_recover.c); the twin is opened from the loaded bytes and that tail, put behind each other by a stream, with nothing copied. A repaired document, one with
 * bytes before its header and one whose tail does not come back as the same document are written out whole, without renumbering, and opened from that. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* ---------------------------------------------------------------- two parts read as one file */

#define TWIN_PIECE (64u * 1024u)

typedef struct {
    const unsigned char *mem;            /* the first part when it is in memory */
    fz_stream           *file;           /* else the session's own stream (a file that is read in place); borrowed: the session outlives the twin */
    unsigned long long   split, size;    /* the length of the first part, and of both */
    const unsigned char *tail;
    unsigned char       *buf;
} joined;

static int joined_next(fz_context *ctx, fz_stream *stm, size_t max)
{
    joined *j = (joined *)stm->state;
    unsigned long long at = (unsigned long long)stm->pos;
    size_t n;
    (void)max;
    if (at >= j->size) return EOF;
    if (at >= j->split) {
        stm->rp = (unsigned char *)j->tail + (at - j->split);
        n = (size_t)(j->size - at);
    } else if (j->mem) {
        stm->rp = (unsigned char *)j->mem + at;
        n = (size_t)(j->split - at);
    } else {
        n = j->split - at < TWIN_PIECE ? (size_t)(j->split - at) : TWIN_PIECE;
        fz_seek(ctx, j->file, (int64_t)at, SEEK_SET);
        n = fz_read(ctx, j->file, j->buf, n);
        if (n == 0) return EOF;
        stm->rp = j->buf;
    }
    stm->wp = stm->rp + n;
    stm->pos = (int64_t)(at + n);
    return *stm->rp++;
}

static void joined_seek(fz_context *ctx, fz_stream *stm, int64_t offset, int whence)
{
    joined *j = (joined *)stm->state;
    int64_t to = whence == SEEK_SET ? offset : whence == SEEK_CUR ? stm->pos - (int64_t)(stm->wp - stm->rp) + offset : (int64_t)j->size + offset;
    (void)ctx;
    if (to < 0) to = 0;
    if (to > (int64_t)j->size) to = (int64_t)j->size;
    stm->pos = to;
    stm->rp = stm->wp = j->buf;
}

static void joined_drop(fz_context *ctx, void *state)
{
    joined *j = (joined *)state;
    fz_free(ctx, j->buf);
    fz_free(ctx, j);
}

static fz_stream *joined_open(fz_context *ctx, mk_session *s, unsigned long long split, const unsigned char *tail, size_t ntail)
{
    joined *j = fz_malloc_struct(ctx, joined);
    fz_stream *stm = NULL;
    int given = 0;
    j->mem = s->bytes;
    j->file = s->bytes ? NULL : s->pdf->file;
    j->split = split;
    j->size = split + ntail;
    j->tail = tail;
    fz_var(given);
    fz_try(ctx) {
        j->buf = (unsigned char *)fz_malloc(ctx, TWIN_PIECE);
        given = 1;
        stm = fz_new_stream(ctx, j, joined_next, joined_drop);         /* takes j, also when it throws */
        stm->seek = joined_seek;
        stm->rp = stm->wp = j->buf;
    }
    fz_catch(ctx) { if (!given) fz_free(ctx, j); fz_rethrow(ctx); }
    return stm;
}

/* ---------------------------------------------------------------- what the session changed */

/* Writes the file as it was loaded and one more section with the changed objects to out. MuPDF then takes the document for saved (it forgets how many sections are new) and has touched
 * the trailer; both are put back: the count by hand, before the abandon that needs it, the objects by the abandon. 0 on success; -1: the write failed (the caught error is still
 * there for the caller to read); -2: the document could not be put back. */
int mk_write_changes(mk_session *s, fz_output *out)
{
    fz_context *ctx = s->ctx;
    int nis = s->pdf->num_incremental_sections, begun = 0, bad = 0, stuck = 0;
    fz_var(begun);
    fz_try(ctx) {
        pdf_begin_operation(ctx, s->pdf, "recovery.snapshot");
        begun = 1;
        pdf_write_snapshot(ctx, s->pdf, out);
        fz_close_output(ctx, out);
    }
    fz_catch(ctx) bad = 1;
    s->pdf->num_incremental_sections = nis;
    if (begun) { fz_try(ctx) pdf_abandon_operation(ctx, s->pdf); fz_catch(ctx) stuck = 1; }
    return stuck ? -2 : bad ? -1 : 0;
}

/* ---------------------------------------------------------------- the twin */

typedef struct { fz_buffer *buf; unsigned long long pos, skip; } tail_out;

static void tail_write(fz_context *ctx, void *state, const void *data, size_t n)
{
    tail_out *o = (tail_out *)state;
    const unsigned char *p = (const unsigned char *)data;
    size_t drop = 0;
    if (o->pos < o->skip) drop = o->skip - o->pos < n ? (size_t)(o->skip - o->pos) : n;
    o->pos += n;
    if (n > drop) fz_append_data(ctx, o->buf, p + drop, n - drop);
}

static int64_t tail_tell(fz_context *ctx, void *state) { (void)ctx; return (int64_t)((tail_out *)state)->pos; }

static void file_write(fz_context *ctx, void *state, const void *data, size_t n)
{
    mk_oserr e;
    if (mk_os_tmp_write((mk_os_tmp *)state, data, n, &e) != 0) fz_throw(ctx, FZ_ERROR_SYSTEM, "writing a temporary copy failed (%s)", mk_os_err_name(e.cls));
}

/* Opens the twin on stm (dropped here) and looks whether it is the session's document: the same number of pages, and no repair that the session did not need. */
static void twin_load(fz_context *ctx, mk_session *s, mk_twin *t, fz_stream *stm, int may_repair)
{
    fz_try(ctx) {
        t->doc = fz_open_document_with_stream(ctx, "application/pdf", stm);
        t->pdf = pdf_specifics(ctx, t->doc);
        if (!t->pdf) fz_throw(ctx, FZ_ERROR_FORMAT, "not a PDF");
        if (pdf_needs_password(ctx, t->pdf) && !pdf_authenticate_password(ctx, t->pdf, s->password)) fz_throw(ctx, FZ_ERROR_FORMAT, "the password does not open the copy");
        if (fz_count_pages(ctx, t->doc) != mk_page_count(s)) fz_throw(ctx, FZ_ERROR_FORMAT, "the copy has another number of pages");
        if (!may_repair && pdf_was_repaired(ctx, t->pdf)) fz_throw(ctx, FZ_ERROR_FORMAT, "the copy needed repair");
    }
    fz_always(ctx) fz_drop_stream(ctx, stm);
    fz_catch(ctx) { fz_drop_document(ctx, t->doc); t->doc = NULL; t->pdf = NULL; fz_rethrow(ctx); }
}

void mk_twin_drop(mk_session *s, mk_twin *t)
{
    fz_drop_document(s->ctx, t->doc);                              /* first: its stream reads the parts below */
    fz_drop_buffer(s->ctx, t->part);
    if (t->tmp) mk_os_tmp_discard(t->tmp, 1);
    memset(t, 0, sizeof *t);
}

/* The loaded file and the tail. Throws. */
static void twin_from_tail(fz_context *ctx, mk_session *s, mk_twin *t, int changed)
{
    unsigned long long split = (unsigned long long)s->pdf->file_size;
    unsigned char *data = NULL;
    size_t n = 0;
    if (changed) {
        fz_output *out = NULL;
        tail_out o;
        int r = -1;
        fz_buffer *buf = fz_new_buffer(ctx, 1 << 16);
        t->part = buf;
        memset(&o, 0, sizeof o);
        o.buf = buf;
        o.skip = split;
        fz_var(out);
        fz_var(r);
        fz_try(ctx) {
            out = fz_new_output(ctx, 1 << 16, &o, tail_write, NULL, NULL);
            out->tell = tail_tell;
            r = mk_write_changes(s, out);
        }
        fz_always(ctx) fz_drop_output(ctx, out);
        fz_catch(ctx) fz_rethrow(ctx);
        if (r != 0) fz_throw(ctx, FZ_ERROR_GENERIC, "the changes could not be written");
        n = fz_buffer_storage(ctx, buf, &data);
    }
    twin_load(ctx, s, t, joined_open(ctx, s, split, data, n), s->repaired);
}

/* The whole document written out as it is, without garbage collection (nothing is renumbered), and opened again: in memory, or as a file next to near_utf8 for a document that is not
 * held in memory itself. Throws. */
static void twin_from_image(fz_context *ctx, mk_session *s, mk_twin *t, const char *near_utf8)
{
    pdf_write_options wo = pdf_default_write_options;
    fz_output *out = NULL;
    fz_stream *stm = NULL;
    int begun = 0, stuck = 0;
    mk_oserr e;
    memset(&e, 0, sizeof e);
    wo.do_incremental = wo.do_garbage = wo.do_compress = wo.do_use_objstms = wo.do_clean = wo.do_sanitize = wo.do_appearance = 0;
    fz_var(out);
    fz_var(begun);
    fz_try(ctx) {
        if (s->streamed) {
            t->tmp = mk_os_tmp_create(near_utf8, &e);
            if (!t->tmp) fz_throw(ctx, FZ_ERROR_SYSTEM, "a temporary copy could not be created (%s)", mk_os_err_name(e.cls));
            out = fz_new_output(ctx, 1 << 16, t->tmp, file_write, NULL, NULL);
        } else {
            t->part = fz_new_buffer(ctx, s->nbytes + 4096);
            out = fz_new_output_with_buffer(ctx, t->part);
        }
        pdf_begin_operation(ctx, s->pdf, "save");
        begun = 1;
        pdf_write_document(ctx, s->pdf, out, &wo);
        fz_close_output(ctx, out);
    }
    fz_always(ctx) {
        fz_drop_output(ctx, out);
        if (begun) { fz_try(ctx) pdf_abandon_operation(ctx, s->pdf); fz_catch(ctx) stuck = 1; }
    }
    fz_catch(ctx) fz_rethrow(ctx);
    if (stuck) fz_throw(ctx, FZ_ERROR_GENERIC, "the operation could not be closed");
    if (s->streamed) {
        if (mk_os_tmp_commit(t->tmp, &e) != 0) fz_throw(ctx, FZ_ERROR_SYSTEM, "a temporary copy could not be written (%s)", mk_os_err_name(e.cls));
        stm = mk_stream_open_path(ctx, mk_os_tmp_path(t->tmp), NULL);
    } else stm = fz_open_buffer(ctx, t->part);
    twin_load(ctx, s, t, stm, 1);
}

/* MK_OK and an open twin (mk_twin_drop when done), or the reason in s->err. near_utf8: the file that is going to be written; a temporary copy, if one is needed, goes next to it. */
mk_status mk_twin_open(mk_session *s, const char *near_utf8, mk_twin *t)
{
    fz_context *ctx = s->ctx;
    int changed = 1, steps = 0, ok = 0;
    memset(t, 0, sizeof *t);
    fz_var(changed);
    fz_try(ctx) changed = pdf_undoredo_state(ctx, s->pdf, &steps) > 0 || pdf_has_unsaved_changes(ctx, s->pdf);
    fz_catch(ctx) fz_ignore_error(ctx);
    if (s->pdf->bias == 0 && s->pdf->file_size > 0 && (s->streamed || (size_t)s->pdf->file_size <= s->nbytes) && !(changed && s->repaired)) {
        fz_try(ctx) { twin_from_tail(ctx, s, t, changed); ok = 1; }
        fz_catch(ctx) { fz_ignore_error(ctx); mk_twin_drop(s, t); }
        if (ok) return MK_OK;
    }
    fz_try(ctx) { twin_from_image(ctx, s, t, near_utf8); ok = 1; }
    fz_catch(ctx) { mk_status st = mk_fail_fz(s, ctx, MK_E_INTERNAL, "WRITE_FAILED", "The document could not be written"); mk_twin_drop(s, t); return st; }
    return MK_OK;
}
