/* mk_test_xmp.c: the document properties are changed in both places of a file, the Info dictionary and the XMP packet (suite "xmp", 1.0.3). */
#include <stdio.h>
#include <string.h>

#include "mk_priv.h"

#define RDF(ns, body) "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">" \
                      "<rdf:Description rdf:about=\"\" " ns ">" body "</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>"
#define DC   "xmlns:dc=\"http://purl.org/dc/elements/1.1/\""
#define PDF  "xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\""
#define PDFA "xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\""
#define WHO  "<dc:creator><rdf:Seq><rdf:li>Hong Gildong</rdf:li></rdf:Seq></dc:creator>"

static mk_session *doc(mk_test *t, const char *info, const char *xmp, size_t n)
{
    static char pdf[8192];
    const char *obj[4] = { "<< /Type /Catalog /Pages 2 0 R /Metadata 4 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>", "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] >>", NULL };
    size_t len, off[5], xref;
    mk_session *s = NULL;
    int i;
    len = (size_t)snprintf(pdf, sizeof pdf, "%%PDF-1.7\n");
    for (i = 0; i < 3; i++) { off[i] = len; len += (size_t)snprintf(pdf + len, sizeof pdf - len, "%d 0 obj\n%s\nendobj\n", i + 1, obj[i]); }
    off[3] = len;
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "4 0 obj\n<< /Type /Metadata /Subtype /XML /Length %d >>\nstream\n", (int)n);
    memcpy(pdf + len, xmp, n); len += n;
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "\nendstream\nendobj\n");
    off[4] = len;
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "5 0 obj\n<< %s >>\nendobj\n", info);
    xref = len;
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "xref\n0 6\n0000000000 65535 f \n");
    for (i = 0; i < 5; i++) len += (size_t)snprintf(pdf + len, sizeof pdf - len, "%010lu 00000 n \n", (unsigned long)off[i]);
    len += (size_t)snprintf(pdf + len, sizeof pdf - len, "trailer\n<< /Size 6 /Root 1 0 R /Info 5 0 R >>\nstartxref\n%lu\n%%%%EOF\n", (unsigned long)xref);
    MK_CHECK_INT(t, mk_open_memory(pdf, len, NULL, NULL, &s), MK_OK);
    return s;
}

/* The packet of the document as it is now, "" when it has none. */
static const char *packet(mk_session *s)
{
    static char out[4096];
    pdf_obj *md = pdf_dict_getl(s->ctx, pdf_trailer(s->ctx, s->pdf), PDF_NAME(Root), PDF_NAME(Metadata), NULL);
    fz_buffer *b = NULL;
    out[0] = 0;
    if (!md) return out;
    fz_var(b);
    fz_try(s->ctx) { b = pdf_load_stream(s->ctx, md); snprintf(out, sizeof out, "%s", fz_string_from_buffer(s->ctx, b)); }
    fz_always(s->ctx) fz_drop_buffer(s->ctx, b);
    fz_catch(s->ctx) snprintf(out, sizeof out, "unreadable");
    return out;
}

static void change(mk_test *t, const char *info, const char *xmp, const char *key, const char *value, const char *want)
{
    mk_session *s = doc(t, info, xmp, strlen(xmp));
    if (!s) return;
    MK_CHECK_INT(t, mk_set_metadata(s, key, value), MK_OK);
    MK_CHECK_STR(t, packet(s), want);
    MK_CHECK_INT(t, mk_undo(s), MK_OK);                                    /* one step with the Info field */
    MK_CHECK_STR(t, packet(s), xmp);
    mk_close(s);
}

#define ME "/Author (Hong Gildong)"
static void t_author(mk_test *t)
{
    static const char pt[] = "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">Plan</rdf:li></rdf:Alt></dc:title>";
    char x[2048], y[2048];
    /* cleared: the element goes, the title and the statement of PDF/A stay */
    snprintf(x, sizeof x, RDF(DC " " PDFA, WHO "%s<pdfaid:part>2</pdfaid:part>"), pt);
    snprintf(y, sizeof y, RDF(DC " " PDFA, "%s<pdfaid:part>2</pdfaid:part>"), pt);
    change(t, ME, x, "Author", "", y);
    /* another author, with characters that XML reserves; a file whose Info does not name one */
    change(t, "", RDF(DC, WHO), "Author", "Kim & <Lee>", RDF(DC, "<dc:creator><rdf:Seq><rdf:li>Kim &amp; &lt;Lee&gt;</rdf:li></rdf:Seq></dc:creator>"));
    /* the same name in another property goes with it: as text, as an attribute, written with entities. A longer text that holds the name is not that name. */
    change(t, ME, RDF(DC " xmlns:o=\"urn:other\" o:by='Hong Gildong' o:note='for Hong Gildong only'", WHO "<dc:contributor><rdf:Bag><rdf:li> Hong&#x20;Gildong </rdf:li></rdf:Bag></dc:contributor>"), "Author", "",
           RDF(DC " xmlns:o=\"urn:other\" o:by='' o:note='for Hong Gildong only'", "<dc:contributor><rdf:Bag><rdf:li></rdf:li></rdf:Bag></dc:contributor>"));
    /* an author that is called like a word of PDF/A leaves the statement alone */
    change(t, "/Author (B)", RDF(DC " " PDFA " pdfaid:conformance=\"B\"", "<dc:creator><rdf:Seq><rdf:li>B</rdf:li></rdf:Seq></dc:creator><pdfaid:conformance>B</pdfaid:conformance>"), "Author", "",
           RDF(DC " " PDFA " pdfaid:conformance=\"B\"", "<pdfaid:conformance>B</pdfaid:conformance>"));
}

static void t_forms(mk_test *t)
{
    /* any prefix, declared on the element itself; the short form with attributes; an empty element; an old name for the same namespace */
    change(t, ME, RDF("", "<a:creator xmlns:a='http://purl.org/dc/elements/1.1/'><rdf:Seq><rdf:li>Hong Gildong</rdf:li></rdf:Seq></a:creator>"), "Author", "Kim",
           RDF("", "<a:creator xmlns:a='http://purl.org/dc/elements/1.1/'><rdf:Seq><rdf:li>Kim</rdf:li></rdf:Seq></a:creator>"));
    change(t, ME, RDF(PDF " pdf:Author='Hong Gildong' pdf:Producer='P'", ""), "Author", "", RDF(PDF " pdf:Producer='P'", ""));
    change(t, ME, RDF(PDF " pdf:Author='Hong Gildong' pdf:Producer='P'", ""), "Author", "Kim \"K\"", RDF(PDF " pdf:Author='Kim &quot;K&quot;' pdf:Producer='P'", ""));
    change(t, "", RDF(PDF, "<pdf:Keywords/>"), "Keywords", "a, b", RDF(PDF, "<pdf:Keywords>a, b</pdf:Keywords>"));
    change(t, "", RDF("xmlns:xap=\"http://ns.adobe.com/xap/1.0/\"", "<xap:Author>Hong</xap:Author><xap:CreatorTool>T</xap:CreatorTool>"), "Author", "",
           RDF("xmlns:xap=\"http://ns.adobe.com/xap/1.0/\"", "<xap:CreatorTool>T</xap:CreatorTool>"));
    /* the other properties; a name in another namespace is another property */
    change(t, "", RDF(DC " " PDF, "<dc:subject><rdf:Bag><rdf:li>x</rdf:li></rdf:Bag></dc:subject><pdf:Keywords>x</pdf:Keywords>"), "Keywords", "tax, 2026",
           RDF(DC " " PDF, "<dc:subject><rdf:Bag><rdf:li>tax</rdf:li><rdf:li>2026</rdf:li></rdf:Bag></dc:subject><pdf:Keywords>tax, 2026</pdf:Keywords>"));
    change(t, "", RDF(DC " xmlns:o=\"urn:other\"", "<dc:title><rdf:Alt><rdf:li xml:lang='x-default'>Old</rdf:li><rdf:li xml:lang='ko'>Old</rdf:li></rdf:Alt></dc:title><o:title>Old</o:title>"), "Title", "New",
           RDF(DC " xmlns:o=\"urn:other\"", "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">New</rdf:li></rdf:Alt></dc:title><o:title>Old</o:title>"));
    change(t, "", RDF(DC, "<dc:description><rdf:Alt><rdf:li xml:lang='x-default'>Old</rdf:li></rdf:Alt></dc:description>"), "Subject", "", RDF(DC, ""));
}

static void t_unreadable(mk_test *t)
{
    /* cut off, a tag that is not closed, a document type: the packet goes, the property is set */
    static const char u16[] = "\xfe\xff\0<\0x\0>\0H\0o\0n\0g\0<\0/\0x\0>";
    char v[64];
    mk_session *s;
    change(t, ME, "<x:xmpmeta><dc:creator " DC ">Hong Gildong", "Author", "", "");
    change(t, ME, "<rdf:Description " DC " dc:creator=\"Hong Gildong", "Author", "", "");
    change(t, ME, "<!DOCTYPE x [<!ENTITY n \"Hong Gildong\">]><x>&n;</x>", "Author", "", "");
    s = doc(t, ME, u16, sizeof u16 - 1);
    if (!s) return;
    MK_CHECK_INT(t, mk_set_metadata(s, "Author", "Kim"), MK_OK);
    MK_CHECK_STR(t, packet(s), "");
    MK_CHECK_INT(t, mk_get_metadata(s, "Author", v, sizeof v), MK_OK);
    MK_CHECK_STR(t, v, "Kim");
    mk_close(s);
}

static void read_is(mk_test *t, const char *info, const char *xmp, const char *key, const char *want)
{
    char v[64] = "?";
    mk_session *s = doc(t, info, xmp, strlen(xmp));
    if (!s) return;
    MK_CHECK_INT(t, mk_get_metadata(s, key, v, sizeof v), MK_OK);
    MK_CHECK_STR(t, v, want);
    mk_close(s);
}

static void t_read(mk_test *t)
{
    read_is(t, "/Author (Kim)", RDF(DC, WHO), "Author", "Kim");                                          /* the Info field comes first */
    read_is(t, "", RDF(DC, WHO), "Author", "Hong Gildong");
    read_is(t, "/Author ()", RDF(DC, "<dc:creator><rdf:Seq><rdf:li>A &amp; B</rdf:li> <rdf:li>C</rdf:li></rdf:Seq></dc:creator>"), "Author", "A & B; C");
    read_is(t, "", RDF(PDF " pdf:Keywords=' x, y '", ""), "Keywords", "x, y");
    read_is(t, "", RDF(DC, "<dc:title><rdf:Alt><rdf:li xml:lang='x-default'>One</rdf:li><rdf:li xml:lang='ko'>Two</rdf:li></rdf:Alt></dc:title>"), "Title", "One");
    read_is(t, "", RDF(DC, WHO), "Title", "");
    read_is(t, "", "<x", "Title", "");
}

const mk_test_case mk_tests_xmp[] = {
    { "xmp.author", t_author },
    { "xmp.forms", t_forms },
    { "xmp.unreadable", t_unreadable },
    { "xmp.read", t_read },
    { NULL, NULL },
};
