/* annot_ui.c: annotation tools (design 5.8, 6.2, 6.5; WP-1.18). Highlight, underline and strike-out from the text selection, the note, text
 * box, rectangle and picture-stamp tools, selecting, deleting and editing an annotation, undo and redo, save, export.
 *
 * Threads (design 4.2). Nothing here calls a document function on the UI thread. An edit is an AJob handed to dt_job; job_run runs on the
 * doc thread, calls the core (mk_annot_*, mk_undo, mk_save), lists the annotations again (the one page that changed; all of them after a
 * save) and posts ONE AResult to the panel window. After an open, an undo and a change by a dialog the other pages follow in slices, each
 * an AResult of its own (1.1, list_slice). annot_on_result (UI thread) takes the new list, the dirty and undo state, marks the
 * pages as edited (the canvas keeps the old picture until the new one arrives), and says what happened in the status bar. The doc thread
 * runs jobs in order and before any render, so a picture requested after an edit shows it.
 *
 * Text is typed into a native EDIT control placed over the annotation (so the Korean IME works as it does everywhere): Ctrl+Enter or a click
 * elsewhere commits, Esc cancels, Enter is a new line (design 8.6 item 5). The canvas has no input context; the editor keeps its own. */
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "annot_ui.h"
#include "history.h"
#include "dialogs.h"
#include "textedit_ui.h"
#include "recovery.h"
#include "red_ui.h"

#include <commctrl.h>
#include <commdlg.h>
#include <imm.h>

enum { AJ_LIST = 1, AJ_MARKUP, AJ_NOTE, AJ_BOX, AJ_RECT, AJ_IMAGE, AJ_SET, AJ_DELETE, AJ_UNDO, AJ_REDO, AJ_SAVE, AJ_EXPORT, AJ_SYNC, AJ_SCAN };       /* AJ_SCAN (1.1): no job: some pages of the list (list_slice) */

typedef struct {
    unsigned doc;
    int      op, page, id, kind, nq, fmt, overwrite, backup, has_rgb;      /* page: 0-based */
    int      view;                        /* 1.1: the page on the screen when the job was sent (0-based): its comments are read at once, those of the others in slices */
    int      redacted;                    /* 1.1, a save: what the window believed when it chose the name: is a redaction waiting in the document? */
    mk_quad *q;
    mk_rect  r;
    float    x, y, size, rgb[3];
    char    *text, *path, font[96], author[128];
} AJob;

typedef struct {
    unsigned doc;
    int      op, ok;
    char     code[40], msg[300];
    int      first, last;                 /* the pages whose picture changed (0-based); -1, -1 = all; first > last = none */
    int      list_page, list_last;        /* -2 no list, else `items` are the items of these pages (0-based) */
    int      more;                        /* AJ_SCAN: pages are left */
    int      n;
    AItem   *items;
    int      known;                       /* 1.0.3: the job had a session: the next four and the list say what is in the document */
    int      dirty, can_undo, can_redo, expect;
    int      redacted;                    /* 1.1: a redaction is in the document and not in a file yet */
    int      before, state, contents;     /* 1.1: mk_change_count before the job and after it, mk_content_count after it */
    char     undo_title[48], done_title[48];
    int      sel_page, sel_id, sel_kind;  /* an annotation just made: select it (page 1-based) */
    char     path[1040];
    double   ms, list_ms;                 /* doc-thread time of the whole job, and of the listing in it */
} AResult;

static struct {
    HWND     frame;
    AItem   *it;
    int      n, tool, sel_page, sel_id, dirty, can_undo, can_redo, busy, changing, saving, dpi, forced;
    char     undo_title[48];
    int      drag, drag_page, dn_moved, dn_markup, nclick;
    float    d0x, d0y, d1x, d1y;
    POINT    dn, pclick;
    double   tclick;
    char     image_path[1040], test_image[1040], test_export[1040];
    int      errors, discard_asked, export_ok;
    char     last_error[320], export_path[1040];
    int      lm_page, lm_kind, lm_n;
    double   job_ms[16], list_ms_open;
    int      scanning, scan_open;         /* 1.1: slices of the list are still to come; they are those of the open (list_ms_open adds them up) */
    int      njob;
    mk_quad  lm_q[64];
} ua;
/* C105 (WP-3.2): zero-initialised, so the state is in .bss and not 'in the file'; its non-zero start values are set by annot_ui_init_state(), the first thing mk_app_main_utf8 does. */
void annot_ui_init_state(void) { ua.dn_markup = -1; }

static struct {
    HWND     h;
    int      mode, page, item_page, item_id, serial, composing, end_later;     /* end_later (1.1): the text goes in when the save that is under way has finished */
    float    x0, y0, x1, y1, size_pt, font_sc;
    HFONT    font;
    RECT     placed;
    double   last_end;
    wchar_t *orig;
} ed;

#define S(x) MulDiv((x), frame_dpi(), 96)

/* ------------------------------------------------------------------ small helpers */

static char *dupz(const char *s) { size_t n = s ? strlen(s) : 0; char *p = (char *)malloc(n + 1); if (p) { if (n) memcpy(p, s, n); p[n] = 0; } return p; }

static void notice(int str, const wchar_t *arg)
{
    wchar_t m[600];
    _snwprintf(m, 600, ui_w(str), arg ? arg : L"");
    frame_notice(m);
}

static int setting_colour(const char *key, const char *def, float rgb[3])
{
    char v[32];
    unsigned c;
    if (!settings_get(key, v, sizeof v) || strlen(v) != 7 || v[0] != '#') snprintf(v, sizeof v, "%s", def);
    if (sscanf(v + 1, "%x", &c) != 1) return 0;
    rgb[0] = (float)((c >> 16) & 255) / 255.0f; rgb[1] = (float)((c >> 8) & 255) / 255.0f; rgb[2] = (float)(c & 255) / 255.0f;
    return 1;
}

const wchar_t *annot_type_label(int kind) { return ui_w(US_AT_OTHER + (kind >= 0 && kind <= AK_REDACT ? kind : 0)); }

static int kind_of(const char *type)
{
    static const struct { const char *n; int k; } t[] = {{"Highlight", AK_HIGHLIGHT}, {"Underline", AK_UNDERLINE}, {"StrikeOut", AK_STRIKE}, {"Text", AK_NOTE},
                                                         {"FreeText", AK_TEXTBOX}, {"Square", AK_RECT}, {"Stamp", AK_STAMP}, {"Redact", AK_REDACT}};
    int i;
    for (i = 0; i < (int)(sizeof t / sizeof t[0]); i++) if (!strcmp(type, t[i].n)) return t[i].k;
    return AK_OTHER;
}

static const char *kind_name(int tool)
{
    return tool == TL_NOTE ? "note" : tool == TL_BOX ? "textbox" : tool == TL_RECT ? "rect" : tool == TL_IMAGE ? "image" : "none";
}

/* ------------------------------------------------------------------ the list of annotations (built on the doc thread, owned by the UI thread) */

static void item_free(AItem *a) { free(a->author); free(a->date); free(a->contents); free(a->text); free(a->line); free(a->q); }
static void items_free(AItem *it, int n) { int i; for (i = 0; i < n; i++) item_free(&it[i]); free(it); }

static const char *js(const mk_jv *o, const char *k) { const mk_jv *v = mk_jv_get(o, k); const char *s = v ? mk_jv_str(v) : NULL; return s ? s : ""; }
static double jn(const mk_jv *o, const char *k) { const mk_jv *v = mk_jv_get(o, k); return v ? mk_jv_num(v) : 0; }

/* The core's JSON (design 4.5, mk_annot_list) of one page, added to an array of AItem; 0 when the core could not list. */
static int list_page_items(mk_session *s, int page0, AItem **list, int *n)
{
    mk_json_out j;
    mk_jv *root;
    AItem *it, *more;
    size_t i, cnt;
    char err[80];
    mk_json_init(&j);
    if (mk_annot_list(s, page0, &j) != MK_OK || !(root = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), err, sizeof err))) { mk_json_free(&j); return 0; }
    cnt = mk_jv_size(root);
    if (!cnt) { mk_jv_free(root); mk_json_free(&j); return 1; }
    more = (AItem *)realloc(*list, ((size_t)*n + cnt) * sizeof *more);
    if (!more) { mk_jv_free(root); mk_json_free(&j); return 0; }
    *list = more;
    it = more + *n;
    memset(it, 0, cnt * sizeof *it);
    for (i = 0; i < cnt; i++) {
        const mk_jv *o = mk_jv_at(root, i), *rc = mk_jv_get(o, "rect"), *qs = mk_jv_get(o, "quads");
        AItem *a = &it[i];
        int k;
        a->id = (int)jn(o, "id"); a->page = (int)jn(o, "page");
        snprintf(a->type, sizeof a->type, "%s", js(o, "type"));
        snprintf(a->name, sizeof a->name, "%s", js(o, "name"));
        a->kind = kind_of(a->type);
        a->author = dupz(js(o, "author")); a->date = dupz(js(o, "date")); a->contents = dupz(js(o, "contents")); a->text = dupz(js(o, "text"));
        if (rc && mk_jv_size(rc) == 4) for (k = 0; k < 4; k++) a->rect[k] = (float)mk_jv_num(mk_jv_at(rc, (size_t)k));
        if (qs && mk_jv_size(qs) > 0) {
            a->nq = (int)mk_jv_size(qs);
            a->q = (mk_quad *)calloc((size_t)a->nq, sizeof(mk_quad));
            if (a->q) for (k = 0; k < a->nq; k++) { int m; float *f = (float *)&a->q[k]; for (m = 0; m < 8; m++) f[m] = (float)mk_jv_num(mk_jv_at(mk_jv_at(qs, (size_t)k), (size_t)m)); }
            else a->nq = 0;
        }
        {   /* the second row of the panel: the text under a markup, else the comment */
            char buf[400];
            const char *c = a->text && a->text[0] ? a->text : a->contents;
            snprintf(buf, sizeof buf, "%s", c ? c : "");
            for (k = 0; buf[k]; k++) if (buf[k] == '\n' || buf[k] == '\r' || buf[k] == '\t') buf[k] = ' ';
            if (!buf[0] && mk_jv_get(o, "text_unread")) a->line = _wcsdup(ui_w(US_AN_TEXT_UNREAD)); else a->line = app_utf8_to_w(buf);
        }
    }
    *n += (int)cnt;
    mk_jv_free(root);
    mk_json_free(&j);
    return 1;
}

/* The annotations of one page or (page0 = -1) of all; *n = -1 when they could not be listed or nobody wants the list any more. The text under a highlight means reading the page: a page that
 * takes too long is given up (dt_job_reads) and its rows say so, and after the third such page no more text is read. */
static AItem *list_items(mk_session *s, int page0, int *n)
{
    AItem *it = NULL;
    int p = page0 < 0 ? 0 : page0, last = page0 < 0 ? mk_page_count(s) - 1 : page0, gave_up = 0, ok = 1;
    *n = 0;
    for (; ok && p <= last; p++) {
        ok = (gave_up >= 3 || dt_job_reads()) && list_page_items(s, p, &it, n);
        if (gave_up < 3 && mk_stopped()) gave_up++;
    }
    if (!ok) { items_free(it, *n); it = NULL; *n = -1; }
    return it;
}

/* 1.1: a slice of the list (dt_scan). A page that takes too long is given up and its rows say so; after the third one no more text is read, as in list_items. */
static int list_slice(mk_session *s, void *none)
{
    static AResult *r;                                              /* doc thread only: it outlives an engine error that cuts the slice off, and is then posted with what was read before */
    static int gave_up;
    int p;
    (void)none;
    if (s) {
        double t0 = app_ms();
        r = (AResult *)calloc(1, sizeof *r);
        if (!r) { dt_scan_drop(); return 0; }
        r->doc = dt_job_doc(); r->op = AJ_SCAN; r->ok = 1; r->list_page = -2;
        while ((p = dt_scan_page(&gave_up)) >= 0) {
            if (r->list_page < 0) r->list_page = p;
            r->list_last = p;
            list_page_items(s, p, &r->items, &r->n);                /* a page that cannot be listed has no rows */
            if (gave_up < 3 && mk_stopped()) gave_up++;
            r->list_ms = app_ms() - t0;
        }
    }
    if (r) { r->more = dt_scan_left(); if (!dt_post_to(annot_panel_hwnd(), WM_MK_ANNOT, r)) { items_free(r->items, r->n); free(r); } }
    r = NULL;
    return 0;
}

/* ------------------------------------------------------------------ doc-thread jobs */

static void job_free(AJob *j) { if (!j) return; free(j->q); free(j->text); free(j->path); free(j); }


static int job_run(mk_session *s, void *arg)
{
    AJob *j = (AJob *)arg;
    AResult *r = (AResult *)calloc(1, sizeof *r);
    mk_status st = MK_OK;
    int id = 0, changed = 0, whole = 0, scan = 0, view = -1;        /* whole: the list of all pages, in this job; scan: in slices after it (1.1) */
    const char *title;
    double t0 = app_ms();
    if (!r) { job_free(j); return 0; }
    r->doc = j->doc; r->op = j->op; r->list_page = -2; r->first = 0; r->last = -1; r->expect = j->nq;
    if (!s || j->doc != dt_job_doc()) {
        snprintf(r->code, sizeof r->code, "NO_DOCUMENT");
        snprintf(r->msg, sizeof r->msg, "the document is not open");
        if (dt_was_cut()) dt_no_doc(r->code, sizeof r->code, r->msg, sizeof r->msg);
        goto post;
    }
    mk_annot_set_default_author(j->author);
    r->before = mk_change_count(s);
    title = mk_undo_title(s);
    snprintf(r->done_title, sizeof r->done_title, "%s", title ? title : "");
    switch (j->op) {
    case AJ_LIST: scan = 1; break;
    case AJ_MARKUP: st = mk_annot_add_markup(s, j->page, j->kind, j->q, j->nq, j->has_rgb ? j->rgb : NULL, 0, NULL, &id); break;
    case AJ_NOTE: st = mk_annot_add_note(s, j->page, j->x, j->y, j->text, &id); break;
    case AJ_BOX: st = mk_annot_add_freetext(s, j->page, j->r, j->text, j->font, j->size, NULL, &id); break;
    case AJ_RECT: st = mk_annot_add_rect(s, j->page, j->r, j->has_rgb ? j->rgb : NULL, 0, &id); break;
    case AJ_IMAGE: st = mk_annot_add_image(s, j->page, j->r, j->path, &id); break;
    case AJ_SET: st = mk_annot_set(s, j->page, j->id, "contents", j->text); break;
    case AJ_DELETE: st = mk_annot_delete(s, j->page, j->id); break;
    case AJ_UNDO: st = mk_undo(s); scan = 1; if (st == MK_OK) red_plan_moved(r->done_title, 0); break;
    case AJ_REDO: st = mk_redo(s); scan = 1; if (st == MK_OK && (title = mk_undo_title(s))) red_plan_moved(title, 1); break;
    case AJ_SAVE: {
        mk_save_opts o;
        mk_json_out vrep;
        int wipe;
        if (j->redacted != red_plan_pending()) {                    /* 1.1: an undo or a redo was still on its way when the person pressed the key: the name, the copy in the backup folder and the check were chosen for the other state */
            snprintf(r->code, sizeof r->code, "STALE");
            snprintf(r->msg, sizeof r->msg, "the document changed while the save was asked for");
            whole = 1;
            break;
        }
        mk_save_opts_init(&o);
        o.keep_locked_copy = 0;                                  /* WP-2.4 (C27): a refused save leaves no .~mk<pid>.tmp behind */
        o.allow_overwrite = j->overwrite;
        if (red_plan_now(s, NULL, 0, &o.verify) != MK_OK) { snprintf(r->code, sizeof r->code, "INTERNAL"); whole = 1; break; }      /* 1.1: without it the file would be saved unchecked */
                                                                    /* WP-1.16: the verifier's plan of the redaction that is waiting to be saved, else NULL */
        o.keep_backup = j->backup && !o.verify;                     /* WP-4.8 (C152 / R16): never write an unredacted backup during a redaction save */
        mk_json_init(&vrep);
        dt_release_for_save(s);                                     /* WP-3.5 (C46): the display lists and MuPDF's store go before the save; the window keeps the bitmaps it shows */
        dt_job_writes(2);
        wipe = rec_dt_before_save(s, j->path);
        st = mk_save(s, j->path, &o, &vrep, NULL);                  /* the session reloads from the saved bytes: ids are new */
        rec_dt_after_save(wipe, st == MK_OK, j->path);
        red_save_done(j->doc, (int)st, mk_json_complete(&vrep) ? mk_json_cstr(&vrep) : "", j->path, st != MK_OK ? mk_last_error(s) : "", NULL, 0);
        mk_verify_plan_free((struct mk_verify_plan *)o.verify);
        mk_json_free(&vrep);
        rec_dt_after_job(s);                                        /* 1.0.3: before the list is read, which may take long */
        dt_job_writes(0);
        whole = 1;
        break;
    }
    case AJ_EXPORT: dt_job_writes(1); st = mk_annot_export(s, j->path, j->fmt); break;
    case AJ_SYNC: scan = 1; break;                                 /* WP-1.20: a job of dialogs.c changed the document: read the state and the list again */
    default: break;
    }
    if (r->code[0]) { }                                              /* said above: nothing was done */
    else if (st != MK_OK) {
        const char *e = mk_last_error(s), *colon = e ? strchr(e, ':') : NULL;
        snprintf(r->code, sizeof r->code, "%.*s", colon ? (int)(colon - e) : 0, e ? e : "");
        snprintf(r->msg, sizeof r->msg, "%s", colon ? colon + 2 : (e ? e : ""));
        whole = j->op == AJ_SAVE; scan = j->op == AJ_UNDO || j->op == AJ_REDO;       /* the state may have moved: read it again */
    } else {
        r->ok = 1;
        changed = j->op != AJ_LIST && j->op != AJ_EXPORT;
        if (j->op == AJ_UNDO || j->op == AJ_REDO) { r->first = r->last = -1; if (j->op == AJ_REDO) { title = mk_undo_title(s); snprintf(r->done_title, sizeof r->done_title, "%s", title ? title : ""); } }
        else if (j->op == AJ_SYNC) { r->first = j->page; r->last = j->id; }
        else if (j->op != AJ_LIST && j->op != AJ_SAVE && j->op != AJ_EXPORT) { r->first = r->last = j->page; }
        if (id && j->op != AJ_MARKUP) { r->sel_page = j->page + 1; r->sel_id = id; r->sel_kind = j->op == AJ_NOTE ? AK_NOTE : j->op == AJ_BOX ? AK_TEXTBOX : j->op == AJ_RECT ? AK_RECT : AK_STAMP; }
    }
    if (j->op == AJ_EXPORT || j->op == AJ_SAVE) snprintf(r->path, sizeof r->path, "%s", j->path ? j->path : "");
    if (j->op != AJ_EXPORT) {
        r->known = 1;
        r->redacted = red_plan_pending();
        r->state = mk_change_count(s); r->contents = mk_content_count(s);
        r->dirty = mk_is_dirty(s); r->can_undo = mk_can_undo(s); r->can_redo = mk_can_redo(s);
        title = mk_undo_title(s);
        snprintf(r->undo_title, sizeof r->undo_title, "%s", title && r->can_undo ? title : "");
        view = j->view < mk_page_count(s) ? j->view : -1;
        if (whole || (scan && j->op != AJ_LIST && view >= 0) || (!scan && st == MK_OK && j->op != AJ_SAVE)) {
            int n = 0, page = whole ? -1 : scan ? view : j->page;   /* a save numbers every object anew: until the list has been read again, all of it is wrong, so it is read here */
            double tl = app_ms();
            r->items = list_items(s, page, &n);
            r->list_ms = app_ms() - tl;
            if (n >= 0) { r->n = n; r->list_page = whole ? 0 : page; r->list_last = whole ? INT_MAX - 1 : page; if (whole) dt_scan_drop(); }
        }
    }
post:
    r->ms = app_ms() - t0;
    r->more = scan;
    job_free(j);
    if (!dt_post_to(annot_panel_hwnd(), WM_MK_ANNOT, r)) { items_free(r->items, r->n); free(r); }
    if (scan) dt_scan(list_slice, view);
    return changed;
}

/* ------------------------------------------------------------------ the UI thread's side: sending jobs */

static AJob *new_job(int op) { AJob *j = (AJob *)calloc(1, sizeof *j); if (j) j->op = op; return j; }

/* WP-2.9 (C86): every edit of an annotation, whichever button or key made it, passes here. A file that forbids annotating asks for the owner password first (the job waits). */
static void submit(AJob *j);
static void resume_job(void *p) { submit((AJob *)p); }
static void drop_job(void *p) { job_free((AJob *)p); }

static int changes(int op, int expect) { return (op >= AJ_MARKUP && op <= AJ_SAVE) || ((op == AJ_SYNC || op == AJ_LIST) && expect); }      /* 1.1: until its answer, annot_dirty may not know of a change */

static void submit(AJob *j)
{
    if (!j) return;
    if ((j->op == AJ_MARKUP || j->op == AJ_NOTE || j->op == AJ_BOX || j->op == AJ_RECT || j->op == AJ_IMAGE || j->op == AJ_SET || j->op == AJ_DELETE) &&
        dlg_perm_hold(MK_PERM_ANNOTATE, resume_job, drop_job, j)) return;
    if (j->op != AJ_LIST && j->op != AJ_SYNC && j->op != AJ_EXPORT && frame_doc_busy()) { job_free(j); return; }     /* 1.0.1: it would run between a redaction and its save */
    j->doc = frame_doc();
    j->view = canvas_page() - 1;
    if (j->op == AJ_SAVE) { ua.saving++; j->redacted = red_redacted_unsaved(); }
    if (changes(j->op, j->nq)) ua.changing++;
    if (!settings_get("AnnotAuthor", j->author, sizeof j->author)) j->author[0] = 0;
    ua.busy++;
    dt_job(job_run, j);
}

static void send_simple(int op, int page0, int id)
{
    AJob *j = new_job(op);
    if (!j) return;
    j->page = page0; j->id = id;
    submit(j);
}

void annot_delete_selected(void)
{
    if (ua.sel_id) send_simple(AJ_DELETE, ua.sel_page - 1, ua.sel_id);
}

/* ------------------------------------------------------------------ state: items, selection */

static int find_item(int page1, int id) { int i; for (i = 0; i < ua.n; i++) if (ua.it[i].page == page1 && ua.it[i].id == id) return i; return -1; }

const AItem *annot_items(int *n) { *n = ua.n; return ua.it; }
int annot_scanning(void) { return ua.scanning; }
int annot_selected(void) { return ua.sel_id ? find_item(ua.sel_page, ua.sel_id) : -1; }
int annot_dirty(void) { return ua.dirty || ua.forced; }
int annot_saving(void) { return ua.saving > 0; }
int annot_pending(void) { return ua.busy > 0; }
int annot_tool_busy(void) { return ua.tool != TL_NONE || ed.h != NULL; }
int annot_en_doc(void) { return canvas_state() == 2; }
int annot_typing(void) { return ed.h || te_box_open(); }
int annot_unfinished(void) { return annot_typing() || ua.changing > 0 || te_pending() || dlg_pending(); }
int annot_refused(void) { return ua.errors + te_refused(); }
int annot_en_save(void) { return canvas_state() == 2 && (annot_dirty() || annot_unfinished()); }
int annot_en_undo(void) { return canvas_state() == 2 && ua.can_undo && !ed.h && !te_box_open(); }
int annot_en_redo(void) { return canvas_state() == 2 && ua.can_redo && !ed.h && !te_box_open(); }
int annot_en_delete(void) { return canvas_state() == 2 && ua.sel_id != 0; }

static void merge_items(AResult *r)
{
    AItem *nw;
    int i, i0 = 0, i1;
    if (r->list_page < 0) return;
    if (!ua.n || ua.it[ua.n - 1].page <= r->list_page) i0 = ua.n;             /* the list is sorted by page: the items of these pages are replaced in place */
    else while (i0 < ua.n && ua.it[i0].page <= r->list_page) i0++;
    for (i1 = i0; i1 < ua.n && ua.it[i1].page <= r->list_last + 1; i1++) ;
    if (r->n > i1 - i0) { nw = (AItem *)realloc(ua.it, (size_t)(ua.n + r->n - (i1 - i0)) * sizeof *nw); if (!nw) return; ua.it = nw; }
    for (i = i0; i < i1; i++) item_free(&ua.it[i]);
    if (i1 < ua.n) memmove(ua.it + i0 + r->n, ua.it + i1, (size_t)(ua.n - i1) * sizeof *ua.it);
    if (r->n) memcpy(ua.it + i0, r->items, (size_t)r->n * sizeof *ua.it);
    ua.n += r->n - (i1 - i0);
    free(r->items);                                                           /* the strings moved */
    r->items = NULL; r->n = 0;
}

static const wchar_t *title_text(const char *id)
{
    static const struct { const char *id; const wchar_t *ko, *en; } t[] = {
        {"annot.add.markup", L"표시 넣기", L"Add markup"}, {"annot.add.note", L"메모 넣기", L"Add note"}, {"annot.add.text", L"글상자 넣기", L"Add text box"},
        {"annot.add.rect", L"사각형 넣기", L"Add rectangle"}, {"annot.add.image", L"그림 도장 넣기", L"Add picture stamp"}, {"annot.set", L"주석 고치기", L"Change annotation"},
        {"annot.delete", L"주석 지우기", L"Delete annotation"}, {"stamp.apply", L"도장 넣기", L"Add stamp"}, {"stamp.remove", L"도장 제거", L"Remove stamp"},
        {"flatten", L"주석·양식 고정", L"Flatten"}, {"properties.set", L"문서 정보 고치기", L"Change properties"}, {"pages.apply", L"쪽 정리", L"Organise pages"}, {"text.replace", L"글자 고치기", L"Edit text"},
        {"redact", L"가림 적용", L"Apply redaction"}, {"sanitize", L"공유용 정리", L"Sanitise for sharing"}};
    static wchar_t raw[64];
    int i;
    for (i = 0; i < (int)(sizeof t / sizeof t[0]); i++) if (!strcmp(id, t[i].id)) return ui_is_ko() ? t[i].ko : t[i].en;
    { wchar_t *w = app_utf8_to_w(id); _snwprintf(raw, 64, L"%ls", w ? w : L""); free(w); }
    return raw;
}

static void error_notice(const AResult *r)
{
    ua.errors++;
    snprintf(ua.last_error, sizeof ua.last_error, "%s: %s", r->code, r->msg);
    err_show(r->code, r->msg, r->path, ERR_STATUS);               /* WP-1.20: the one place (errors.c) */
}

void annot_on_result(void *p)
{
    AResult *r = (AResult *)p;
    int i, nth = 0;
    dt_result_handled();
    if (r->doc != frame_doc()) { items_free(r->items, r->n); free(r); return; }
    if (r->op == AJ_SCAN) {                                         /* 1.1: some more pages of the list; nothing of the document has changed */
        if (r->list_ms > ua.job_ms[AJ_LIST]) ua.job_ms[AJ_LIST] = r->list_ms;
        if (ua.scan_open) ua.list_ms_open += r->list_ms;
        ua.scanning = r->more;
        if (!r->more) ua.scan_open = 0;
        merge_items(r);
        if (ua.sel_id && find_item(ua.sel_page, ua.sel_id) < 0) { ua.sel_id = 0; canvas_invalidate(); }
        annot_panel_changed();
        items_free(r->items, r->n);
        free(r);
        return;
    }
    if (ua.busy > 0) ua.busy--;
    if (r->op == AJ_SAVE && ua.saving > 0) ua.saving--;
    if (changes(r->op, r->expect) && ua.changing > 0) ua.changing--;
    if (r->op == AJ_EXPORT) {
        wchar_t *w = app_utf8_to_w(r->path);
        ua.export_ok = r->ok;
        snprintf(ua.export_path, sizeof ua.export_path, "%s", r->path);
        if (r->ok) notice(US_AN_EXPORTED, w); else error_notice(r);
        free(w);
        items_free(r->items, r->n);
        free(r);
        red_settled();
        return;
    }
    if (!r->ok) {
        error_notice(r);
        if (r->op == AJ_SAVE && (!strcmp(r->code, "TARGET_LOCKED") || !strcmp(r->code, "CHANGED_ON_DISK"))) dlg_offer_save_as();      /* design 4.6 step 5 (C48) + WP-4.8 (C150) */
    }
    ua.njob++; if (r->ms > ua.job_ms[r->op & 15]) ua.job_ms[r->op & 15] = r->ms;       /* the longest job of each kind (the doc thread never stalls the UI; the figure says what a render waits) */
    if (r->more) { ua.scanning = 1; ua.scan_open = r->op == AJ_LIST; }
    else if (r->op == AJ_SAVE && r->list_page == 0) ua.scanning = 0;
    if (!r->known) red_want_off();
    if (!r->known) {                                                /* 1.0.3: the job could not say: what was unsaved is unsaved. After an engine error the state and the list are read again */
        if (r->op != AJ_LIST && r->op != AJ_SYNC) annot_sync(-1, -1, 0);
        items_free(r->items, r->n);
        free(r);
        return;
    }
    ua.dirty = r->dirty; ua.can_undo = r->can_undo; ua.can_redo = r->can_redo;
    red_pending_is(r->redacted);
    /* WP-1.20: a dialog changed the document and the journal says nothing is unsaved: the journal of a session stops counting after an operation that was abandoned (finding in the
     * build note), so the change would not be saved and closing would not ask. The window then goes by what it did itself until the next save or open. */
    if (r->op == AJ_SYNC && r->expect && !r->dirty) ua.forced = 1;
    if (r->ok && r->op == AJ_SAVE) ua.forced = 0;
    snprintf(ua.undo_title, sizeof ua.undo_title, "%s", r->undo_title);
    if (r->op == AJ_SAVE && r->list_page == 0 && ed.h && ed.mode == 3 && (i = find_item(ed.item_page, ed.item_id)) >= 0) {       /* 1.1: every object got a new number: the open text belongs to the same annotation, counted within its page */
        while (i > 0 && ua.it[i - 1].page == ed.item_page) { i--; nth++; }
        for (i = 0; i < r->n && r->items[i].page < ed.item_page; i++) ;
        if (i + nth < r->n && r->items[i + nth].page == ed.item_page) ed.item_id = r->items[i + nth].id;
    }
    merge_items(r);
    if (r->op == AJ_SAVE) ua.sel_id = 0;                            /* every object was renumbered */
    if (r->ok && r->sel_id) { ua.sel_page = r->sel_page; ua.sel_id = r->sel_id; }
    else if (ua.sel_id && find_item(ua.sel_page, ua.sel_id) < 0) ua.sel_id = 0;
    if (r->ok) {
        if (r->op == AJ_SAVE) frame_notice(ui_w(US_AN_SAVED));
        else if (r->op == AJ_UNDO) notice(US_AN_UNDONE, title_text(r->done_title));
        else if (r->op == AJ_REDO) notice(US_AN_REDONE, title_text(r->done_title));
        else if (r->op == AJ_DELETE) frame_notice(ui_w(US_AN_DELETED));
        else if (r->op == AJ_SET) frame_notice(ui_w(US_AN_CHANGED));
        else if (r->op != AJ_LIST && r->op != AJ_SYNC) notice(US_AN_ADDED, annot_type_label(r->op == AJ_MARKUP ? ua.lm_kind : r->sel_kind));
    }
    if (red_contents() >= 0 && r->contents != red_contents()) sel_pages_changed(r->first <= r->last ? r->first : -1, r->last);      /* 1.1: the pages say something else (not: a comment was added) */
    if (r->op == AJ_SAVE && ed.h && ed.end_later) annot_editor_end(1);
    if (r->first <= r->last || (r->first == -1 && r->last == -1)) { canvas_pages_changed(r->first, r->last); sidebar_pages_edited(r->first, r->last); te_pages_edited(); }
    frame_title_refresh();
    frame_status_changed();
    annot_panel_changed();
    canvas_invalidate();
    red_doc_state(r->before, r->state, r->contents, r->ok && r->op == AJ_SAVE);
    if (r->ok && r->op == AJ_SAVE && r->path[0]) {                  /* WP-1.20, Save As: the session now continues from the new file; the window follows it (nothing is unsaved: no question) */
        wchar_t *w = app_utf8_to_w(r->path);
        if (w && _wcsicmp(w, frame_path())) { int pg = canvas_page(); items_free(r->items, r->n); free(r); red_park(NULL); frame_saved_as(w, pg); red_park_done(); free(w); return; }
        free(w);
    }
    items_free(r->items, r->n);
    free(r);
}

/* ------------------------------------------------------------------ document events */

void annot_ui_init(HWND frame, int dpi)
{
    ua.frame = frame;
    ua.dpi = dpi;
    annot_panel_create(frame, dpi);
    te_init(frame);                                                 /* WP-1.17: the text-edit screen */
}

static void editor_kill(void)
{
    if (ed.h) { HWND h = ed.h; ed.h = NULL; DestroyWindow(h); }
    if (ed.font) { DeleteObject(ed.font); ed.font = NULL; }
    free(ed.orig); ed.orig = NULL;
    ed.mode = 0;
}

void annot_doc_loading(void)
{
    red_doc_loading();                                              /* WP-1.16: the hits, the marks and the confirmation belong to the document that goes */
    editor_kill();
    te_doc_changed();                                               /* WP-1.17 */
    items_free(ua.it, ua.n);
    ua.it = NULL; ua.n = 0; ua.tool = TL_NONE; ua.sel_id = 0; ua.dirty = ua.can_undo = ua.can_redo = ua.forced = 0; ua.busy = ua.changing = ua.saving = ua.scanning = ua.scan_open = 0; ua.drag = 0; ua.list_ms_open = 0;
    ua.undo_title[0] = 0;
    annot_panel_changed();
}

void annot_doc_closed(void) { annot_doc_loading(); frame_title_refresh(); }

void annot_doc_opened(int recovered)
{
    AJob *j = new_job(AJ_LIST);
    if (j) { j->nq = recovered; submit(j); }                        /* 1.1: a recovered document has unsaved changes, also before the list says so */
}

int annot_confirm_discard(void)
{
    if (!annot_dirty() && !annot_unfinished()) return 1;            /* 1.1: also for what is still on its way (frame_edits_first has waited for it) */
    ua.discard_asked++;
    if (st_active()) return 1;                                      /* a test never waits for a person */
    return MessageBoxW(frame_hwnd(), ui_w(US_AN_DISCARD), L"Meok", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK;
}

/* ------------------------------------------------------------------ the text editor */

static LRESULT CALLBACK ed_sub(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)ref;
    if ((m == WM_CHAR || m == WM_PASTE || m == EM_REPLACESEL || m == WM_IME_STARTCOMPOSITION) && ed.h == h && !IsWindowVisible(h)) canvas_reveal(ed.page, ed.x0, ed.y0, ed.x1, ed.y1);       /* 1.1: scrolled away: what is typed is seen */
    switch (m) {
    case WM_IME_STARTCOMPOSITION: ed.composing = 1; break;
    case WM_IME_ENDCOMPOSITION: { LRESULT r = DefSubclassProc(h, m, wp, lp); ed.composing = 0; ed.last_end = app_ms(); return r; }
    case WM_CHAR:
        if (wp == 10 || wp == 27) return 0;                                                     /* Ctrl+Enter and Esc are keys here, not characters */
        if (wp == '\r' && ed.last_end > 0 && app_ms() - ed.last_end < 60.0) return 0;           /* the Enter that completed a syllable is not a new line */
        break;
    case WM_KEYDOWN: {
        int mods = app_mods();
        unsigned vk = (unsigned)wp;
        if (vk == VK_PROCESSKEY) break;
        if (cmd_key_typing(vk, mods)) return 0;
        if (vk == VK_RETURN && (mods & KM_CTRL)) { if (!ed.composing) PostMessageW(annot_panel_hwnd(), WM_MK_ANNOT_END, 1, ed.serial); return 0; }
        if (vk == VK_ESCAPE) { if (!ed.composing) PostMessageW(annot_panel_hwnd(), WM_MK_ANNOT_END, 0, ed.serial); return 0; }
        if (vk == VK_RETURN && st_active() && !ed.composing) { SendMessageW(h, EM_REPLACESEL, TRUE, (LPARAM)L"\r\n"); return 0; }   /* the self-test sends no WM_CHAR for a key */
        break;
    }
    case WM_KILLFOCUS: if (!st_active() && ed.h == h) PostMessageW(annot_panel_hwnd(), WM_MK_ANNOT_END, 1, ed.serial); break;
    case WM_NCDESTROY: RemoveWindowSubclass(h, ed_sub, id); break;
    default: break;
    }
    return DefSubclassProc(h, m, wp, lp);
}

static void editor_place(void)
{
    int ox, oy, w, h, cw, ch;
    float sc = canvas_scale();
    POINT p;
    RECT want, cr;
    if (!ed.h || !canvas_page_origin(ed.page, &ox, &oy) || sc <= 0) return;
    if (!ed.font || ed.font_sc != sc) {
        LOGFONTW lf;
        char face[64];
        wchar_t *wf;
        memset(&lf, 0, sizeof lf);
        lf.lfHeight = -(int)(ed.size_pt * sc + 0.5f);
        if (lf.lfHeight > -9) lf.lfHeight = -9;
        lf.lfCharSet = DEFAULT_CHARSET;
        if (!settings_get("TextBoxFont", face, sizeof face) || !face[0]) snprintf(face, sizeof face, "맑은 고딕");
        wf = app_utf8_to_w(face);
        _snwprintf(lf.lfFaceName, LF_FACESIZE, L"%ls", wf ? wf : L"");
        free(wf);
        if (ed.font) DeleteObject(ed.font);
        ed.font = CreateFontIndirectW(&lf);
        ed.font_sc = sc;
        SendMessageW(ed.h, WM_SETFONT, (WPARAM)ed.font, TRUE);
    }
    p.x = ox + (int)floorf(ed.x0 * sc); p.y = oy + (int)floorf(ed.y0 * sc);
    w = (int)ceilf((ed.x1 - ed.x0) * sc); h = (int)ceilf((ed.y1 - ed.y0) * sc);
    if (w < S(120)) w = S(120);
    if (h < S(32)) h = S(32);
    MapWindowPoints(canvas_hwnd(), ua.frame, &p, 1);
    want.left = p.x; want.top = p.y; want.right = p.x + w; want.bottom = p.y + h;
    canvas_client_size(&cw, &ch);
    cr.left = cr.top = 0; cr.right = cw; cr.bottom = ch;
    MapWindowPoints(canvas_hwnd(), ua.frame, (POINT *)&cr, 2);
    {                                                                   /* 1.1: it moves along the edge, and is no larger than the canvas; it used to hide when one edge was cut off, and the keys still went into it */
        RECT vis;
        if (!IntersectRect(&vis, &want, &cr)) { if (IsWindowVisible(ed.h)) ShowWindow(ed.h, SW_HIDE); return; }
        if (w > cr.right - cr.left) w = cr.right - cr.left;
        if (h > cr.bottom - cr.top) h = cr.bottom - cr.top;
        if (want.left > cr.right - w) want.left = cr.right - w;
        if (want.top > cr.bottom - h) want.top = cr.bottom - h;
        if (want.left < cr.left) want.left = cr.left;
        if (want.top < cr.top) want.top = cr.top;
        want.right = want.left + w; want.bottom = want.top + h;
    }
    if (!EqualRect(&want, &ed.placed)) { MoveWindow(ed.h, want.left, want.top, w, h, TRUE); ed.placed = want; }
    if (!IsWindowVisible(ed.h)) ShowWindow(ed.h, SW_SHOWNA);
    SetWindowPos(ed.h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void editor_open(int mode, int page0, float x0, float y0, float x1, float y1, const char *initial, int page1, int id)
{
    wchar_t *w;
    char sz[16];
    float pw = 0, ph = 0;
    editor_kill();
    if (frame_doc_busy()) return;
    ed.mode = mode; ed.page = page0; ed.item_page = page1; ed.item_id = id; ed.serial++; ed.composing = ed.end_later = 0; ed.last_end = 0;
    if (canvas_page_size(page0, &pw, &ph)) {                         /* inside the page */
        if (x1 > pw) { x0 -= x1 - pw; x1 = pw; }
        if (y1 > ph) { y0 -= y1 - ph; y1 = ph; }
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
    }
    ed.x0 = x0; ed.y0 = y0; ed.x1 = x1; ed.y1 = y1; ed.font_sc = 0; memset(&ed.placed, 0, sizeof ed.placed);
    ed.size_pt = settings_get("TextBoxSize", sz, sizeof sz) && atof(sz) >= 6 && atof(sz) <= 72 ? (float)atof(sz) : 11.0f;
    ed.h = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_CLIPSIBLINGS, 0, 0, 10, 10, ua.frame, (HMENU)(INT_PTR)900,
                           GetModuleHandleW(NULL), NULL);
    if (!ed.h) return;
    SendMessageW(ed.h, EM_SETLIMITTEXT, 4000, 0);
    SetWindowSubclass(ed.h, ed_sub, 1, 0);
    w = app_utf8_to_w(initial ? initial : "");
    if (w) {
        wchar_t *c = (wchar_t *)malloc((wcslen(w) * 2 + 1) * sizeof(wchar_t));                   /* the edit control wants CR LF */
        size_t i, k = 0;
        if (c) { for (i = 0; w[i]; i++) { if (w[i] == L'\n' && (i == 0 || w[i - 1] != L'\r')) c[k++] = L'\r'; c[k++] = w[i]; } c[k] = 0; SetWindowTextW(ed.h, c); free(c); }
        ed.orig = w;
    }
    editor_place();
    app_set_focus(ed.h);
    SendMessageW(ed.h, EM_SETSEL, 0, -1);
    canvas_invalidate();
    frame_toolbar_changed();                                          /* 1.1: Save can be chosen while a text is open */
}

void annot_editor_msg(int commit, int serial) { if (ed.h && serial == ed.serial) annot_editor_end(commit); }

void annot_editor_end(int commit)
{
    HWND h = ed.h;
    wchar_t *w;
    char *u, *c;
    int len, mode = ed.mode, page = ed.page, ipage = ed.item_page, iid = ed.item_id, changed;
    float x0 = ed.x0, y0 = ed.y0, x1 = ed.x1, y1 = ed.y1, size = ed.size_pt;
    if (!h) return;
    if (commit && mode == 3 && ua.saving) { ed.end_later = 1; return; }     /* 1.1: the save gives every annotation a new number: under the old one the text was refused ("already gone"), and lost */
    len = GetWindowTextLengthW(h);
    w = (wchar_t *)calloc((size_t)len + 2, sizeof(wchar_t));
    if (w) GetWindowTextW(h, w, len + 1);
    u = w ? app_w_to_utf8(w) : NULL;
    changed = !ed.orig || !w || wcscmp(ed.orig, w);
    editor_kill();
    app_set_focus(canvas_hwnd());
    free(w);
    if (u) {                                                          /* CR LF -> LF: the core breaks lines at LF */
        for (c = u; *c; c++) if (*c == '\r' && c[1] == '\n') memmove(c, c + 1, strlen(c));
    }
    if (commit && u) {
        int blank = 1;
        for (c = u; *c; c++) if ((unsigned char)*c > ' ') { blank = 0; break; }
        if (mode == 3) {
            if (changed) { AJob *j = new_job(AJ_SET); if (j) { j->page = ipage - 1; j->id = iid; j->text = dupz(u); submit(j); } }
        } else if (blank) frame_notice(ui_w(US_AN_BLANK));
        else if (mode == 1) { AJob *j = new_job(AJ_NOTE); if (j) { j->page = page; j->x = x0; j->y = y0; j->text = dupz(u); submit(j); } }
        else if (mode == 2) {
            AJob *j = new_job(AJ_BOX);
            if (j) {
                char face[64];
                j->page = page; j->r.x0 = x0; j->r.y0 = y0; j->r.x1 = x1; j->r.y1 = y1; j->size = size; j->text = dupz(u);
                if (settings_get("TextBoxFont", face, sizeof face)) snprintf(j->font, sizeof j->font, "%s", face);
                submit(j);
            }
        }
    }
    free(u);
    canvas_invalidate();
    frame_toolbar_changed();
}

void annot_finish(void)                                             /* 1.1: a save, a close or an open comes: the text that is open goes in, as with a click beside it */
{
    if (ed.h && ed.composing) {                                      /* a syllable is open: it is finished first, and the end comes from a message posted after that */
        HIMC im = ImmGetContext(ed.h);
        if (im) { ImmNotifyIME(im, NI_COMPOSITIONSTR, CPS_COMPLETE, 0); ImmReleaseContext(ed.h, im); }
        PostMessageW(annot_panel_hwnd(), WM_MK_ANNOT_END, 1, ed.serial);
    } else annot_editor_end(1);
    te_finish();
}

/* ------------------------------------------------------------------ commands */

static void make_markup(int kind, int str)
{
    int pg;
    const mk_quad *q;
    int n;
    AJob *j;
    float rgb[3];
    if (!sel_quads(&pg, &q, &n)) { notice(US_AN_SELECT_FIRST, ui_w(str)); return; }
    j = new_job(AJ_MARKUP);
    if (!j) return;
    j->q = (mk_quad *)malloc((size_t)n * sizeof(mk_quad));
    if (!j->q) { free(j); return; }
    memcpy(j->q, q, (size_t)n * sizeof(mk_quad));
    j->nq = n; j->page = pg; j->kind = kind;
    j->has_rgb = setting_colour(kind == MK_ANNOT_HIGHLIGHT ? "HighlightColor" : "UnderlineColor", kind == MK_ANNOT_HIGHLIGHT ? "#FFEB3B" : "#E53935", rgb);
    memcpy(j->rgb, rgb, sizeof rgb);
    ua.lm_page = pg + 1; ua.lm_n = n > 64 ? 64 : n; ua.lm_kind = kind == MK_ANNOT_HIGHLIGHT ? AK_HIGHLIGHT : kind == MK_ANNOT_UNDERLINE ? AK_UNDERLINE : AK_STRIKE;
    memcpy(ua.lm_q, q, (size_t)ua.lm_n * sizeof(mk_quad));
    submit(j);                                                      /* 1.1: its answer says that it is done (annot_on_result); said here, it stood in the status bar while nothing was done yet */
    sel_clear();
}

static void remember_image(const char *path)
{
    char keep[5][1040], key[24], v[1040];
    int i, n = 0;
    snprintf(keep[n++], 1040, "%s", path);
    for (i = 1; i <= 5 && n < 5; i++) {
        snprintf(key, sizeof key, "ImageRecent%d", i);
        if (settings_get(key, v, sizeof v) && v[0] && strcmp(v, path)) snprintf(keep[n++], 1040, "%s", v);
    }
    for (i = 0; i < n; i++) { snprintf(key, sizeof key, "ImageRecent%d", i + 1); settings_set(key, keep[i]); }
}

static int pick_image(void)
{
    wchar_t file[1040] = L"", filter[160], *w;
    OPENFILENAMEW ofn;
    int k;
    if (st_active()) {                                               /* a dialog would wait for a person: the script gives the path */
        if (!ua.test_image[0]) return 0;
        snprintf(ua.image_path, sizeof ua.image_path, "%s", ua.test_image);
        remember_image(ua.image_path);
        return 1;
    }
    k = _snwprintf(filter, 160, L"%ls", ui_w(US_AN_FILTER_IMAGE)); filter[k++] = 0;
    k += _snwprintf(filter + k, 160 - (size_t)k, L"*.png;*.jpg;*.jpeg"); filter[k++] = 0; filter[k] = 0;
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn; ofn.hwndOwner = frame_hwnd(); ofn.lpstrFilter = filter; ofn.lpstrFile = file; ofn.nMaxFile = 1040;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | frame_dialog_flags();
    {   char last[1040];
        wchar_t dir[1040];
        if (settings_get("ImageRecent1", last, sizeof last) && last[0] && (w = app_utf8_to_w(last)) != NULL) {
            wchar_t *sl;
            _snwprintf(dir, 1040, L"%ls", w); free(w);
            sl = wcsrchr(dir, L'\\');
            if (sl) { *sl = 0; ofn.lpstrInitialDir = dir; }
        }
        if (!GetOpenFileNameW(&ofn)) return 0;
    }
    { char *u8 = app_w_to_utf8(file);
      if (!u8) return 0;
      snprintf(ua.image_path, sizeof ua.image_path, "%s", u8);
      free(u8); }
    remember_image(ua.image_path);
    return 1;
}

static int export_target(char *out, size_t cap, int *fmt)
{
    wchar_t file[1040] = L"", filter[100], name[300];
    OPENFILENAMEW ofn;
    const wchar_t *p = frame_path(), *base = wcsrchr(p, L'\\');
    char *u;
    int k;
    if (st_active()) {
        if (!ua.test_export[0]) return 0;
        snprintf(out, cap, "%s", ua.test_export);
    } else {
        _snwprintf(name, 300, L"%ls", base ? base + 1 : p);
        { wchar_t *dot = wcsrchr(name, L'.'); if (dot) *dot = 0; }
        _snwprintf(file, 1040, L"%ls%ls.csv", name, ui_is_ko() ? L"_주석" : L"_comments");        /* WP-2.9c (C83) */
        k = _snwprintf(filter, 100, L"CSV (*.csv)"); filter[k++] = 0;
        k += _snwprintf(filter + k, 100 - (size_t)k, L"*.csv"); filter[k++] = 0;
        k += _snwprintf(filter + k, 100 - (size_t)k, L"Markdown (*.md)"); filter[k++] = 0;
        k += _snwprintf(filter + k, 100 - (size_t)k, L"*.md"); filter[k++] = 0;
        k += _snwprintf(filter + k, 100 - (size_t)k, L"Text (*.txt)"); filter[k++] = 0;
        k += _snwprintf(filter + k, 100 - (size_t)k, L"*.txt"); filter[k++] = 0; filter[k] = 0;
        memset(&ofn, 0, sizeof ofn);
        ofn.lStructSize = sizeof ofn; ofn.hwndOwner = frame_hwnd(); ofn.lpstrFilter = filter; ofn.lpstrFile = file; ofn.nMaxFile = 1040; ofn.lpstrDefExt = L"csv";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER | OFN_NOCHANGEDIR | frame_dialog_flags();
        if (!GetSaveFileNameW(&ofn)) return 0;
        u = app_w_to_utf8(file);
        if (!u) return 0;
        snprintf(out, cap, "%s", u);
        free(u);
    }
    k = (int)strlen(out);
    *fmt = k > 3 && !_stricmp(out + k - 3, ".md") ? MK_EXPORT_MD : k > 4 && !_stricmp(out + k - 4, ".txt") ? MK_EXPORT_TXT : MK_EXPORT_CSV;
    return 1;
}

void annot_export_ask(void)
{
    char path[1040];
    int fmt;
    AJob *j;
    if (canvas_state() != 2 || !export_target(path, sizeof path, &fmt)) return;
    j = new_job(AJ_EXPORT);
    if (!j) return;
    j->path = dupz(path); j->fmt = fmt;
    submit(j);
}

/* Save the session to `path` (the open file: Ctrl+S; another: Save As). overwrite: an existing target may be replaced (the dialog or design 4.6 said yes);
 * backup: a copy of what is replaced goes to the profile's backup folder. WP-1.20 moved the decisions (first-use notice, Save As by default) to dialogs.c. */
void annot_save_to(const wchar_t *path, int overwrite, int backup)
{
    AJob *j = new_job(AJ_SAVE);
    if (!j) return;
    canvas_release_for_save();                                      /* WP-3.5 (C46): the bitmaps of the pages that are not on the screen are freed before the save needs the memory */
    j->path = app_w_to_utf8(path);
    j->overwrite = overwrite;
    j->backup = backup;
    submit(j);
}

void annot_sync(int first0, int last0, int changed)
{
    AJob *j = new_job(AJ_SYNC);
    if (!j) return;
    j->page = first0; j->id = last0; j->nq = changed;
    submit(j);
}

void annot_mark_saved(void)                                         /* the organiser wrote the file, annotations included: nothing here is unsaved any more */
{
    ua.dirty = ua.can_undo = ua.can_redo = ua.forced = 0;
    ua.undo_title[0] = 0;
    frame_title_refresh();
    frame_status_changed();
}

void annot_cmd(int id)
{
    switch (id) {
    case CMD_HIGHLIGHT: make_markup(MK_ANNOT_HIGHLIGHT, US_AT_HIGHLIGHT); break;
    case CMD_UNDERLINE: make_markup(MK_ANNOT_UNDERLINE, US_AT_UNDERLINE); break;
    case CMD_STRIKE: make_markup(MK_ANNOT_STRIKEOUT, US_AT_STRIKE); break;
    case CMD_NOTE: te_leave(); ua.tool = TL_NOTE; frame_notice(ui_w(US_AN_TOOL_NOTE)); break;
    case CMD_TEXTBOX: te_leave(); ua.tool = TL_BOX; frame_notice(ui_w(US_AN_TOOL_BOX)); break;
    case CMD_RECT: te_leave(); ua.tool = TL_RECT; frame_notice(ui_w(US_AN_TOOL_RECT)); break;
    case CMD_IMAGE_STAMP: if (pick_image()) { te_leave(); ua.tool = TL_IMAGE; frame_notice(ui_w(US_AN_TOOL_IMAGE)); } break;
    case CMD_ANNOT_DELETE: annot_delete_selected(); break;
    case CMD_UNDO: send_simple(AJ_UNDO, 0, 0); break;
    case CMD_REDO: send_simple(AJ_REDO, 0, 0); break;
    case CMD_ANNOT_LIST: annot_panel_toggle(); break;
    case CMD_ANNOT_EXPORT: annot_export_ask(); break;
    default: break;
    }
}

int annot_esc(void)
{
    if (te_esc()) return 1;                                         /* WP-1.17: the text-edit box, then the mode */
    if (ed.h) { annot_editor_end(0); return 1; }
    if (ua.drag) { ua.drag = 0; if (!st_active() && GetCapture() == canvas_hwnd()) ReleaseCapture(); canvas_invalidate(); return 1; }
    if (ua.tool) { ua.tool = TL_NONE; frame_notice(L""); return 1; }
    if (ua.sel_id) { ua.sel_id = 0; annot_panel_changed(); canvas_invalidate(); return 1; }
    return 0;
}

/* ------------------------------------------------------------------ select, hit test, mouse */

static void item_box(const AItem *a, float *x0, float *y0, float *x1, float *y1)       /* page points: the quads of a markup, else the rectangle */
{
    int k, m;
    if (a->nq > 0) {
        const float *f = &a->q[0].ulx;
        *x0 = *x1 = f[0]; *y0 = *y1 = f[1];
        for (k = 0; k < a->nq; k++) { f = &a->q[k].ulx; for (m = 0; m < 8; m += 2) { if (f[m] < *x0) *x0 = f[m]; if (f[m] > *x1) *x1 = f[m]; if (f[m + 1] < *y0) *y0 = f[m + 1]; if (f[m + 1] > *y1) *y1 = f[m + 1]; } }
    } else { *x0 = a->rect[0]; *y0 = a->rect[1]; *x1 = a->rect[2]; *y1 = a->rect[3]; }
}

void annot_select_item(int i, int navigate)
{
    const AItem *a;
    if (i < 0 || i >= ua.n) return;
    a = &ua.it[i];
    ua.sel_page = a->page; ua.sel_id = a->id;
    if (navigate) {
        float x0, y0, x1, y1;
        item_box(a, &x0, &y0, &x1, &y1);
        nav_jump(a->page);
        canvas_reveal(a->page - 1, x0, y0, x1, y1);
    }
    annot_panel_changed();
    canvas_invalidate();
}

static int hit_test(int page0, float x, float y)
{
    int i;
    float tol = 3.0f / (canvas_scale() > 0.1f ? canvas_scale() : 1.0f) + 1.0f;
    for (i = ua.n - 1; i >= 0; i--) {                               /* the one drawn last is on top */
        const AItem *a = &ua.it[i];
        float x0, y0, x1, y1;
        int inside;
        if (a->page != page0 + 1) continue;
        if (a->nq > 0) {
            int k, m;
            for (k = 0; k < a->nq; k++) {
                const float *f = &a->q[k].ulx;
                float qx0 = f[0], qx1 = f[0], qy0 = f[1], qy1 = f[1];
                for (m = 2; m < 8; m += 2) { if (f[m] < qx0) qx0 = f[m]; if (f[m] > qx1) qx1 = f[m]; if (f[m + 1] < qy0) qy0 = f[m + 1]; if (f[m + 1] > qy1) qy1 = f[m + 1]; }
                if (x >= qx0 - tol && x <= qx1 + tol && y >= qy0 - tol && y <= qy1 + tol) return i;
            }
            continue;
        }
        item_box(a, &x0, &y0, &x1, &y1);
        inside = x >= x0 - tol && x <= x1 + tol && y >= y0 - tol && y <= y1 + tol;
        if (!inside) continue;
        if (a->kind == AK_RECT && x > x0 + 2 * tol && x < x1 - 2 * tol && y > y0 + 2 * tol && y < y1 - 2 * tol) continue;     /* an empty rectangle: only its border */
        return i;
    }
    return -1;
}

static void place_tool(void)
{
    float x0 = ua.d0x < ua.d1x ? ua.d0x : ua.d1x, x1 = ua.d0x < ua.d1x ? ua.d1x : ua.d0x, y0 = ua.d0y < ua.d1y ? ua.d0y : ua.d1y, y1 = ua.d0y < ua.d1y ? ua.d1y : ua.d0y;
    int tool = ua.tool, pg = ua.drag_page;
    float sc = canvas_scale(), pw = 0, ph = 0;
    int small = (x1 - x0) * sc < 8 && (y1 - y0) * sc < 8;           /* a click, not a drag */
    ua.tool = TL_NONE;
    canvas_page_size(pg, &pw, &ph);
    if (tool == TL_BOX) {
        if (small) { x1 = x0 + 200; y1 = y0 + 50; }
        if (x1 - x0 < 40) x1 = x0 + 40;
        if (y1 - y0 < 20) y1 = y0 + 20;
        editor_open(2, pg, x0, y0, x1, y1, "", 0, 0);
    } else if (tool == TL_RECT) {
        AJob *j;
        if (small) return;
        j = new_job(AJ_RECT);
        if (!j) return;
        j->page = pg; j->r.x0 = x0; j->r.y0 = y0; j->r.x1 = x1; j->r.y1 = y1;
        j->has_rgb = setting_colour("UnderlineColor", "#E53935", j->rgb);
        submit(j);
    } else if (tool == TL_IMAGE) {
        AJob *j = new_job(AJ_IMAGE);
        if (!j) return;
        j->page = pg; j->path = dupz(ua.image_path);
        j->r.x0 = x0; j->r.y0 = y0;
        j->r.x1 = small ? x0 : x1; j->r.y1 = y0;                    /* nothing given: 2 in wide; the width only: the picture's own aspect (core) */
        if (small && pw > 144 && x0 + 144 > pw) j->r.x0 = pw - 144;
        if (small) j->r.x1 = j->r.x0;
        submit(j);
    }
}

int annot_mouse(UINT msg, WPARAM wp, LPARAM lp)
{
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp), pg = 0, inside;
    float xp = 0, yp = 0;
    (void)wp;
    if (canvas_state() != 2) return 0;
    if (te_mouse(msg, wp, lp)) return 1;                            /* WP-1.17: the mode of editing text takes the mouse */
    switch (msg) {
    case WM_LBUTTONDOWN: {
        double now = app_ms();
        int near_same, hit;
        if (ed.h) { annot_editor_end(1); return 1; }                  /* a click elsewhere finishes the text */
        inside = canvas_client_to_page(x, y, &pg, &xp, &yp);
        if (ua.tool) {
            if (!inside || frame_doc_busy()) return 1;
            if (ua.tool == TL_NOTE) { ua.tool = TL_NONE; editor_open(1, pg, xp, yp, xp + 220, yp + 70, "", 0, 0); return 1; }
            ua.drag = 1; ua.drag_page = pg; ua.d0x = ua.d1x = xp; ua.d0y = ua.d1y = yp;
            if (!st_active()) SetCapture(canvas_hwnd());
            return 1;
        }
        near_same = abs(x - ua.pclick.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 && abs(y - ua.pclick.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        ua.nclick = (ua.nclick > 0 && near_same && now - ua.tclick <= (double)GetDoubleClickTime()) ? ua.nclick + 1 : 1;
        ua.tclick = now; ua.pclick.x = x; ua.pclick.y = y;
        ua.dn.x = x; ua.dn.y = y; ua.dn_moved = 0; ua.dn_markup = -1;
        hit = inside ? hit_test(pg, xp, yp) : -1;
        if (hit < 0) { if (ua.sel_id) { ua.sel_id = 0; annot_panel_changed(); canvas_invalidate(); } return 0; }
        if (ua.it[hit].nq > 0) { ua.dn_markup = hit; return 0; }      /* a markup lies over text: a drag still selects it; a click selects the annotation */
        {
            const AItem *a = &ua.it[hit];
            int again = ua.sel_id == a->id && ua.sel_page == a->page;
            sel_clear();
            annot_select_item(hit, 0);
            if (again && ua.nclick >= 2 && (a->kind == AK_NOTE || a->kind == AK_TEXTBOX)) {      /* double click: edit it */
                if (a->kind == AK_NOTE) editor_open(3, a->page - 1, a->rect[0], a->rect[1] + 18, a->rect[0] + 220, a->rect[1] + 88, a->contents, a->page, a->id);
                else editor_open(3, a->page - 1, a->rect[0], a->rect[1], a->rect[2], a->rect[3], a->contents, a->page, a->id);
                ua.nclick = 0;
            }
        }
        return 1;
    }
    case WM_MOUSEMOVE:
        if (ua.drag) {
            { int ox, oy; float sc = canvas_scale(); if (canvas_page_origin(ua.drag_page, &ox, &oy) && sc > 0) { xp = (float)(x - ox) / sc; yp = (float)(y - oy) / sc; } }
            ua.d1x = xp; ua.d1y = yp;
            canvas_invalidate();
            return 1;
        }
        if (ua.dn_markup >= 0 && (abs(x - ua.dn.x) >= 3 || abs(y - ua.dn.y) >= 3)) ua.dn_moved = 1;
        return 0;
    case WM_LBUTTONUP:
        if (ua.drag) {
            ua.drag = 0;
            if (!st_active() && GetCapture() == canvas_hwnd()) ReleaseCapture();
            place_tool();
            canvas_invalidate();
            return 1;
        }
        if (ua.dn_markup >= 0) {                                      /* a click on a markup: select that annotation, and let the text selection do what it does */
            int hit = ua.dn_markup;
            ua.dn_markup = -1;
            if (!ua.dn_moved && hit < ua.n) annot_select_item(hit, 0);
        }
        return 0;
    case WM_CAPTURECHANGED: ua.drag = 0; return 0;
    default: return 0;
    }
}

HCURSOR annot_cursor(void) { HCURSOR c = te_cursor(); return c ? c : ua.tool ? LoadCursorW(NULL, IDC_CROSS) : NULL; }

/* ------------------------------------------------------------------ painting */

static void outline(HDC dc, int x0, int y0, int x1, int y1, COLORREF c, int w)
{
    HBRUSH b = CreateSolidBrush(c);
    int i;
    for (i = 0; i < w; i++) { RECT r = {x0 - i, y0 - i, x1 + i, y1 + i}; FrameRect(dc, &r, b); }
    DeleteObject(b);
}

void annot_paint_page(HDC dc, int page0, int px, int py, float scale)
{
    int si = annot_selected();
    te_paint_page(dc, page0, px, py, scale);                         /* WP-1.17: the outline of the run under the pointer */
    if (si >= 0 && ua.it[si].page == page0 + 1) {
        float x0, y0, x1, y1;
        item_box(&ua.it[si], &x0, &y0, &x1, &y1);
        outline(dc, px + (int)floorf(x0 * scale) - 2, py + (int)floorf(y0 * scale) - 2, px + (int)ceilf(x1 * scale) + 2, py + (int)ceilf(y1 * scale) + 2, RGB(0x2A, 0x6F, 0xDB), 2);
    }
    if (ua.drag && ua.drag_page == page0) {
        float x0 = ua.d0x < ua.d1x ? ua.d0x : ua.d1x, x1 = ua.d0x < ua.d1x ? ua.d1x : ua.d0x, y0 = ua.d0y < ua.d1y ? ua.d0y : ua.d1y, y1 = ua.d0y < ua.d1y ? ua.d1y : ua.d0y;
        HPEN pen = CreatePen(PS_DOT, 1, RGB(0x2A, 0x6F, 0xDB));
        HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, px + (int)(x0 * scale), py + (int)(y0 * scale), px + (int)(x1 * scale) + 1, py + (int)(y1 * scale) + 1);
        SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(pen);
    }
}

void annot_paint_end(void) { if (ed.h) editor_place(); te_paint_end(); }                      /* after the pages: the editor follows its page, and hides when the page is off the screen */

/* ------------------------------------------------------------------ script hooks and the state file */

int annot_selftest(char **t, int n, char *err, size_t cap)
{
    wchar_t w[1040];
    char *u;
    { int tr = te_selftest(t, n, err, cap); if (tr) return tr; }       /* WP-1.17: te-* and assert-te-* */
    if (!strcmp(t[0], "annot-image") && n >= 2) { st_resolve(t[1], w, 1040); u = app_w_to_utf8(w); snprintf(ua.test_image, sizeof ua.test_image, "%s", u ? u : ""); free(u); return 1; }
    if (!strcmp(t[0], "annot-export-to") && n >= 2) { st_resolve(t[1], w, 1040); u = app_w_to_utf8(w); snprintf(ua.test_export, sizeof ua.test_export, "%s", u ? u : ""); free(u); return 1; }
    if (!strcmp(t[0], "annot-ime") && n >= 2) {                      /* the Korean IME in the editor: the text is in the box, its last syllable still being composed */
        wchar_t *x = app_utf8_to_w(t[1]);
        if (!ed.h) { snprintf(err, cap, "the annotation editor is not open"); free(x); return -1; }
        ed.composing = x && x[0]; SetWindowTextW(ed.h, x ? x : L""); SendMessageW(ed.h, EM_SETSEL, 0x7fffffff, 0x7fffffff);
        free(x);
        return 1;
    }
    if (!strcmp(t[0], "annot-ime-end")) { ed.composing = 0; ed.last_end = app_ms(); return 1; }
    if (!strcmp(t[0], "annot-list-click") && n >= 2) {
        int x, y;
        if (!annot_panel_row_point(atoi(t[1]), &x, &y)) { snprintf(err, cap, "no panel row %s", t[1]); return -1; }
        SendMessageW(annot_panel_hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((short)x, (short)y));
        SendMessageW(annot_panel_hwnd(), WM_LBUTTONUP, 0, MAKELPARAM((short)x, (short)y));
        return 1;
    }
    if (!strcmp(t[0], "annot-list-export")) {
        int x, y;
        if (!annot_panel_button_point(&x, &y)) { snprintf(err, cap, "the panel is not shown"); return -1; }
        SendMessageW(annot_panel_hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((short)x, (short)y));
        SendMessageW(annot_panel_hwnd(), WM_LBUTTONUP, 0, MAKELPARAM((short)x, (short)y));
        return 1;
    }
    if (!strcmp(t[0], "assert-annots") && n >= 2) { if (ua.n != atoi(t[1])) { snprintf(err, cap, "%d annotations are listed, want %s", ua.n, t[1]); return -1; } return 1; }
    if (!strcmp(t[0], "assert-dirty") && n >= 2) { if (annot_dirty() != atoi(t[1])) { snprintf(err, cap, "the document is %s, want %s", ua.dirty ? "unsaved" : "saved", atoi(t[1]) ? "unsaved" : "saved"); return -1; } return 1; }
    if (!strcmp(t[0], "assert-tool") && n >= 2) { if (strcmp(kind_name(ua.tool), t[1])) { snprintf(err, cap, "the tool is %s, want %s", kind_name(ua.tool), t[1]); return -1; } return 1; }
    if (!strcmp(t[0], "assert-editor") && n >= 2) { int open = !strcmp(t[1], "open"); if ((ed.h != NULL) != open) { snprintf(err, cap, "the editor is %s, want %s", ed.h ? "open" : "closed", t[1]); return -1; } return 1; }
    if (!strcmp(t[0], "assert-selected") && n >= 2) { int k = annot_selected(); int want = !strcmp(t[1], "none") ? -1 : kind_of(t[1]); if ((want < 0) != (k < 0) || (k >= 0 && want >= 0 && ua.it[k].kind != want)) { snprintf(err, cap, "selected is %s, want %s", k < 0 ? "none" : ua.it[k].type, t[1]); return -1; } return 1; }
    return 0;
}

void annot_dump(mk_json_out *j)
{
    int i, k, si = annot_selected();
    char *u;
    mk_json_begin_object(j);
    mk_json_kstr(j, "tool", kind_name(ua.tool));
    mk_json_kbool(j, "dirty", annot_dirty() != 0);
    mk_json_kbool(j, "journal_dirty", ua.dirty != 0);
    mk_json_kbool(j, "dirty_forced", ua.forced != 0);
    mk_json_kbool(j, "can_undo", ua.can_undo);
    mk_json_kbool(j, "can_redo", ua.can_redo);
    mk_json_kstr(j, "undo_title", ua.undo_title);
    mk_json_kint(j, "jobs_in_flight", ua.busy);
    mk_json_kint(j, "errors", ua.errors);
    mk_json_kstr(j, "last_error", ua.last_error);
    mk_json_kint(j, "discard_asked", ua.discard_asked);
    mk_json_kint(j, "jobs_done", ua.njob);
    mk_json_knum(j, "list_at_open_ms", ua.list_ms_open);
    mk_json_key(j, "job_max_ms");
    mk_json_begin_object(j);
    { static const char *const nm[13] = {"", "list", "markup", "note", "box", "rect", "image", "set", "delete", "undo", "redo", "save", "export"}; for (i = 1; i <= 12; i++) mk_json_knum(j, nm[i], ua.job_ms[i]); }
    mk_json_end_object(j);
    mk_json_kint(j, "count", ua.n);
    mk_json_key(j, "selected");
    if (si < 0) mk_json_null(j);
    else { mk_json_begin_object(j); mk_json_kint(j, "index", si); mk_json_kint(j, "page", ua.it[si].page); mk_json_kstr(j, "type", ua.it[si].type); mk_json_kstr(j, "name", ua.it[si].name); mk_json_end_object(j); }
    mk_json_key(j, "editor");
    mk_json_begin_object(j);
    mk_json_kbool(j, "open", ed.h != NULL);
    mk_json_kint(j, "mode", ed.mode);
    mk_json_kbool(j, "composing", ed.composing);
    if (ed.h) {
        wchar_t tx[800];
        GetWindowTextW(ed.h, tx, 800);
        u = app_w_to_utf8(tx); mk_json_kstr(j, "text", u ? u : ""); free(u);
        mk_json_kbool(j, "visible", IsWindowVisible(ed.h) != 0);
        mk_json_kint(j, "w", ed.placed.right - ed.placed.left); mk_json_kint(j, "h", ed.placed.bottom - ed.placed.top);
    }
    mk_json_end_object(j);
    mk_json_key(j, "last_markup");
    mk_json_begin_object(j);
    mk_json_kint(j, "page", ua.lm_page);
    mk_json_key(j, "quads");
    mk_json_begin_array(j);
    for (i = 0; i < ua.lm_n; i++) { const float *f = &ua.lm_q[i].ulx; mk_json_begin_array(j); for (k = 0; k < 8; k++) mk_json_num(j, f[k]); mk_json_end_array(j); }
    mk_json_end_array(j);
    mk_json_end_object(j);
    mk_json_key(j, "export");
    mk_json_begin_object(j);
    mk_json_kstr(j, "path", ua.export_path);
    mk_json_kbool(j, "ok", ua.export_ok);
    mk_json_end_object(j);
    mk_json_key(j, "items");
    mk_json_begin_array(j);
    for (i = 0; i < ua.n && i < 300; i++) {
        const AItem *a = &ua.it[i];
        mk_json_begin_object(j);
        mk_json_kint(j, "page", a->page);
        mk_json_kstr(j, "type", a->type);
        mk_json_kstr(j, "name", a->name);
        mk_json_kstr(j, "author", a->author);
        mk_json_kstr(j, "contents", a->contents);
        mk_json_kstr(j, "text", a->text);
        mk_json_end_object(j);
    }
    mk_json_end_array(j);
    mk_json_key(j, "textedit");
    te_dump(j);
    mk_json_key(j, "panel");
    annot_panel_dump(j);
    mk_json_end_object(j);
}
