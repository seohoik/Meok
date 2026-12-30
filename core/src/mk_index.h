/* mk_index.h: the folder search (1.2). An index of the text of every PDF file in the folders that the person chose, so that a word is found in thousands of files at once.
 *
 *   mk_index.c       the store: what is known of each file, and its text, encrypted; opening, adding, removing, tidying up
 *   mk_index_find.c  the search over the store
 *   mk_index_run.c   the update: which files are new, changed or gone, and the reading of them in worker processes
 *   mk_index_read.c  the worker process: opens one PDF after the other and hands out their text
 *   mk_index_os.c    what these need from Windows: encryption, folders, processes
 *   mk_cmd_index.c   the command line, `index`
 *
 * The store lies in <data folder>\index and holds the text of other people's documents, so
 *   - all of it is encrypted (AES-256-GCM). The key is protected by Windows for this user on this computer: a copy of the folder is worthless elsewhere;
 *   - the part of a resident registration number that a mask hides is not in it at all. A number that is typed whole is still found, by a keyed fingerprint;
 *   - the text of a file that is gone, changed or in a folder that was taken out is overwritten at once, not only marked as deleted.
 * Every file that is found in a folder is counted: read, holding pictures without text, locked by a password, not on this computer, or not readable, with the reason. */
#ifndef MK_INDEX_H
#define MK_INDEX_H

#include <stdint.h>

#include "mk_internal.h"

typedef struct mk_index mk_index;

/* What became of a file. SCAN: read, and some pages are pictures whose text nobody has read yet. AWAY: the file lies in the cloud and is not on this computer; it is not fetched. */
enum { MK_IX_DONE = 0, MK_IX_SCAN, MK_IX_LOCKED, MK_IX_AWAY, MK_IX_FAILED, MK_IX_STATES };
const char *mk_ix_state_name(int state);              /* "indexed", "needs-ocr", "locked", "not-local", "failed" */

typedef struct {
    int id;                                            /* stays the same while the index is open; 0: a place that was freed */
    char *path;
    unsigned long long size, mtime, read_at;           /* mtime, read_at: FILETIME */
    unsigned vol, idx_hi, idx_lo;                      /* the file's identity: a file that was only moved or renamed is not read again */
    int state;
    char why[28];                                      /* the code of a failure (DAMAGED, TIMEOUT, CRASHED, FILE_LOCKED ...), "" without one */
    int pages, scans, read, bad;                       /* pages; pictures without text; pages whose picture was read; pages that could not be read */
    int rrn, phone, names;                             /* what the detection found and would tick */
    int ocr;                                           /* the pictures were to be read when the file was */
    unsigned ver;                                      /* MK_IX_TEXT_VERSION of the Meok that read it */
    /* where the text is, and which pairs of characters it has (mk_index.c, "marks") */
    unsigned long long at; unsigned len;               /* place and length in the text file; len 0: no text */
    unsigned char *sig; unsigned nsig;                 /* bytes, a power of two; 0: no text */
    int seen;                                          /* for the update */
} mk_ix_file;

typedef struct { char *path; int ocr; int gone; } mk_ix_folder;        /* ocr: pictures are read as well; gone: it could not be reached at the last update */

/* The last whole update: when it ended, and what it did not look into. */
typedef struct { unsigned long long ended; int hidden, denied; char first_denied[260]; } mk_ix_stamp;

typedef struct { int files, state[MK_IX_STATES]; long long pages; int scans, bad, bad_files; unsigned long long bytes, dead; } mk_ix_sums;

/* write 0: to look at, no other program is kept from changing it. write 1: the one that may change it, made when it is not there. Failures: INDEX_NONE (nothing there), INDEX_BUSY (another Meok changes it),
 * INDEX_FOREIGN (made on another computer or by another user: the key does not open), INDEX_DAMAGED, INDEX_NEWER (made by a later version), INDEX_WRITE. dir NULL: the folder in Meok's data folder. */
mk_status  mk_ix_open(const char *dir_utf8, int write, mk_index **out);
void       mk_ix_close(mk_index *x);
int        mk_ix_exists(const char *dir_utf8);
mk_status  mk_ix_erase(const char *dir_utf8);          /* the whole index: overwritten, then deleted. INDEX_BUSY while another Meok changes it */
const char *mk_ix_dir(const mk_index *x);

/* Folders. add: 1 added, 2 it lies in a folder that is there already, 0 it was there (its ocr is set), -1 failed (mk_last_error). Folders inside the new one are taken into it.
 * remove: the texts of its files go at once; the number of files, -1 when there is no such folder. */
int        mk_ix_folder_add(mk_index *x, const char *path_utf8, int ocr);
int        mk_ix_folder_remove(mk_index *x, const char *path_utf8);
int        mk_ix_folders(const mk_index *x);
const mk_ix_folder *mk_ix_folder_at(const mk_index *x, int i);

void       mk_ix_sum(mk_index *x, mk_ix_sums *s);
void       mk_ix_last(mk_index *x, mk_ix_stamp *t);
/* Every file, in no order: fn returns nonzero to stop. The file is valid during the call only; the index must not be changed in it. */
void       mk_ix_each(mk_index *x, int (*fn)(void *user, const mk_ix_file *f), void *user);

/* ---- the search ----
 * The words of the query stand anywhere in the file, in any order; "a phrase" in quotation marks stands as it is. A word is found as Ctrl+F finds it: across line breaks, in any width and case. A word is also looked
 * for in the file's name. A number of seven digits or more is found with and without dashes, and a whole resident registration number by its fingerprint. */
typedef struct {
    mk_ix_file f;                                      /* a copy; f.path belongs to the hit, f.sig is NULL */
    int hits;                                          /* how often the words stand in the text */
    int page;                                          /* the page that has most of the words, the first of these; 0: only what is not on a page (title, bookmarks, field values), or the name */
    int aside;                                         /* it stands only in a comment, a bookmark, the title or the value of a field that shows something else: Ctrl+F does not find it */
    int n_pages, *pages;                               /* the pages with a hit, in order, at most MK_IX_PAGES of them listed (n_pages counts all); -7: page 7, but only in a comment on it */
    char *found;                                       /* the first hit on that page, as it stands there: what the document window has to look for */
    char *around; int from, to;                        /* one line around it; the bytes [from, to) of it are the hit */
} mk_ix_hit;
enum { MK_IX_PAGES = 200, MK_IX_TERMS = 16 };
/* fn gets each file that has all the words, in no order and on several threads, never two at a time; the hit is freed after the call (mk_ix_hit_take keeps it). It returns nonzero to stop. *abort (may be NULL) stops as
 * well. *unread: files whose text could not be read back. Failures: QUERY_EMPTY, QUERY_LONG, INTERNAL. */
typedef struct { int files, looked, hits, unread; double ms; } mk_ix_found;
mk_status  mk_ix_search(mk_index *x, const char *query_utf8, int (*fn)(void *user, mk_ix_hit *h), void *user, const volatile long *abort, mk_ix_found *sum);
void       mk_ix_hit_take(mk_ix_hit *to, mk_ix_hit *from);
void       mk_ix_hit_free(mk_ix_hit *h);

/* ---- the update ---- */
enum { MK_IX_WALK = 1, MK_IX_READ, MK_IX_PICTURES, MK_IX_TIDY };
typedef struct {
    int phase;                                         /* MK_IX_WALK ... ; 0: not begun or over */
    int found;                                         /* PDF files met so far */
    int todo, done;                                    /* files to read in this phase; through */
    int added, changed, moved, removed, failed;        /* so far */
    char now[300];                                     /* the file that was begun last */
} mk_ix_progress;
typedef struct {
    int jobs;                                          /* worker processes; 0: by the computer */
    int retry;                                         /* files that failed are read again even if they have not changed */
    const char *only;                                  /* this file alone (after Meok has saved it); NULL: everything */
    int page_ms, ocr_page_ms, start_ms;                /* limits; 0: 30 s, 180 s, 60 s */
    size_t memory;                                     /* of one worker; 0: by the computer */
    const volatile long *abort;
    void (*tell)(void *user, const mk_ix_progress *p); /* from several threads, never two at a time, at most some ten times a second and at each new phase */
    void *user;
} mk_ix_update_opts;
/* Brings the index up to date. It can be stopped at any point; what was read by then stays, and the next one goes on from there: MK_E_CANCELLED. */
mk_status  mk_ix_update(mk_index *x, const mk_ix_update_opts *o, mk_ix_progress *end);

/* ---- between the parts (mk_index.c) ---- */
typedef struct { unsigned char *p; size_t n, cap; int oom; } mk_ixbuf;
void       mk_ixbuf_put(mk_ixbuf *b, const void *p, size_t n);
void       mk_ixbuf_u8(mk_ixbuf *b, unsigned v);
void       mk_ixbuf_num(mk_ixbuf *b, unsigned long long v);                       /* 7 bits a byte, the lowest first */
void       mk_ixbuf_str(mk_ixbuf *b, const char *s);                              /* length and bytes */
typedef struct { const unsigned char *p, *e; int bad; } mk_ixrd;
unsigned           mk_ixrd_u8(mk_ixrd *r);
unsigned long long mk_ixrd_num(mk_ixrd *r);
const unsigned char *mk_ixrd_bytes(mk_ixrd *r, size_t n);
char      *mk_ixrd_str(mk_ixrd *r);                                               /* malloc'd; NULL when bad or out of memory */

/* The text of a file is a row of pieces: one for each page, more where a page has several readings, and one for what stands outside the pages (page 0). */
enum { MK_IXP_LOOSE = 1,                               /* read from a picture: searched by the loose rule, as Ctrl+F does */
       MK_IXP_PICTURE = 2,                             /* a reading of the pictures of the page */
       MK_IXP_OVER = 8,                                /* what lies over the page: the text shown in its form fields and text boxes */
       MK_IXP_COUNTED = 0x100,                         /* the worker's own: its numbers were counted with another piece */
       MK_IXP_ASIDE = 4 };                             /* not in the text of the page: comments (with their page), form fields, bookmarks, title (page 0) */
typedef struct { int page, flags, rrn, phone, names; int n_num; const unsigned char *num; const char *text; size_t n; } mk_ixpiece;      /* num: n_num fingerprints of 8 bytes */
enum { MK_IX_PRINT = 8, MK_IX_TEXT_VERSION = 1 };      /* the version goes up when a later Meok reads more, or otherwise, out of the same file: every file is then read again */
void       mk_ixpiece_put(mk_ixbuf *b, const mk_ixpiece *p);
int        mk_ixpiece_get(mk_ixrd *r, mk_ixpiece *p);                             /* 1, 0 at the end, -1 bad */
void       mk_ix_print_of(const mk_index *x, const char *d13, unsigned char out[MK_IX_PRINT]);      /* the fingerprint of a resident registration number */

/* The stream of a piece: code points with the tokens of mk_text.h, and in small letters. Returns the count, -1 out of memory; both arrays are grown as needed. */
typedef struct { uint32_t *cp, *lc; int n, cap; } mk_ixstream;
int        mk_ixstream_of(mk_ixstream *s, const char *text, size_t n);
void       mk_ixstream_free(mk_ixstream *s);

/* Marks: every pair of neighbouring characters of the text, spaces, line breaks, dashes and dots left out, sets one bit. A file without the bits of a word cannot hold the word. */
typedef struct { uint32_t *h; int n, cap, oom; } mk_ixmarks;
void       mk_ixmarks_text(mk_ixmarks *m, const uint32_t *lc, int n);
void       mk_ixmarks_print(mk_ixmarks *m, const unsigned char print[MK_IX_PRINT]);
unsigned char *mk_ixmarks_sig(const mk_ixmarks *m, unsigned *n);                  /* malloc'd; NULL when out of memory */
int        mk_ix_may_hold(const unsigned char *sig, unsigned n, const mk_ixmarks *m);
void       mk_ixmarks_free(mk_ixmarks *m);

/* Changing (the update). put: a file with its text (text NULL: none), in place of what was known under f->id or, with id 0, new; f->path and f->sig are taken over by the index. drop: the file is forgotten. move: another
 * path for the same file. flush: what was written so far is on the disk. tidy: see mk_index.c. Each 0, or -1 with mk_last_error. */
int        mk_ix_put(mk_index *x, mk_ix_file *f, const unsigned char *text, size_t n);
int        mk_ix_drop(mk_index *x, int id);
int        mk_ix_move(mk_index *x, int id, const char *path_utf8);
int        mk_ix_begin_put(mk_index *x);                                          /* an update begins ... */
int        mk_ix_stamp_put(mk_index *x, const mk_ix_stamp *t);                    /* ... and has ended, t NULL: before its end, but in order */
int        mk_ix_open_end(const mk_index *x);                                     /* the last one did neither: a power cut, a crash. Texts may be missing */
int        mk_ix_refresh(mk_index *x);                                            /* for one that is open for reading: what was written since. 1 something, 0 nothing, -1 */
int        mk_ix_folder_gone(mk_index *x, int i, int gone);
int        mk_ix_flush(mk_index *x);
int        mk_ix_tidy(mk_index *x);
/* Reading back: the unpacked text of a file, malloc'd, NULL when it cannot be read (*len 0) . h: a key of the thread's own (mk_ixos_key). */
unsigned char *mk_ix_text(mk_index *x, int id, void *key, size_t *len);
void      *mk_ix_key(const mk_index *x);                                          /* a new one for this thread; mk_ixos_key_free */
int        mk_ix_find(mk_index *x, const char *path_utf8);                        /* the id, 0: none */
int        mk_ix_copy(mk_index *x, int id, mk_ix_file *out);                      /* without the marks; free out->path */
int        mk_ix_ids(mk_index *x, int **ids);                                     /* malloc'd; the count, -1 out of memory */
void       mk_ix_lock(mk_index *x, int write);
void       mk_ix_unlock(mk_index *x, int write);
mk_ix_file *mk_ix_slot(mk_index *x, int id);                                      /* under the lock */
int        mk_ix_under(const char *path_utf8, const char *folder_utf8);           /* 1 when path lies in folder (or is it) */

/* ---- Windows (mk_index_os.c) ---- */
int        mk_ixos_random(void *p, size_t n);
void      *mk_ixos_key(const unsigned char key[32]);
void       mk_ixos_key_free(void *k);
int        mk_ixos_seal(void *k, const unsigned char nonce[12], const void *with, size_t nwith, const void *plain, size_t n, unsigned char *out, unsigned char tag[16]);
int        mk_ixos_unseal(void *k, const unsigned char nonce[12], const void *with, size_t nwith, const unsigned char *in, size_t n, unsigned char *out, const unsigned char tag[16]);
int        mk_ixos_hmac(const unsigned char key[32], const void *p, size_t n, unsigned char out[32]);
int        mk_ixos_protect(const void *p, size_t n, unsigned char **out, size_t *nout);      /* for this user on this computer (DPAPI) */
int        mk_ixos_unprotect(const void *p, size_t n, unsigned char **out, size_t *nout);
void      *mk_ixos_open(const char *path_utf8, int write, int alone, mk_oserr *e);            /* write: made when missing. alone: nobody else may have it open for writing */
int        mk_ixos_write_at(void *h, unsigned long long at, const void *p, size_t n);
int        mk_ixos_cut(void *h, unsigned long long size);
int        mk_ixos_flush(void *h);
void      *mk_ixos_lock_new(void);
void       mk_ixos_lock_free(void *l);
void       mk_ixos_lock(void *l, int write);
void       mk_ixos_unlock(void *l, int write);
unsigned long long mk_ixos_now(void);                                             /* FILETIME */
char      *mk_ixos_fold(const char *path_utf8);                                   /* the path in capitals, as Windows compares names; malloc'd */
int        mk_ixos_threads(int n, void (*fn)(void *user, int i), void *user);     /* runs fn(user, 0 .. n-1) on n threads and waits for all; 0, or how many could not be started */
int        mk_ixos_cpus(void);
unsigned long long mk_ixos_memory(void);                                          /* of the computer, bytes */
/* A folder and everything below it. HIDDEN: a hidden or system folder, or a link to another place, that is not entered. DENIED: a folder that could not be listed (to its end). fn returns nonzero to stop. */
enum { MK_IXW_FILE = 1, MK_IXW_HIDDEN, MK_IXW_DENIED };
typedef struct { const char *path; unsigned long long size, mtime; int away; } mk_ixos_entry;
int        mk_ixos_walk(const char *folder_utf8, const char *not_utf8, int (*fn)(void *user, int what, const mk_ixos_entry *e), void *user);
int        mk_ixos_look(const char *path_utf8, mk_ixos_entry *e);                 /* one file: 0, -1 it is not there */
/* A worker: this program once more, with a pipe to and from it, below normal priority, with a limit to its memory; it ends with this process at the latest. */
typedef struct mk_ixos_child mk_ixos_child;
mk_ixos_child *mk_ixos_child_new(size_t memory);
int        mk_ixos_child_send(mk_ixos_child *c, const void *p, size_t n);
int        mk_ixos_child_read(mk_ixos_child *c, void *p, size_t n);               /* exactly n bytes; -1 when it has ended */
void       mk_ixos_child_kill(mk_ixos_child *c);                                  /* from any thread; a read that waits comes back with -1 */
void       mk_ixos_child_free(mk_ixos_child *c);
int        mk_ixos_in(void *p, size_t n);                                         /* the worker's side: exactly n bytes of standard input */
int        mk_ixos_out(const void *p, size_t n);
void       mk_ixos_worker_begin(void);                                            /* no error boxes, binary pipes */

/* For the window, after it has saved a file: a second Meok without a window reads that file again (path NULL: whatever has changed) and ends. It waits its turn when another one works on the index. 0, or -1 when it
 * could not be started. */
int        mk_ixos_update_later(const char *dir_utf8, const char *path_utf8);

/* The worker process (mk_index_read.c): runs until its input ends. */
int        mk_ix_worker(void);
/* What the two sides say to each other. Request: u32 length of the path, u32 threads that read the pictures too (0: they are not read), u32 first page (1-based; 0: all of it, with what stands outside the pages), the path. Answers: u8 kind, u32 length, that many
 * bytes. */
enum { MK_IXA_OPEN = 'O',                              /* number of pages */
       MK_IXA_PAGE = 'B',                              /* a page is begun (1-based; 0: what stands outside the pages) */
       MK_IXA_PIECE = 'P',                             /* a piece as mk_ixpiece_put writes it, with the 13 digits of each number in place of its fingerprint */
       MK_IXA_END = 'E' };                             /* state (u8), reason, scans, read, bad */
enum { MK_IX_MAX_PIECE = 48 << 20 };                   /* a longer piece, or a longer answer of any kind, is not taken */

#endif /* MK_INDEX_H */
