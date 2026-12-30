/* mk_faults.c: content errors that a page already had (1.0.1).
 *
 * Step 4 of a save runs the changed pages of the finished copy and counts what MuPDF could not show. A count above zero says that something is wrong with the page, not who did it: a
 * page whose picture was missing when the file came from the scanner has the same error after every edit, and a check that refuses any error refuses to save that document for ever (one
 * such page stopped a reorder of all the others). What matters is an error that is new. So the page is looked up where it came from, in the file as this session opened it or in the
 * attached file it was taken from, and it may have as many errors as it had there.
 *
 * All of it happens after the copy was found to have errors: a document without any costs nothing. */
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* The content errors of one page: the errors MuPDF counted while it ran the page (annotations and form fields included), or MK_PAGE_UNREADABLE when the page does not run at all.
 * A shortage of memory is thrown: it says nothing about the page. */
int mk_page_errors(fz_context *ctx, fz_document *doc, int page)
{
    fz_page *pg = NULL;
    fz_device *dev = NULL;
    fz_cookie cookie;
    int unreadable = 0;
    memset(&cookie, 0, sizeof cookie);
    fz_var(pg);
    fz_var(dev);
    fz_try(ctx) {
        fz_rect box;
        pg = fz_load_page(ctx, doc, page);
        box = fz_bound_page(ctx, pg);
        dev = fz_new_bbox_device(ctx, &box);
        fz_run_page(ctx, pg, dev, fz_identity, &cookie);
        fz_close_device(ctx, dev);
    }
    fz_always(ctx) { fz_drop_device(ctx, dev); fz_drop_page(ctx, pg); }
    fz_catch(ctx) {
        if (fz_caught(ctx) == FZ_ERROR_SYSTEM) fz_rethrow(ctx);
        fz_ignore_error(ctx);
        unreadable = 1;
    }
    return unreadable ? MK_PAGE_UNREADABLE : cookie.errors;
}

/* ---------------------------------------------------------------- where a page came from */

/* Where the last note about each page stands, by object number (1.1: every copied page searched the notes for its original). */
int *mk_origin_index(fz_context *ctx, const mk_session *s, int len)
{
    int *latest = (int *)fz_calloc(ctx, (size_t)len + 1, sizeof(int)), i;
    for (i = 0; i < s->norigins; i++) if (s->origins[i].num < len) latest[s->origins[i].num] = i + 1;
    return latest;
}

/* A page this session made (a copy of its own page, a page of an attached file, a blank one). src 0: page_or_num is the object number the copied page has in the file as it was opened;
 * src > 0: the 0-based page of the attached file; src < 0: a page with no origin. Object numbers are used again after an undo: the last entry for a number is the one that counts. */
void mk_origin_note(fz_context *ctx, mk_session *s, pdf_obj *page, int src, int page_or_num, const int *latest, int len)
{
    int num = pdf_to_num(ctx, page);
    if (num <= 0) return;
    if (s->norigins == s->origins_cap) {
        int cap = s->origins_cap ? 2 * s->origins_cap : 64;
        s->origins = (mk_origin *)fz_realloc_array(ctx, s->origins, (size_t)cap, mk_origin);
        s->origins_cap = cap;
    }
    if (src == 0 && page_or_num < len && latest[page_or_num]) {      /* a copy of a copy: the page the first one was made from */
        const mk_origin *o = &s->origins[latest[page_or_num] - 1];
        src = o->src;
        page_or_num = o->page;
    }
    s->origins[s->norigins].num = num;
    s->origins[s->norigins].src = src;
    s->origins[s->norigins].page = page_or_num;
    s->norigins++;
}

/* detached: the attached files are gone (their pages have no origin any more); else everything goes, with the document it belongs to. */
void mk_origin_clear(mk_session *s, int detached)
{
    int i;
    if (detached) { for (i = 0; i < s->norigins; i++) if (s->origins[i].src > 0) s->origins[i].src = -1; return; }
    if (s->ctx) fz_free(s->ctx, s->origins);
    s->origins = NULL;
    s->norigins = s->origins_cap = 0;
}

/* ---------------------------------------------------------------- the file as it was opened */

typedef struct {
    fz_context   *ctx;                   /* its own: nothing of the session can hide or add an error */
    fz_document  *doc;
    fz_stream    *stm;
    int          *num, n;                /* the object number of every page */
    int           tried;
} opened_file;

static void opened_drop(opened_file *b)
{
    if (!b->ctx) return;
    free(b->num);
    fz_drop_document(b->ctx, b->doc);
    fz_drop_stream(b->ctx, b->stm);
    fz_drop_context(b->ctx);
    memset(b, 0, sizeof *b);
}

static void opened_load(opened_file *b, mk_session *s)
{
    fz_context *ctx;
    b->tried = 1;
    ctx = b->ctx = mk_new_context(0, NULL);
    if (!ctx) return;
    fz_try(ctx) {
        pdf_document *pdf;
        int i;
        b->stm = s->bytes ? fz_open_memory(ctx, s->bytes, s->nbytes) : mk_stream_open_path(ctx, s->path, NULL);
        b->doc = fz_open_document_with_stream(ctx, "application/pdf", b->stm);
        pdf = pdf_specifics(ctx, b->doc);
        if (!pdf || (pdf_needs_password(ctx, pdf) && !pdf_authenticate_password(ctx, pdf, s->password))) fz_throw(ctx, FZ_ERROR_FORMAT, "the opened file cannot be read again");
        b->n = fz_count_pages(ctx, b->doc);
        b->num = (int *)calloc((size_t)b->n + 1, sizeof(int));
        if (!b->num) fz_throw(ctx, FZ_ERROR_SYSTEM, "out of memory");
        for (i = 0; i < b->n; i++) b->num[i] = pdf_to_num(ctx, pdf_lookup_page_obj(ctx, pdf, i));
    }
    fz_catch(ctx) { fz_ignore_error(ctx); b->n = 0; }              /* no page is known: no error is excused */
}

/* The errors page `page` of the session's document had where it came from; 0 when it came from nowhere. */
static int errors_before(mk_session *s, opened_file *b, int page)
{
    fz_context *ctx = s->ctx;
    int num = pdf_to_num(ctx, pdf_lookup_page_obj(ctx, s->pdf, page)), src = 0, from = num, i, e = 0;
    for (i = s->norigins - 1; i >= 0; i--) if (s->origins[i].num == num) { src = s->origins[i].src; from = s->origins[i].page; break; }
    if (src < 0) return 0;
    if (src > 0) {
        fz_document *doc = mk_pages_source_doc(s, src);
        return doc ? mk_page_errors(ctx, doc, from) : 0;
    }
    if (!b->tried) opened_load(b, s);
    for (i = 0; i < b->n && b->num[i] != from; i++) { }
    if (i == b->n) return 0;
    fz_try(b->ctx) e = mk_page_errors(b->ctx, b->doc, i);
    fz_catch(b->ctx) { fz_ignore_error(b->ctx); e = 0; }
    return e;
}

/* f: the pages of the finished copy that have errors. MK_OK when each of them had at least as many where it came from. */
mk_status mk_faults_check(mk_session *s, const mk_page_fault *f, int n)
{
    opened_file b;
    int i, bad = -1, failed = 0;
    memset(&b, 0, sizeof b);
    fz_try(s->ctx) {
        for (i = 0; i < n && bad < 0; i++) if (f[i].errors > errors_before(s, &b, f[i].page)) bad = i;
    }
    fz_catch(s->ctx) { fz_ignore_error(s->ctx); failed = 1; }
    opened_drop(&b);
    if (failed) return mk_fail(s, MK_E_INTERNAL, "INTERNAL", "The saved copy could not be compared with the opened file. Nothing was saved; the original is unchanged.");
    if (bad < 0) return MK_OK;
    if (f[bad].errors >= MK_PAGE_UNREADABLE)
        return mk_fail(s, MK_E_VERIFY_FAILED, "VALIDATION_FAILED", "The saved copy failed its check (page %d cannot be read). Nothing was saved; the original is unchanged.", f[bad].page + 1);
    return mk_fail(s, MK_E_VERIFY_FAILED, "VALIDATION_FAILED", "The saved copy failed its check (page %d has %d content errors). Nothing was saved; the original is unchanged.",
                   f[bad].page + 1, f[bad].errors);
}
