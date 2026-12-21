/* mk_perm.c: design D4, honour the "no editing" permissions of a PDF (WP-2.9, carried C4).
 *
 * One check, in mk_run_op (mk_session.c), which every function that changes the document goes through (appendix B1): mk_perm_check(s, title)
 * looks the operation up in the table below, finds the PDF permission it needs (PDF 1.7 table 22, MuPDF's PDF_PERM_*) and refuses with
 * MK_E_PERMISSION, code EDIT_NOT_PERMITTED, before anything is touched. A command cannot forget it, and a new operation that is not in the
 * table needs "modify" (fail closed).
 *
 *   operation (title of mk_run_op)                                                       needs     PDF 1.7 table 22
 *   annot.add.markup  annot.add.note  annot.add.rect  annot.add.text  annot.add.image
 *   annot.set  annot.delete                                                               annotate  bit 6
 *   stamp.apply  stamp.remove (watermark, header, footer, page numbers, Bates)
 *   text.replace  redact  sanitize  flatten  compress.images  properties.set            modify    bit 4
 *   pages.apply (reorder, delete, rotate, insert, blank, merge, extract, split)           assemble  bit 11 (revision 2: modify, bit 4)
 *   anything else                                                                         modify    bit 4
 *
 * The owner password lifts every refusal (MuPDF: the session is authenticated as owner, pdf_has_permission is then always true). A document without
 * encryption has no permissions. mk_save keeps the encryption dictionary as it was (PDF_ENCRYPT_KEEP), so the saved file has the same owner
 * password and the same permissions; only encrypt and decrypt change them, and mk_save asks for the owner password there (OWNER_PASSWORD_REQUIRED).
 *
 * The setting "HonorPermissions" (window only): mk_set_honour_permissions(0) makes the check pass for every session of the process. The CLI
 * never calls it, so the command line always honours the flags (decision 0014).
 *
 * mk_authenticate unlocks a session that is already open (the window asks for the owner password at the first change). */
#include <stdio.h>
#include <string.h>

#include "mk_priv.h"

static volatile int g_ignore;                         /* 1: the window was told to ignore editing restrictions (HonorPermissions = 0) */

void mk_set_honour_permissions(int honour) { g_ignore = honour ? 0 : 1; }
int  mk_honour_permissions(void) { return !g_ignore; }

static const struct { const char *op; int need; } k_ops[] = {
    { "annot.add.markup", MK_PERM_ANNOTATE }, { "annot.add.note", MK_PERM_ANNOTATE }, { "annot.add.rect", MK_PERM_ANNOTATE },
    { "annot.add.text", MK_PERM_ANNOTATE },   { "annot.add.image", MK_PERM_ANNOTATE }, { "annot.set", MK_PERM_ANNOTATE },
    { "annot.delete", MK_PERM_ANNOTATE },
    { "stamp.apply", MK_PERM_MODIFY },        { "stamp.remove", MK_PERM_MODIFY },     { "text.replace", MK_PERM_MODIFY },
    { "redact", MK_PERM_MODIFY },             { "sanitize", MK_PERM_MODIFY },         { "flatten", MK_PERM_MODIFY },
    { "compress.images", MK_PERM_MODIFY },    { "properties.set", MK_PERM_MODIFY },
    { "pages.apply", MK_PERM_ASSEMBLE },
};

int mk_perm_need(const char *op)
{
    size_t i;
    for (i = 0; op && i < sizeof k_ops / sizeof k_ops[0]; i++) if (strcmp(k_ops[i].op, op) == 0) return k_ops[i].need;
    return MK_PERM_MODIFY;
}

/* Is the permission bit `bit` (MK_PERM_MODIFY, _ANNOTATE or _ASSEMBLE) granted to this session? Fails closed: a document that cannot be asked is refused (WP-2.9 follow-up);
 * the test switch --test-perm-throw makes the question throw, so that this branch can be tested. */
static int bit_allowed_in(fz_context *ctx, pdf_document *pdf, int bit)
{
    int ok = 0;
    fz_try(ctx) {
        if (g_mk_test_hooks.perm_throw) fz_throw(ctx, FZ_ERROR_GENERIC, "test: the permission question failed");
        if (bit == MK_PERM_ASSEMBLE && pdf_crypt_revision(ctx, pdf->crypt) <= 2) bit = MK_PERM_MODIFY;   /* revision 2 has no assemble bit: insert, delete and rotate belong to "modify" */
        ok = pdf_has_permission(ctx, pdf, bit == MK_PERM_ANNOTATE ? FZ_PERMISSION_ANNOTATE : bit == MK_PERM_ASSEMBLE ? FZ_PERMISSION_ASSEMBLE : bit == MK_PERM_COPY ? FZ_PERMISSION_COPY : FZ_PERMISSION_EDIT);
    }
    fz_catch(ctx) ok = 0;
    return ok;
}

static int bit_allowed(mk_session *s, int bit) { return bit_allowed_in(s->ctx, s->pdf, bit); }

mk_status mk_perm_check(mk_session *s, const char *op)
{
    if (!s || g_ignore || !s->encrypted || (s->auth & 4)) return MK_OK;
    if (bit_allowed(s, mk_perm_need(op))) return MK_OK;
    return mk_fail(s, MK_E_PERMISSION, "EDIT_NOT_PERMITTED", "Editing is restricted. Enter the owner password.");        /* design 6.9 */
}

/* Which of modify, annotate and assemble this session lacks (0: none, or the owner, or not encrypted). The window asks for the owner password only when the command needs a bit that is missing. */
int mk_denied_permissions(mk_session *s)
{
    int d = 0;
    if (!s || !s->encrypted || (s->auth & 4)) return 0;
    if (!bit_allowed(s, MK_PERM_MODIFY)) d |= MK_PERM_MODIFY;
    if (!bit_allowed(s, MK_PERM_ANNOTATE)) d |= MK_PERM_ANNOTATE;
    if (!bit_allowed(s, MK_PERM_ASSEMBLE)) d |= MK_PERM_ASSEMBLE;
    return d;
}

int mk_editing_restricted(mk_session *s) { return mk_denied_permissions(s) != 0; }

/* WP-2.9 follow-up (C85): a file whose pages are put into another document (merge, insert, interleave, the window's "add a PDF") is refused unless it was opened with its owner password
 * when its permissions forbid copying (bit 5) or assembling (bit 11; revision 2: bit 4). `src` is the attached document, not the session. SOURCE_RESTRICTED, design 6.9 style: cause, then fix. */
mk_status mk_perm_check_source(mk_session *s, pdf_document *src)
{
    fz_context *ctx = s->ctx;
    int enc = 0;
    if (g_ignore) return MK_OK;
    fz_try(ctx) enc = src->crypt != NULL;
    fz_catch(ctx) enc = 1;
    if (!enc) return MK_OK;
    if (bit_allowed_in(ctx, src, MK_PERM_COPY) && bit_allowed_in(ctx, src, MK_PERM_ASSEMBLE)) return MK_OK;
    return mk_fail(s, MK_E_PERMISSION, "SOURCE_RESTRICTED", "This file restricts editing, so its pages cannot be put into another document. Lift the restriction with the owner password (decrypt), then add it.");
}

int mk_is_owner(mk_session *s) { return s && s->encrypted && (s->auth & 4) != 0; }

const char *mk_session_password(mk_session *s) { return s ? s->password : ""; }

/* The owner password, in a session that is open. A wrong password must leave the document as it was: MuPDF derives the file key while it
 * tries a password and a failed try leaves a wrong key behind (pdf_authenticate_password), so the password the session was opened with is
 * authenticated again. A password that only opens the document as a user is not the owner password. */
mk_status mk_authenticate(mk_session *s, const char *password)
{
    fz_context *ctx;
    int a = 0;
    if (!s || !password) return MK_E_ARG;
    if (!s->encrypted || ((s->auth & 4) && strcmp(password, s->password) == 0)) return MK_OK;      /* nothing to unlock, or it is the password already held */
    if (!password[0]) return mk_fail(s, MK_E_PASSWORD, "PASSWORD_WRONG", "Wrong password.");
    ctx = s->ctx;
    fz_try(ctx) a = pdf_authenticate_password(ctx, s->pdf, password);
    fz_catch(ctx) a = 0;
    if (a & 4) {
        s->auth = a;
        snprintf(s->password, sizeof s->password, "%s", password);
        return MK_OK;
    }
    fz_try(ctx) pdf_authenticate_password(ctx, s->pdf, s->password);     /* put the keys back */
    fz_catch(ctx) { }
    return mk_fail(s, MK_E_PASSWORD, "PASSWORD_WRONG", "Wrong password.");
}
