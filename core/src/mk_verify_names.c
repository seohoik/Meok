/* mk_verify_names.c: the words of the PDF format itself (1.1). Internal to the verifier.
 *
 * V3 and V8 look for a confirmed text in the names of a file as well, since a document gives names of its own: to its fonts, layers, destinations, form states, custom entries of the document
 * information. But every PDF has /Type, /Page, /Contents and /Parent in it, so a person who wanted "Contents" or "Page" (or "age") removed from a text was told, after everything was removed,
 * that it is still there, and nothing was saved. What is no part of any document cannot give one away, so an occurrence is passed over when all three of these hold:
 *   - it lies wholly inside one name (a run of regular characters after a solidus), and that whole name is in the list below. "Page" in /PageOfKim is reported, as is "Kim /Page".
 *   - V3: the name does not stand where a document puts names of its own (vk_own_key, vk_own_value). An entry /Page in the document information, a destination, a layer or a form state
 *     of that name is reported.
 *   - V8, which has bytes and no objects: the name stands in the syntax of the file or of a content stream, not in a string, a comment, an attachment or any other text.
 * V8 passes over the few keywords of the file structure too ("stream", "trailer", the line of the program that wrote the file). A font name counts as a word of the format only when it is
 * exactly one of the fourteen standard fonts, and only where a font has its name. */
#include <string.h>

#include "mk_verify_int.h"

/* ISO 32000 names that the engine has no constant for. Not here: anything that is an ordinary word and that a document could have as a name of its own where vk_own_value does not look. */
static const char *const more[] = {
    /* the document and its pages */
    "Extensions", "ExtensionLevel", "BaseVersion", "PageLayout", "SinglePage", "OneColumn", "TwoColumnLeft", "TwoColumnRight", "TwoPageLeft", "TwoPageRight", "UseNone", "UseThumbs", "FullScreen",
    "UseOC", "UseAttachments", "ViewerPreferences", "HideToolbar", "HideMenubar", "HideWindowUI", "FitWindow", "CenterWindow", "DisplayDocTitle", "NonFullScreenPageMode", "Direction", "ViewArea",
    "ViewClip", "PrintArea", "PrintClip", "PrintScaling", "AppDefault", "Duplex", "Simplex", "DuplexFlipShortEdge", "DuplexFlipLongEdge", "PickTrayByPDFSize", "PrintPageRange", "NumCopies", "Enforce",
    "OpenAction", "Threads", "SpiderInfo", "Legal", "Requirements", "NeedsRendering", "MarkInfo", "Marked", "UserProperties", "Suspects", "DPart", "DParts", "DPartRoot", "DPartRootNode", "RecordLevel",
    "NodeNameList", "LastModified", "BoxColorInfo", "SeparationInfo", "PresSteps", "Tabs", "TemplateInstantiated", "Templates", "IDS", "Renditions", "AlternatePresentations", "Trapped", "True", "False",
    "Unknown", "Extends", "FFilter", "FDecodeParms",
    /* fonts and their character maps */
    "FontFamily", "FontStretch", "FontWeight", "Leading", "StemH", "AvgWidth", "MaxWidth", "CharSet", "Style", "CIDSet", "Panose", "MacRomanEncoding", "MacExpertEncoding", "StandardEncoding",
    "CIDInit", "CMapName", "CMapType", "CMap", "Adobe-Identity-UCS", "XUID", "UIDOffset", "CIDCount", "UltraCondensed", "ExtraCondensed", "Condensed", "SemiCondensed", "SemiExpanded", "Expanded", "ExtraExpanded",
    "UltraExpanded",
    /* graphics */
    "Compatible", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight", "SoftLight", "Difference", "Exclusion", "Hue", "Color", "Halftone", "HalftoneType", "HalftoneName", "Frequency",
    "SpotFunction", "AccurateScreens", "TransferFunction", "AntiAlias", "Isolated", "Knockout", "Process", "Components", "MixingHints", "Solidities", "PrintingOrder", "DotGain", "NChannel", "OPI",
    "Alternates", "DefaultForPrinting", "GTS_PDFA1", "GTS_PDFE1", "GTS_PDFXVersion", "GTS_PDFXConformance", "RegistryName",
    /* layers */
    "Event", "Category", "CreatorInfo", "PageElement", "Zoom", "Export", "User", "ListMode", "VisiblePages", "AllPages", "Language", "Preferred", "Toggle",
    /* annotations, actions and forms */
    "Comment", "Key", "Help", "Insert", "NewParagraph", "Paragraph", "Graph", "PushPin", "Paperclip", "Tag", "State", "StateModel", "Accepted", "Rejected", "Cancelled", "Completed", "Unmarked", "Review",
    "OverlayText", "Repeat", "Measure", "GoToE", "GoTo3DView", "Thread", "SetOCGState", "PreserveRB", "Rendition", "Hide", "SubmitForm", "ImportData", "Operation", "Target", "SigFieldLock", "Reasons",
    "ShouldAddRevInfo", "LegalAttestation", "TimeStamp", "DocTimeStamp", "Signature", "Adobe.PPKMS", "ETSI.CAdES.detached", "ETSI.RFC3161", "adbe.pkcs7.sha1", "adbe.x509.rsa_sha1", "DSS", "VRI",
    "OCSPs", "CRLs", "Certs", "OCSP", "CRL", "Recipients",
    /* attachments */
    "CollectionItem", "CollectionSchema", "CollectionField", "CollectionSort", "CollectionSubitem",
    /* the structure of a tagged document and its attributes */
    "IDTree", "ParentTreeNextKey", "ClassMap", "Namespace", "Namespaces", "RoleMapNS", "PronunciationLexicon", "Layout", "WritingMode", "Placement", "BackgroundColor", "BorderColor", "BorderStyle",
    "BorderThickness", "Padding", "SpaceBefore", "SpaceAfter", "StartIndent", "EndIndent", "TextIndent", "TextAlign", "BlockAlign", "InlineAlign", "TBorderStyle", "TPadding", "BaselineShift",
    "LineHeight", "TextDecorationColor", "TextDecorationThickness", "TextDecorationType", "RubyAlign", "RubyPosition", "GlyphOrientationVertical", "ColumnCount", "ColumnGap", "ColumnWidths",
    "ListNumbering", "PrintField", "Role", "Headers", "Scope", "Summary", "Short", "Block", "Inline", "Before", "Start", "Center", "End", "Justify", "Disc", "Decimal", "UpperRoman", "LowerRoman",
    "UpperAlpha", "LowerAlpha", "LrTb", "RlTb", "TbRl", "Both", "Column", "Row", "Pagination", "Header", "Footer", "Attached", "Owner",
    /* what this program writes on its own stamps and text boxes (mk_stamp.c, mk_annot.c) */
    "MkStamp", "MkFont", "Kind", "Created", "Guard" };

static const char *const fonts14[] = { "Helvetica", "Helvetica-Bold", "Helvetica-Oblique", "Helvetica-BoldOblique", "Times-Roman", "Times-Bold", "Times-Italic", "Times-BoldItalic", "Courier", "Courier-Bold",
                                       "Courier-Oblique", "Courier-BoldOblique", "Symbol", "ZapfDingbats" };

static int listed(const char *const *list, size_t n, const char *s)
{
    size_t i;
    for (i = 0; i < n; i++) if (!strcmp(list[i], s)) return 1;
    return 0;
}

int vk_standard_font(const char *name) { return listed(fonts14, sizeof fonts14 / sizeof *fonts14, name); }

int vk_format_name(fz_context *ctx, const char *name)
{
    pdf_obj *o;
    int yes = 0;
    if (!name || !name[0]) return 0;
    if (listed(more, sizeof more / sizeof *more, name)) return 1;
    fz_try(ctx) {
        o = pdf_new_name(ctx, name);
        yes = o > PDF_FALSE && o < PDF_LIMIT;                                    /* one of the names that the engine knows by number */
        pdf_drop_obj(ctx, o);
    }
    fz_catch(ctx) yes = 0;
    return yes;
}

/* ---------------------------------------------------------------- V3: the places where a document puts names of its own */

static const char *last_part(const char *path) { const char *p = strrchr(path, '/'); return p ? p + 1 : path; }

/* The keys of these dictionaries are chosen by whoever made the document. */
static int own_map(const char *key)
{
    static const char *const maps[] = { "Dests", "Font", "XObject", "Properties", "ColorSpace", "Pattern", "Shading", "ExtGState", "CharProcs", "Colorants", "ClassMap", "RoleMap", "PieceInfo" };
    return listed(maps, sizeof maps / sizeof *maps, key);
}

static int state_map(const char *path)                                          /* /AP << /N << /Off .. /Kim .. >> >>: the states of a check box are named after its values */
{
    size_t n = strlen(path);
    return n >= 5 && !strncmp(path + n - 5, "/AP/", 4) && strchr("NDR", path[n - 1]);
}

static void mark_maps(fz_context *ctx, pdf_obj *o, unsigned char *own, int len, int ap, int depth)
{
    int i, n;
    if (depth > 14) return;
    if (pdf_is_array(ctx, o)) {
        n = pdf_array_len(ctx, o);
        for (i = 0; i < n; i++) { pdf_obj *v = pdf_array_get(ctx, o, i); if (!pdf_is_indirect(ctx, v)) mark_maps(ctx, v, own, len, 0, depth + 1); }
        return;
    }
    if (!pdf_is_dict(ctx, o)) return;
    n = pdf_dict_len(ctx, o);
    for (i = 0; i < n; i++) {
        const char *k = pdf_to_name(ctx, pdf_dict_get_key(ctx, o, i));
        pdf_obj *v = pdf_dict_get_val(ctx, o, i);
        int num = pdf_to_num(ctx, v);
        if (!pdf_is_indirect(ctx, v)) mark_maps(ctx, v, own, len, !strcmp(k, "AP"), depth + 1);
        else if (num > 0 && num < len && (own_map(k) || ap || !strcmp(k, "AP")) && pdf_is_dict(ctx, v) && !pdf_is_stream(ctx, v)) own[num] = !strcmp(k, "AP") ? 2 : 1;
    }
}

/* Which objects are such dictionaries by themselves, from what refers to them; made when the first name asks for it. 1: its keys are the document's, 2: it is an /AP. */
static int own_object(fz_context *ctx, pdf_document *doc, int num, unsigned char **own)
{
    int i, len = pdf_xref_len(ctx, doc);
    if (!*own) {
        *own = (unsigned char *)calloc((size_t)len + 1, 1);
        if (!*own) return 1;
        for (i = 1; i < len; i++) {
            pdf_obj *o = NULL;
            fz_var(o);
            fz_try(ctx) { o = pdf_load_object(ctx, doc, i); mark_maps(ctx, o, *own, len, 0, 0); }
            fz_always(ctx) pdf_drop_obj(ctx, o);
            fz_catch(ctx) { }
        }
    }
    return num > 0 && num < len ? (*own)[num] : 1;
}

/* Is a key of the dictionary at `path` in object num one that the document chose? The keys of the document information are, except the nine that the format has. */
int vk_own_key(fz_context *ctx, pdf_document *doc, int num, const char *path, const char *key, unsigned char **own)
{
    static const char *const info[] = { "Title", "Author", "Subject", "Keywords", "Creator", "Producer", "CreationDate", "ModDate", "Trapped" };
    int kind;
    if (path[0]) {
        if (own_map(last_part(path)) || state_map(path)) return 1;
        if (path[1] && !path[2] && strchr("NDR", path[1]) && own_object(ctx, doc, num, own) == 2) return 1;
        return 0;
    }
    if (num == pdf_to_num(ctx, pdf_dict_get(ctx, pdf_trailer(ctx, doc), PDF_NAME(Info)))) return !listed(info, sizeof info / sizeof *info, key);
    kind = own_object(ctx, doc, num, own);
    return kind == 1;
}

/* Is a name that stands as a value at `path` one that the document chose: a destination, the value or the state of a field, a glyph, a font? */
int vk_own_value(const char *path, const char *name)
{
    static const char *const values[] = { "Dest", "D", "V", "DV", "AS", "Differences" };
    const char *k = last_part(path);
    if (!strcmp(k, "BaseFont") || !strcmp(k, "FontName")) return !vk_standard_font(name);
    return !k[0] || listed(values, sizeof values / sizeof *values, k);
}

/* ---------------------------------------------------------------- V8: the same in bytes */

static int regular(unsigned char ch)
{
    return !(ch == 0 || ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r' || ch == ' ' || ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']' || ch == '{' || ch == '}' ||
             ch == '/' || ch == '%');
}

/* Reads the syntax up to byte `to`. 0: `to` lies in a string or a comment, or an inline picture came before it, whose bytes are no syntax. */
static int read_to(vk_lex *x, const unsigned char *b, size_t n, size_t to)
{
    while (x->at < to && !x->lost) {
        unsigned char ch = b[x->at];
        if (ch == '%') { while (x->at < n && b[x->at] != '\n' && b[x->at] != '\r') x->at++; }
        else if (ch == '(') {
            int depth = 1;
            for (x->at++; x->at < n && depth > 0; x->at++) {
                if (b[x->at] == '\\') x->at++;
                else if (b[x->at] == '(') depth++;
                else if (b[x->at] == ')') depth--;
            }
        } else if (ch == '<' && x->at + 1 < n && b[x->at + 1] == '<') x->at += 2;
        else if (ch == '<') { while (x->at < n && b[x->at] != '>') x->at++; }
        else if (regular(ch)) {
            size_t t = x->at;
            while (x->at < to && x->at < n && regular(b[x->at])) x->at++;
            if (x->at - t == 2 && b[t] == 'B' && b[t + 1] == 'I') x->lost = 1;
        } else x->at++;
    }
    return !x->lost && x->at == to;
}

/* The line that the engine writes at the head of every file */
static int writer_line(const unsigned char *b, size_t n, size_t i, size_t e)
{
    static const char line[] = "% Written by MuPDF " FZ_VERSION;
    size_t s;
    for (s = 0; s < 32 && s + sizeof line - 1 <= n; s++) if (!memcmp(b + s, line, sizeof line - 1)) return i >= s && e <= s + sizeof line - 1;
    return 0;
}

int vk_format_bytes(fz_context *ctx, vk_lex *x, const unsigned char *b, size_t n, size_t i, size_t len, int syntax)
{
    static const char *const file_words[] = { "stream", "endstream", "endobj", "trailer", "startxref", "true", "false", "null" };
    static const char *const cmap_words[] = { "CMapName", "findresource", "defineresource", "currentdict", "begin", "dict", "begincmap", "endcmap", "usecmap", "begincodespacerange", "endcodespacerange", "beginbfchar",
                                              "endbfchar", "beginbfrange", "endbfrange", "begincidchar", "endcidchar", "begincidrange", "endcidrange", "beginnotdefrange", "endnotdefrange" };
    char word[64];
    size_t s = i, e = i + len, k;
    if (syntax == VK_SYNTAX_FILE && x->head && writer_line(b, n, i, e)) return 1;
    for (k = i; k < e; k++) if (!regular(b[k])) return 0;                        /* more than one word */
    while (s > 0 && i - s < sizeof word && regular(b[s - 1])) s--;
    while (e < n && e - i < sizeof word && regular(b[e])) e++;
    if (e - s >= sizeof word) return 0;
    memcpy(word, b + s, e - s);
    word[e - s] = '\0';
    if (s > 0 && b[s - 1] == '/') return !strchr(word, '#') && (vk_format_name(ctx, word) || vk_standard_font(word)) && read_to(x, b, n, s - 1);
    if (!listed(file_words, sizeof file_words / sizeof *file_words, word) && !(syntax == VK_SYNTAX_CMAP && listed(cmap_words, sizeof cmap_words / sizeof *cmap_words, word))) return 0;
    return read_to(x, b, n, s);
}
