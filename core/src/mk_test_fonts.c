/* mk_test_fonts.c: in-process tests of the system-font loader (suite "fonts", WP-1.2).
 * The name and table parsing runs on fonts built in memory, so it does not depend on this PC. Tests that need Windows fonts
 * (malgun.ttf, gulim.ttc, batang.ttc) fail, not skip, when the font is missing: a PC without them is the situation the
 * loader exists to report. Nothing is written to disk. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_priv.h"

/* ---------------------------------------------------------------- an sfnt built in memory */

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static void put32(unsigned char *p, unsigned v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFF); }

/* One face at absolute offset base: tables name, OS/2, head after a 3-entry directory. en is ASCII, ko is UTF-16BE (nko units). */
static size_t build_face(unsigned char *f, size_t base, const char *en, const unsigned short *ko, int nko, int weight, int italic, unsigned fstype)
{
    size_t dir = base, nt = base + 12 + 3 * 16, os2, head, end, i, s0;
    int nen = (int)strlen(en);
    size_t strings = 6 + 12 * 2;                                  /* name table: header, two records, then the strings */
    size_t nlen = strings + (size_t)nen * 2 + (size_t)nko * 2;
    os2 = nt + nlen;
    head = os2 + 96;
    end = head + 54;
    memset(f + base, 0, end - base);
    put32(f + dir, 0x00010000u); put16(f + dir + 4, 3);
    put32(f + dir + 12, 0x6E616D65u); put32(f + dir + 20, (unsigned)nt); put32(f + dir + 24, (unsigned)nlen);        /* name */
    put32(f + dir + 28, 0x4F532F32u); put32(f + dir + 36, (unsigned)os2); put32(f + dir + 40, 96);                  /* OS/2 */
    put32(f + dir + 44, 0x68656164u); put32(f + dir + 52, (unsigned)head); put32(f + dir + 56, 54);                 /* head */
    put16(f + nt + 2, 2); put16(f + nt + 4, (unsigned)strings);
    s0 = 0;
    put16(f + nt + 6, 3); put16(f + nt + 8, 1); put16(f + nt + 10, 0x409); put16(f + nt + 12, 1); put16(f + nt + 14, (unsigned)nen * 2); put16(f + nt + 16, (unsigned)s0);
    for (i = 0; i < (size_t)nen; i++) put16(f + nt + strings + s0 + i * 2, (unsigned char)en[i]);
    s0 += (size_t)nen * 2;
    put16(f + nt + 18, 3); put16(f + nt + 20, 1); put16(f + nt + 22, 0x412); put16(f + nt + 24, 1); put16(f + nt + 26, (unsigned)nko * 2); put16(f + nt + 28, (unsigned)s0);
    for (i = 0; i < (size_t)nko; i++) put16(f + nt + strings + s0 + i * 2, ko[i]);
    put16(f + os2 + 4, (unsigned)weight); put16(f + os2 + 8, fstype); put16(f + os2 + 62, italic ? 1u : 0u); put32(f + os2 + 78, 1u << 19);
    return end;
}

static void t_key(mk_test *t)
{
    char k[MK_FONT_KEY_MAX];
    mk_font_key("ABCDEF+Dotum", k, sizeof k);                 MK_CHECK_STR(t, k, "dotum");                       /* subset prefix */
    mk_font_key("Arial-BoldMT", k, sizeof k);                 MK_CHECK_STR(t, k, "arial");                       /* style words and MT */
    mk_font_key("TimesNewRomanPS-BoldItalicMT", k, sizeof k); MK_CHECK_STR(t, k, "timesnewroman");
    mk_font_key("Malgun Gothic Bold", k, sizeof k);           MK_CHECK_STR(t, k, "malgungothic");
    mk_font_key("\xeb\xa7\x91\xec\x9d\x80 \xea\xb3\xa0\xeb\x94\x95", k, sizeof k);  MK_CHECK_STR(t, k, "\xeb\xa7\x91\xec\x9d\x80\xea\xb3\xa0\xeb\x94\x95");   /* 맑은 고딕 */
    mk_font_key("HYSMyeongJo-Medium", k, sizeof k);           MK_CHECK_STR(t, k, "hysmyeongjo");
    mk_font_key("Segoe UI, Light", k, sizeof k);              MK_CHECK_STR(t, k, "segoeui");
    mk_font_key("Bold", k, sizeof k);                         MK_CHECK_STR(t, k, "bold");                        /* never reduced to nothing */
    mk_font_key("abcdef+Dotum", k, sizeof k);                 MK_CHECK_STR(t, k, "abcdef+dotum");                /* a lower-case prefix is not a subset tag */
}

static void t_sfnt(mk_test *t)
{
    static const unsigned short ko[] = { 0xD14C, 0xC2A4, 0xD2B8 };            /* 테스트 */
    unsigned char *buf = (unsigned char *)calloc(1, 4096);
    mk_fontface f[4];
    size_t end0, end1;
    int n;
    if (!buf) { MK_CHECK(t, 0); return; }
    end0 = build_face(buf, 0, "Test Font", ko, 3, 700, 1, 8);
    n = mk_fonts_sfnt_scan(buf, end0, f, 4);
    MK_CHECK_INT(t, n, 1);
    if (n == 1) {
        MK_CHECK_INT(t, f[0].nkeys, 2);
        MK_CHECK_STR(t, f[0].keys[0], "testfont");
        MK_CHECK_STR(t, f[0].keys[1], "\xed\x85\x8c\xec\x8a\xa4\xed\x8a\xb8");     /* 테스트: both names reach the same face */
        MK_CHECK_STR(t, f[0].family, "Test Font");
        MK_CHECK_INT(t, f[0].weight, 700);
        MK_CHECK_INT(t, f[0].italic, 1);
        MK_CHECK_INT(t, f[0].fstype, 8);
        MK_CHECK(t, (f[0].codepages & (1u << 19)) != 0);
    }
    /* a collection: header, two faces; the table offsets are absolute, as in a real .ttc */
    memset(buf, 0, 4096);
    memcpy(buf, "ttcf", 4); put32(buf + 4, 0x00010000u); put32(buf + 8, 2); put32(buf + 12, 20); put32(buf + 16, 1000);
    end0 = build_face(buf, 20, "Alpha", ko, 3, 400, 0, 0);
    end1 = build_face(buf, 1000, "Beta", ko, 3, 700, 0, 0);
    MK_CHECK(t, end0 < 1000 && end1 < 4096);
    n = mk_fonts_sfnt_scan(buf, end1, f, 4);
    MK_CHECK_INT(t, n, 2);
    if (n == 2) {
        MK_CHECK_INT(t, f[0].face, 0); MK_CHECK_STR(t, f[0].keys[0], "alpha");
        MK_CHECK_INT(t, f[1].face, 1); MK_CHECK_STR(t, f[1].keys[0], "beta");
    }
    /* damage: a table that points outside the file, a truncated file, noise */
    put32(buf + 1000 + 12 + 8, 0x7FFFFFFFu);
    n = mk_fonts_sfnt_scan(buf, end1, f, 4);
    MK_CHECK_INT(t, n, 1);                                                      /* the broken face is dropped, the other stays */
    MK_CHECK_INT(t, mk_fonts_sfnt_scan(buf, 11, f, 4), 0);
    memset(buf, 0xA5, 4096);
    MK_CHECK_INT(t, mk_fonts_sfnt_scan(buf, 4096, f, 4), 0);
    free(buf);
}

/* ---------------------------------------------------------------- real Windows fonts */

static int font_path(const char *file, char *out, size_t cap)
{
    char sys[512], user[8];
    mk_os_font_dirs(sys, sizeof sys, user, sizeof user);
    if (!sys[0]) return 0;
    snprintf(out, cap, "%s\\%s", sys, file);
    return 1;
}

static void t_map_cache(mk_test *t)
{
    char path[1100], upper[1100];
    size_t n1 = 0, n2 = 0, n3 = 0, i;
    const unsigned char *a, *b, *c;
    MK_CHECK(t, font_path("malgun.ttf", path, sizeof path));
    a = mk_fonts_map(path, &n1);
    MK_CHECK(t, a != NULL && n1 > 1000000);                                     /* the file is mapped, not read: n1 is its size */
    b = mk_fonts_map(path, &n2);
    MK_CHECK(t, a == b && n1 == n2);                                            /* once per process */
    snprintf(upper, sizeof upper, "%s", path);
    for (i = 0; upper[i]; i++) if (upper[i] >= 'a' && upper[i] <= 'z') upper[i] = (char)(upper[i] - 32);
    c = mk_fonts_map(upper, &n3);
    MK_CHECK(t, c == a);                                                        /* Windows paths compare without case */
    MK_CHECK(t, mk_fonts_map("C:\\no\\such\\font.ttf", &n3) == NULL);
    if (a) { char who[1100]; size_t fl = 0; MK_CHECK(t, mk_fonts_owner(a + 100, who, sizeof who, &fl) && fl == n1); }
    MK_CHECK(t, a && a[0] == 0 && a[1] == 1 && a[2] == 0 && a[3] == 0);         /* TrueType 1.0 header read through the mapping */
}

static void t_ttc_faces(mk_test *t)
{
    static const struct { const char *file; int n; const char *fam[4]; } c[] = {
        { "gulim.ttc", 4, { "Gulim", "GulimChe", "Dotum", "DotumChe" } },
        { "batang.ttc", 4, { "Batang", "BatangChe", "Gungsuh", "GungsuhChe" } } };
    size_t k;
    for (k = 0; k < sizeof c / sizeof c[0]; k++) {
        char path[1100];
        size_t len = 0;
        const unsigned char *d;
        mk_fontface f[8];
        int n, i;
        MK_CHECK(t, font_path(c[k].file, path, sizeof path));
        d = mk_fonts_map(path, &len);
        MK_CHECK(t, d != NULL);
        if (!d) continue;
        n = mk_fonts_sfnt_scan(d, len, f, 8);
        MK_CHECK_INT(t, n, c[k].n);
        for (i = 0; i < n && i < c[k].n; i++) {
            MK_CHECK_INT(t, f[i].face, i);
            MK_CHECK_STR(t, f[i].family, c[k].fam[i]);
            MK_CHECK_INT(t, f[i].fstype, 8);                                   /* editable embedding (design 5.1) */
        }
    }
}

static const mk_jv *jget(const mk_jv *v, const char *k) { return mk_jv_get(v, k); }

/* design 5.1 "Loading without private memory": the measurement is taken by the same code the `fonts --probe-font` diagnostic runs. */
static void t_private_bytes(mk_test *t)
{
    static const char *const files[] = { "malgun.ttf", "batang.ttc" };
    size_t k;
    for (k = 0; k < 2; k++) {
        mk_json_out j;
        char err[200] = "", e2[120];
        mk_jv *doc;
        const mk_jv *pb;
        double size, mapped, control;
        mk_json_init(&j);
        MK_CHECK_INT(t, mk_fonts_probe_mapped(files[k], 0, &j, err, sizeof err), 0);
        MK_CHECK(t, mk_json_complete(&j));
        doc = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), e2, sizeof e2);
        MK_CHECK(t, doc != NULL);
        if (doc) {
            pb = jget(doc, "private_bytes");
            size = mk_jv_num(jget(doc, "file_bytes"));
            mapped = mk_jv_num(jget(doc, "private_growth_mapped"));
            control = mk_jv_num(jget(doc, "private_growth_control"));
            MK_CHECK(t, size > 10e6);                                           /* a big font: 13 to 16 MB on this PC */
            MK_CHECK(t, mk_jv_bool(jget(doc, "mapped_once")));
            MK_CHECK(t, mk_jv_num(jget(pb, "after_touching_every_page")) > 0);
            MK_CHECK(t, mapped < size * 0.05);                                  /* mapping, a FreeType face, a glyph and reading every page */
            MK_CHECK(t, control > size * 0.9);                                  /* the control copy does grow private bytes: the probe can see it */
            if (!mk_jv_bool(jget(doc, "already_mapped_before_probe")))          /* an earlier command of this process mapped it: its pages may be resident already */
                MK_CHECK(t, mk_jv_num(jget(jget(doc, "working_set_bytes"), "after_touching_every_page")) >
                            mk_jv_num(jget(jget(doc, "working_set_bytes"), "before")) + size * 0.5);   /* the pages were really touched */
            else MK_CHECK(t, mk_jv_num(jget(doc, "page_checksum")) > 0);         /* still read every page (the checksum covers them all) */
            mk_jv_free(doc);
        }
        mk_json_free(&j);
    }
}

/* ---------------------------------------------------------------- resolution */

static void t_resolve(mk_test *t)
{
    mk_fontsel a, b;
    /* a Korean and an English name for the same family reach the same face, through the fast table and through the index */
    MK_CHECK(t, mk_fonts_resolve("\xeb\xa7\x91\xec\x9d\x80 \xea\xb3\xa0\xeb\x94\x95", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &a));
    MK_CHECK(t, mk_fonts_resolve("Malgun Gothic", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &b));
    MK_CHECK_STR(t, a.file, "malgun.ttf"); MK_CHECK_STR(t, a.step, "fast");
    MK_CHECK_STR(t, a.path, b.path);
    MK_CHECK(t, mk_fonts_resolve("\xeb\xa7\x91\xec\x9d\x80 \xea\xb3\xa0\xeb\x94\x95", 0, 0, FZ_ADOBE_KOREA, 0, 0, 1, &a));
    MK_CHECK(t, mk_fonts_resolve("Malgun Gothic", 0, 0, FZ_ADOBE_KOREA, 0, 0, 1, &b));
    MK_CHECK_STR(t, a.step, "index"); MK_CHECK_STR(t, b.step, "index");
    MK_CHECK_STR(t, a.file, "malgun.ttf"); MK_CHECK_STR(t, b.file, "malgun.ttf");
    MK_CHECK_STR(t, a.family, "Malgun Gothic");
    MK_CHECK_INT(t, a.fstype, 8);
    /* styles: the bold file, and no synthetic substitute when exact metrics are needed */
    MK_CHECK(t, mk_fonts_resolve("Malgun Gothic Bold", 1, 0, -1, 0, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "malgunbd.ttf");
    MK_CHECK(t, mk_fonts_resolve("Malgun Gothic", 0, 1, -1, 0, 0, 0, &a));          /* no italic exists: the regular face, MuPDF slants it */
    MK_CHECK_STR(t, a.file, "malgun.ttf");
    MK_CHECK(t, !mk_fonts_resolve("Malgun Gothic", 0, 1, -1, 0, 1, 0, &a));         /* exact metrics: stop, MuPDF uses its own substitute */
    /* Latin: the index finds Arial and its bold; the standard 14 names are left to MuPDF without a scan */
    MK_CHECK(t, mk_fonts_resolve("ArialMT", 0, 0, -1, 0, 0, 0, &a)); MK_CHECK_STR(t, a.file, "arial.ttf");
    MK_CHECK(t, mk_fonts_resolve("Arial-BoldMT", 1, 0, -1, 0, 0, 0, &a)); MK_CHECK_STR(t, a.file, "arialbd.ttf");
    MK_CHECK(t, !mk_fonts_resolve("Helvetica", 0, 0, -1, 0, 1, 0, &a));
    MK_CHECK(t, !mk_fonts_resolve("Times-Roman", 0, 0, -1, 0, 1, 0, &a));
    MK_CHECK(t, !mk_fonts_resolve("NoSuchFontAnywhere", 0, 0, -1, 0, 0, 0, &a));
    /* TTC faces by name, and the aliases of design 5.1 */
    MK_CHECK(t, mk_fonts_resolve("Dotum", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "gulim.ttc"); MK_CHECK_INT(t, a.face, 2);
    MK_CHECK(t, mk_fonts_resolve("ABCDEF+Gungsuh", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "batang.ttc"); MK_CHECK_INT(t, a.face, 2);
    MK_CHECK(t, mk_fonts_resolve("HYSMyeongJo-Medium", 0, 0, FZ_ADOBE_KOREA, 1, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "batang.ttc"); MK_CHECK_INT(t, a.face, 0); MK_CHECK_STR(t, a.step, "alias");
    MK_CHECK(t, mk_fonts_resolve("HYGoThic-Medium", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "malgun.ttf"); MK_CHECK_STR(t, a.step, "alias");
    /* by ordering, when the name says nothing; the file must be one of the pair or malgun.ttf, and must exist */
    MK_CHECK(t, mk_fonts_resolve("UnknownFont", 0, 0, FZ_ADOBE_KOREA, 1, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "batang.ttc"); MK_CHECK_STR(t, a.step, "ordering");
    MK_CHECK(t, mk_fonts_resolve("UnknownFont", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "malgun.ttf");
    MK_CHECK(t, mk_fonts_resolve("UnknownFont", 1, 0, FZ_ADOBE_KOREA, 0, 0, 0, &a));
    MK_CHECK_STR(t, a.file, "malgunbd.ttf");
    MK_CHECK(t, mk_fonts_resolve("UnknownFont", 0, 0, FZ_ADOBE_JAPAN, 0, 0, 0, &a));
    MK_CHECK(t, strcmp(a.file, "msgothic.ttc") == 0 || strcmp(a.file, "msmincho.ttc") == 0 || strcmp(a.file, "malgun.ttf") == 0);
    MK_CHECK(t, mk_fonts_resolve("UnknownFont", 0, 0, FZ_ADOBE_GB, 0, 0, 0, &a));
    MK_CHECK(t, mk_fonts_map(a.path, NULL) != NULL);
    MK_CHECK(t, mk_fonts_resolve("UnknownFont", 0, 0, FZ_ADOBE_CNS, 1, 0, 0, &a));
    MK_CHECK(t, mk_fonts_map(a.path, NULL) != NULL);
    /* a CJK request is never served by a font that does not cover the script, even when the name matches */
    MK_CHECK(t, mk_fonts_resolve("Arial", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &a));
    MK_CHECK_STR(t, a.step, "ordering");
}

/* ---------------------------------------------------------------- a PDF with non-embedded Korean text, built in memory */

/* objs[i] is the body of object i + 1 (everything between "obj" and "endobj"). */
static size_t build_doc(char *buf, size_t cap, const char *const *objs, int n)
{
    size_t len = 0, xref;
    size_t off[16];
    int i;
    len += (size_t)snprintf(buf + len, cap - len, "%%PDF-1.7\n");
    for (i = 0; i < n; i++) {
        off[i] = len;
        len += (size_t)snprintf(buf + len, cap - len, "%d 0 obj\n%s\nendobj\n", i + 1, objs[i]);
    }
    xref = len;
    len += (size_t)snprintf(buf + len, cap - len, "xref\n0 %d\n0000000000 65535 f \n", n + 1);
    for (i = 0; i < n; i++) len += (size_t)snprintf(buf + len, cap - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(buf + len, cap - len, "trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%lu\n%%%%EOF\n", n + 1, (unsigned long)xref);
    return len;
}

/* 홍길동 주민등록번호 as UTF-16BE; the font is Dotum, Adobe-Korea1, not embedded, exactly as in corpus k-noembed.pdf. */
static mk_session *open_korean(mk_test *t, int loader_off)
{
    static const char *const objs[] = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 100] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
        "<< /Length 42 >>\nstream\nBT /F1 24 Tf 20 40 Td <D64DAE38B3D9> Tj ET\nendstream",
        "<< /Type /Font /Subtype /Type0 /BaseFont /Dotum /Encoding /UniKS-UTF16-H /DescendantFonts [6 0 R] >>",
        ("<< /Type /Font /Subtype /CIDFontType0 /BaseFont /Dotum /CIDSystemInfo << /Registry (Adobe) /Ordering (Korea1) /Supplement 2 >> "
         "/FontDescriptor 7 0 R /DW 1000 >>"),
        "<< /Type /FontDescriptor /FontName /Dotum /Flags 4 /FontBBox [-200 -200 1200 1200] /ItalicAngle 0 /Ascent 1000 /Descent -200 /StemV 80 >>",
    };
    char pdf[4096];
    size_t n = build_doc(pdf, sizeof pdf, objs, 7);
    mk_session *s = NULL;
    mk_status st;
    mk_fonts_test_no_loader(loader_off);                 /* the contexts are made inside mk_open: the switch is read there */
    st = mk_open_memory(pdf, n, NULL, NULL, &s);
    mk_fonts_test_no_loader(0);
    MK_CHECK_INT(t, st, MK_OK);
    return s;
}

static int search(mk_session *s, const char *needle)
{
    int marks[16], n = 0;
    fz_quad q[16];
    fz_page *pg = NULL;
    fz_var(pg);
    fz_try(s->ctx) { pg = fz_load_page(s->ctx, s->doc, 0); n = fz_search_page(s->ctx, pg, needle, marks, q, 16); }
    fz_always(s->ctx) fz_drop_page(s->ctx, pg);
    fz_catch(s->ctx) n = -1;
    return n;
}

static void t_unavailable(mk_test *t)
{
    static const char *const name = "\xed\x99\x8d\xea\xb8\xb8\xeb\x8f\x99";             /* 홍길동 */
    mk_session *on = open_korean(t, 0), *off = open_korean(t, 1);
    if (!on || !off) { mk_close(on); mk_close(off); return; }
    /* loader working: the text is found and nothing is recorded */
    MK_CHECK_INT(t, search(on, name), 1);
    MK_CHECK_INT(t, mk_fonts_unavailable(on), 0);
    MK_CHECK_INT(t, mk_fonts_require(on), MK_OK);
    MK_CHECK_INT(t, on->diag.fonts.disabled, 0);
    MK_CHECK(t, on->diag.fonts.cjk_requests >= 1);
    /* loader switched off (design 5.1 run A): MuPDF finds nothing, and the failure is recorded, not hidden */
    MK_CHECK_INT(t, search(off, name), 0);
    MK_CHECK(t, mk_fonts_unavailable(off) >= 1);
    MK_CHECK_INT(t, mk_fonts_require(off), MK_E_UNSUPPORTED);
    MK_CHECK(t, strncmp(mk_last_error(off), "FONT_LOADER_UNAVAILABLE: System fonts could not be loaded. Operation stopped.", 76) == 0);
    MK_CHECK(t, mk_error_text_ko("FONT_LOADER_UNAVAILABLE") != NULL);
    MK_CHECK_INT(t, off->diag.fonts.disabled, 1);
    /* the switch is read when a context is made, so clearing it later changes nothing for the session that has one */
    MK_CHECK_INT(t, search(off, name), 0);
    /* and a second session is not tainted by the first */
    MK_CHECK_INT(t, mk_fonts_unavailable(on), 0);
    mk_close(on);
    mk_close(off);
}

/* The real failure, without the switch: no font file for Korean exists in the folders the loader looks in. */
static void t_no_font_files(mk_test *t)
{
    static const char *const name = "\xed\x99\x8d\xea\xb8\xb8\xeb\x8f\x99";             /* 홍길동 */
    char dir[600];
    mk_oserr e;
    mk_fontsel sel;
    mk_session *s;
    snprintf(dir, sizeof dir, "%s\\meok-nofonts-%u", mk_os_temp_dir(), mk_os_pid());
    MK_CHECK_INT(t, mk_os_make_dirs(dir, &e), 0);
    mk_fonts_test_dirs(dir, dir);
    MK_CHECK(t, !mk_fonts_resolve("Dotum", 0, 0, FZ_ADOBE_KOREA, 0, 0, 0, &sel));      /* nothing by name, nothing by ordering */
    s = open_korean(t, 0);
    if (s) {
        MK_CHECK_INT(t, search(s, name), 0);                                           /* MuPDF finds nothing, as in run A ... */
        MK_CHECK(t, mk_fonts_unavailable(s) >= 1);                                     /* ... and the loader says why */
        MK_CHECK_INT(t, mk_fonts_require(s), MK_E_UNSUPPORTED);
        MK_CHECK(t, strstr(mk_last_error(s), "no installed font serves Korea1 text (looked for malgun.ttf, batang.ttc)") != NULL);
        MK_CHECK_INT(t, s->diag.fonts.disabled, 0);                                    /* not the test switch: the loader ran and found no file */
        mk_close(s);
    }
    mk_fonts_test_dirs(NULL, NULL);                                                    /* the real folders again */
    mk_os_rmdir(dir);
    s = open_korean(t, 0);
    if (s) {
        MK_CHECK_INT(t, search(s, name), 1);
        MK_CHECK_INT(t, mk_fonts_unavailable(s), 0);
        mk_close(s);
    }
}

static void t_report(mk_test *t)
{
    int pass;
    for (pass = 0; pass < 2; pass++) {
        mk_session *s = open_korean(t, pass);
        mk_json_out j;
        mk_jv *doc;
        char e[100];
        const mk_jv *fonts, *f0, *sub;
        if (!s) return;
        mk_json_init(&j);
        MK_CHECK_INT(t, mk_fonts_report(s, &j), MK_OK);
        MK_CHECK(t, mk_json_complete(&j));
        doc = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), e, sizeof e);
        MK_CHECK(t, doc != NULL);
        if (doc) {
            fonts = jget(doc, "fonts");
            MK_CHECK_INT(t, (long long)mk_jv_size(fonts), 1);
            f0 = mk_jv_at(fonts, 0);
            MK_CHECK_STR(t, mk_jv_str(jget(f0, "name")), "Dotum");
            MK_CHECK_STR(t, mk_jv_str(jget(f0, "type")), "Type0");
            MK_CHECK(t, !mk_jv_bool(jget(f0, "embedded")));
            MK_CHECK_INT(t, (long long)mk_jv_size(jget(f0, "pages")), 1);
            MK_CHECK_STR(t, mk_jv_str(mk_jv_at(jget(doc, "non_embedded"), 0)), "Dotum");
            sub = jget(f0, "substitute");
            if (pass == 0) {                                                  /* Dotum is face 2 of gulim.ttc */
                MK_CHECK_STR(t, mk_jv_str(jget(sub, "kind")), "system");
                MK_CHECK_STR(t, mk_jv_str(jget(sub, "file")), "gulim.ttc");
                MK_CHECK_INT(t, (long long)mk_jv_num(jget(sub, "face")), 2);
                MK_CHECK_STR(t, mk_jv_str(jget(sub, "family")), "Dotum");
                MK_CHECK_INT(t, mk_fonts_unavailable(s), 0);
            } else {
                MK_CHECK_STR(t, mk_jv_str(jget(sub, "kind")), "missing");
                MK_CHECK_INT(t, (long long)mk_jv_num(jget(jget(doc, "summary"), "substitute_missing")), 1);
                MK_CHECK(t, mk_fonts_unavailable(s) >= 1);
            }
            mk_jv_free(doc);
        }
        mk_json_free(&j);
        mk_close(s);
    }
}

/* Non-embedded Latin fonts through MuPDF's own path (pdf_load_substitute_font): load_sys serves Arial and Arial Bold from the
 * Windows folder with the right style; Times New Roman likewise; Helvetica (a standard 14 name) stays with MuPDF's built-in font. */
static void t_report_latin(mk_test *t)
{
    static const char *const objs[] = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 100] /Resources << /Font << /A 5 0 R /B 6 0 R /T 7 0 R /H 8 0 R >> >> /Contents 4 0 R >>",
        "<< /Length 34 >>\nstream\nBT /A 12 Tf 20 40 Td (Arial) Tj ET\nendstream",
        "<< /Type /Font /Subtype /TrueType /BaseFont /ArialMT /FirstChar 32 /LastChar 32 /Widths [278] /Encoding /WinAnsiEncoding /FontDescriptor 9 0 R >>",
        "<< /Type /Font /Subtype /TrueType /BaseFont /Arial-BoldMT /FirstChar 32 /LastChar 32 /Widths [278] /Encoding /WinAnsiEncoding /FontDescriptor 10 0 R >>",
        "<< /Type /Font /Subtype /TrueType /BaseFont /TimesNewRomanPSMT /FirstChar 32 /LastChar 32 /Widths [250] /Encoding /WinAnsiEncoding /FontDescriptor 11 0 R >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
        "<< /Type /FontDescriptor /FontName /ArialMT /Flags 32 /FontBBox [-665 -325 2000 1006] /ItalicAngle 0 /Ascent 905 /Descent -210 /CapHeight 716 /StemV 80 >>",
        "<< /Type /FontDescriptor /FontName /Arial-BoldMT /Flags 32 /FontBBox [-628 -376 2000 1010] /ItalicAngle 0 /Ascent 905 /Descent -210 /CapHeight 716 /StemV 140 /FontWeight 700 >>",
        "<< /Type /FontDescriptor /FontName /TimesNewRomanPSMT /Flags 34 /FontBBox [-568 -307 2000 1007] /ItalicAngle 0 /Ascent 891 /Descent -216 /CapHeight 662 /StemV 80 >>",
    };
    char pdf[8192];
    size_t n = build_doc(pdf, sizeof pdf, objs, 11);
    mk_session *s = NULL;
    mk_json_out j;
    mk_jv *doc;
    char e[100];
    int i;
    static const struct { const char *name, *kind, *file; } want[] = {
        { "ArialMT", "system", "arial.ttf" }, { "Arial-BoldMT", "system", "arialbd.ttf" },
        { "TimesNewRomanPSMT", "system", "times.ttf" }, { "Helvetica", "builtin", NULL } };
    MK_CHECK_INT(t, mk_open_memory(pdf, n, NULL, NULL, &s), MK_OK);
    if (!s) return;
    mk_json_init(&j);
    MK_CHECK_INT(t, mk_fonts_report(s, &j), MK_OK);
    doc = mk_json_parse(mk_json_cstr(&j), strlen(mk_json_cstr(&j)), e, sizeof e);
    MK_CHECK(t, doc != NULL);
    if (doc) {
        const mk_jv *fonts = jget(doc, "fonts");
        MK_CHECK_INT(t, (long long)mk_jv_size(fonts), 4);
        for (i = 0; i < 4 && i < (int)mk_jv_size(fonts); i++) {
            const mk_jv *f = mk_jv_at(fonts, (size_t)i), *sub = jget(f, "substitute");
            MK_CHECK_STR(t, mk_jv_str(jget(f, "name")), want[i].name);
            MK_CHECK_STR(t, mk_jv_str(jget(sub, "kind")), want[i].kind);
            if (want[i].file) MK_CHECK_STR(t, mk_jv_str(jget(sub, "file")), want[i].file);
        }
        MK_CHECK_INT(t, (long long)mk_jv_num(jget(jget(doc, "summary"), "substituted_by_system_font")), 3);
        mk_jv_free(doc);
    }
    MK_CHECK_INT(t, mk_fonts_unavailable(s), 0);                              /* Latin fonts never raise the CJK flag */
    mk_json_free(&j);
    mk_close(s);
}

const mk_test_case mk_tests_fonts[] = {
    { "fonts.key.normalise", t_key },
    { "fonts.sfnt.names_and_collections", t_sfnt },
    { "fonts.map.cache", t_map_cache },
    { "fonts.ttc.faces", t_ttc_faces },
    { "fonts.map.private_bytes", t_private_bytes },
    { "fonts.resolve.order", t_resolve },
    { "fonts.unavailable.cjk", t_unavailable },
    { "fonts.unavailable.no_font_files", t_no_font_files },
    { "fonts.report.substitutes", t_report },
    { "fonts.report.latin", t_report_latin },
    { NULL, NULL }
};
