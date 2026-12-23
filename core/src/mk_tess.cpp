/* mk_tess.cpp: the only file that talks to Tesseract (1.1, mk_tess.h). It is C++17 because the engine is; nothing of it leaves this file, and no exception does either.
 *
 * The engine was not written to live inside another program: a broken assumption in it ends the process. The copy that Meok builds throws an exception instead (third_party/patches/0004), and
 * every call into it stands inside a try. Its library for pictures, Leptonica, is built by MuPDF to take its memory from four functions; here they are the C library's, so that several
 * readers can work at the same time (MuPDF's own versions allow one). */
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include <tesseract/baseapi.h>
#include <tesseract/ocrclass.h>
#include <tesseract/resultiterator.h>

#include "mk_tess.h"

extern "C" {
void *leptonica_malloc(size_t n) { return malloc(n); }
void *leptonica_calloc(size_t n, size_t size) { return calloc(n, size); }
void *leptonica_realloc(void *p, size_t n) { return realloc(p, n); }
void leptonica_free(void *p) { free(p); }
}

struct mk_tess { tesseract::TessBaseAPI api; bool broken = false; };

namespace {

struct Until { const volatile long *stop; std::chrono::steady_clock::time_point end; bool over() const { return (stop && *stop) || std::chrono::steady_clock::now() > end; } };

bool cancelled(void *p, int) { return static_cast<const Until *>(p)->over(); }

void say(char *why, size_t cap, const char *text) { if (why && cap) snprintf(why, cap, "%s", text); }

void put(mk_tess_words *o, const std::string &s, float x0, float y0, float x1, float y1, int line, float conf)
{
    if (o->n == o->cap) {
        int nc = o->cap ? o->cap * 2 : 128;
        auto *n = static_cast<mk_tess_word *>(realloc(o->w, static_cast<size_t>(nc) * sizeof(mk_tess_word)));
        if (!n) throw std::bad_alloc();
        o->w = n; o->cap = nc;
    }
    char *t = static_cast<char *>(malloc(s.size() + 1));
    if (!t) throw std::bad_alloc();
    memcpy(t, s.c_str(), s.size() + 1);
    o->w[o->n++] = {t, x0, y0, x1, y1, line, conf};
}

struct Piece { std::string text; float x0, y0, x1, y1, conf; int chars; };

int count_chars(const std::string &s) { return static_cast<int>(std::count_if(s.begin(), s.end(), [](char c) { return (c & 0xC0) != 0x80; })); }

bool hangul_at(const std::string &s, size_t i)                                  /* a syllable, U+AC00 to U+D7A3 */
{
    if (i + 3 > s.size()) return false;
    const unsigned v = (static_cast<unsigned char>(s[i]) & 0x0Fu) << 12 | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6 | (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
    return (static_cast<unsigned char>(s[i]) & 0xF0u) == 0xE0u && v >= 0xAC00u && v <= 0xD7A3u;
}
bool hangul_begin(const std::string &s) { return hangul_at(s, 0); }
bool hangul_end(const std::string &s) { return s.size() >= 3 && hangul_at(s, s.size() - 3); }

/* The engine gives a Hangul line one syllable at a time, as if every syllable were a word. Whether two pieces are one word is seen in the picture: the widest empty strip between the middles of the
 * characters on both sides, against the height of the line. The strip also gives both pieces their true edge; the engine's own is a guess from its time steps. */
void pieces_to_words(std::vector<Piece> &p, const unsigned char *g, int w, const mk_ink_line &l, int index, mk_tess_words *out)
{
    const int x0 = l.x0, n = l.x1 - l.x0, h = l.y1 - l.y0;
    std::vector<int> ink(static_cast<size_t>(n), 0);
    int lo = 255, hi = 0;
    for (int y = l.y0; y < l.y1; y++) { const unsigned char *r = g + static_cast<size_t>(y) * static_cast<size_t>(w) + x0; for (int x = 0; x < n; x++) { lo = std::min<int>(lo, r[x]); hi = std::max<int>(hi, r[x]); } }
    const int thr = lo + (hi - lo) * 3 / 5;
    for (int y = l.y0; y < l.y1; y++) { const unsigned char *r = g + static_cast<size_t>(y) * static_cast<size_t>(w) + x0; for (int x = 0; x < n; x++) ink[static_cast<size_t>(x)] += r[x] < thr; }
    const int faint = h / 24;                                                   /* a speck in a gap does not close it */
    for (size_t j = 1; j < p.size(); j++) {                                    /* the order of the engine is right, its boxes are not always: one that starts before its left neighbour's middle is moved */
        const float mid = 0.5f * (p[j - 1].x0 + p[j - 1].x1);
        if (p[j].x0 < mid) p[j].x0 = std::min(mid, static_cast<float>(l.x1 - 1));
        if (p[j].x1 <= p[j].x0) p[j].x1 = p[j].x0 + 1;
    }
    std::vector<int> gap(p.size(), 0), usual;                                  /* gap[k]: the strip before piece k; usual: those between two Hangul syllables */
    for (size_t k = 1; k < p.size(); k++) {
        Piece &q = p[k], &b = p[k - 1];
        const float half = 0.5f * (b.x1 - b.x0) / static_cast<float>(std::max(1, b.chars)), half2 = 0.5f * (q.x1 - q.x0) / static_cast<float>(std::max(1, q.chars));
        int from = static_cast<int>(b.x1 - half) - x0, to = static_cast<int>(q.x0 + half2) - x0, best = 0, at = -1, run = 0;
        from = std::max(0, std::min(n - 1, from)); to = std::max(from, std::min(n - 1, to));
        for (int x = from; x <= to; x++) { if (ink[static_cast<size_t>(x)] <= faint) { if (++run > best) { best = run; at = x - run + 1; } } else run = 0; }
        if (best > 0) { b.x1 = static_cast<float>(x0 + at); q.x0 = static_cast<float>(x0 + at + best); if (q.x1 < q.x0 + 1) q.x1 = q.x0 + 1; }
        gap[k] = best;
        if (hangul_end(b.text) && hangul_begin(q.text)) usual.push_back(best);
    }
    /* How wide is a word space? Between a syllable and another kind of character 0.30 of the height. Between syllables the gap inside a word varies with the typeface, so the line itself says what is
     * usual: 0.18 of the height above the gap that two fifths of them stay under. (Measured on 5,780 gaps of invented pages in four typefaces: 141 wrong; a fixed width, at its best, has 206.)
     * Two or three syllables alone are a name or a label in a table: they are apart only when the gap is wide. */
    int wide = h * 45 / 100;
    if (usual.size() >= 3) {
        std::sort(usual.begin(), usual.end());
        wide = std::max(h * 20 / 100, std::min(h * 45 / 100, usual[(usual.size() - 1) * 2 / 5] + h * 18 / 100));
    }
    size_t i = 0;
    while (i < p.size()) {
        Piece c = p[i];
        float confsum = c.conf * static_cast<float>(c.chars);
        size_t k = i + 1;
        for (; k < p.size(); k++) {
            const Piece &q = p[k];
            if (gap[k] >= (hangul_end(p[k - 1].text) && hangul_begin(q.text) ? wide : h * 30 / 100) || c.chars + q.chars > 40) break;
            c.text += q.text; c.chars += q.chars; confsum += q.conf * static_cast<float>(q.chars);
            c.x1 = std::max(c.x1, q.x1); c.y0 = std::min(c.y0, q.y0); c.y1 = std::max(c.y1, q.y1);
        }
        put(out, c.text, c.x0, c.y0, c.x1, c.y1, index, confsum / static_cast<float>(std::max(1, c.chars)));
        i = k;
    }
}

}  // namespace

extern "C" mk_tess *mk_tess_new(const void *data, size_t size, char *why, size_t cap)
{
    try {
        static std::mutex one;                                                  /* its settings are partly global: one reader starts at a time */
        static bool quiet = false;
        std::lock_guard<std::mutex> hold(one);
        auto t = std::make_unique<mk_tess>();
        if (!quiet) quiet = t->api.SetVariable("debug_file", "/dev/null");      /* what the engine has to say goes nowhere: a window has no place for it and a pipe expects JSON (the engine knows that Windows calls it "nul") */
        if (t->api.Init(static_cast<const char *>(data), static_cast<int>(size), "ko", tesseract::OEM_LSTM_ONLY, nullptr, 0, nullptr, nullptr, false, nullptr) != 0) { say(why, cap, "the trained data could not be read"); return nullptr; }
        t->api.SetPageSegMode(tesseract::PSM_SINGLE_LINE);
        return t.release();
    } catch (const std::exception &e) { say(why, cap, e.what()); } catch (...) { say(why, cap, "the engine could not be started"); }
    return nullptr;
}

extern "C" void mk_tess_free(mk_tess *t)
{
    if (!t || t->broken) return;                                                /* after an internal error its memory is left alone (a few MB, a few times at most): it may not be in order */
    try { delete t; } catch (...) { }
}

constexpr float RETRY = 60.0f;                                                  /* mean confidence of a line below which it is looked at again */

/* Dirt and not print: along its rows a line of text changes from paper to ink and back some twelve times for each character, whatever its size, so all rows together change about twelve times for
 * each pixel of its width. A high patch of noise changes at every second pixel of every row. The engine would look at each speck of it and cannot be stopped meanwhile: it took a minute. */
static bool is_noise(const unsigned char *grey, int w, const mk_ink_line &l)
{
    const int lw = l.x1 - l.x0, lh = l.y1 - l.y0;
    if (lh < 60 || lw < 60) return false;
    double sum = 0;
    for (int y = l.y0; y < l.y1; y += 3) for (int x = l.x0; x < l.x1; x += 3) sum += grey[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
    const int mean = static_cast<int>(sum / ((lh + 2) / 3) / ((lw + 2) / 3));
    long changes = 0;
    for (int y = l.y0; y < l.y1; y++) {
        const unsigned char *g = grey + static_cast<size_t>(y) * static_cast<size_t>(w);
        bool ink = false;
        for (int x = l.x0; x < l.x1; x++) if (ink ? g[x] > mean + 12 : g[x] < mean - 12) { ink = !ink; changes++; }
    }
    return changes > 36L * lw;
}

/* One line with one margin around it: the engine's pieces, the sum of their confidence by character and the number of characters. false: stopped. */
static bool look(mk_tess *t, const mk_ink_line &l, int pad, int w, int h, int dpi, Until &until, std::vector<Piece> &pieces, float &conf, int &chars)
{
    const int x0 = std::max(0, l.x0 - pad), y0 = std::max(0, l.y0 - pad), x1 = std::min(w, l.x1 + pad), y1 = std::min(h, l.y1 + pad);
    if (x1 - x0 < 4 || y1 - y0 < 4) return true;
    t->api.SetRectangle(x0, y0, x1 - x0, y1 - y0);
    t->api.SetSourceResolution(dpi);
    tesseract::ETEXT_DESC m;
    m.cancel = cancelled; m.cancel_this = &until;
    const int rc = t->api.Recognize(&m);
    if (until.over()) return false;
    std::unique_ptr<tesseract::ResultIterator> it(rc == 0 ? t->api.GetIterator() : nullptr);
    if (!it) return true;
    do {
        std::unique_ptr<char[]> s(it->GetUTF8Text(tesseract::RIL_WORD));
        int a, b, c, d;
        if (!s || !s[0] || !it->BoundingBox(tesseract::RIL_WORD, &a, &b, &c, &d)) continue;
        Piece p{s.get(), static_cast<float>(a), static_cast<float>(b), static_cast<float>(c), static_cast<float>(d), it->Confidence(tesseract::RIL_WORD), 0};
        p.text.erase(std::remove_if(p.text.begin(), p.text.end(), [](char ch) { return ch == ' ' || ch == '\n' || ch == '\t'; }), p.text.end());
        p.chars = count_chars(p.text);
        if (!p.chars || c <= a || d <= b) continue;
        p.x0 = std::max(p.x0, static_cast<float>(l.x0)); p.x1 = std::min(p.x1, static_cast<float>(l.x1)); p.y0 = static_cast<float>(l.y0); p.y1 = static_cast<float>(l.y1);
        if (p.x1 <= p.x0) continue;
        conf += p.conf * static_cast<float>(p.chars); chars += p.chars;
        pieces.push_back(std::move(p));
    } while (it->Next(tesseract::RIL_WORD));
    return true;
}

extern "C" int mk_tess_read(mk_tess *t, const unsigned char *grey, int w, int h, int dpi, const mk_ink_line *l, int n, const volatile long *stop, int limit_ms, mk_tess_words *out, char *why, size_t cap)
{
    if (!t || t->broken) { say(why, cap, "the engine is not available"); return -1; }
    if (n <= 0) return 0;
    try {
        Until until{stop, std::chrono::steady_clock::now() + std::chrono::milliseconds(limit_ms)};
        const int pad = std::max(2, dpi / 36);
        int tries = 0, gains = 0, seen = 0;
        const int unsure0 = out->unsure;
        const auto begun = std::chrono::steady_clock::now();
        t->api.SetImage(grey, w, h, 1, w);
        for (int i = 0; i < n; i++) {
            if (until.over()) return 1;
            /* noise, or a photograph: line after line is nonsense, and each takes long. */
            if (seen >= 8 && (out->unsure - unsure0) * 5 >= seen * 4 && std::chrono::steady_clock::now() - begun > std::chrono::milliseconds(limit_ms / 5)) return 2;
            if (l[i].x1 - l[i].x0 + pad < 4 || l[i].y1 - l[i].y0 + pad < 4) continue;
            /* A line that comes back empty or doubtful is looked at again with other margins: the engine scales a line by the height it is given, and a clear short word in a cell of a table can
             * come back as nothing at all with one height and right with the next. The better reading counts. Where that brings nothing line after line (dirt, a photograph), it is given up. */
            seen++;
            if (is_noise(grey, w, l[i])) { out->unsure++; continue; }
            std::vector<Piece> pieces;
            float conf = 0; int chars = 0;
            bool better = false;
            const int margins[3] = {pad, pad * 5 / 2, 1};
            const bool again = tries < 40 || gains * 8 >= tries;
            for (int k = 0; k < (again ? 3 : 1) && (pieces.empty() || conf / static_cast<float>(chars) < RETRY); k++) {
                std::vector<Piece> p2;
                float c2 = 0; int n2 = 0;
                if (k && until.over()) return 1;
                if (!look(t, l[i], margins[k], w, h, dpi, until, p2, c2, n2)) return 1;
                if (!p2.empty() && (pieces.empty() || c2 / static_cast<float>(n2) > conf / static_cast<float>(chars) + 10.0f)) { if (k) better = true; pieces = std::move(p2); conf = c2; chars = n2; }
                if (k == 1) tries++;
            }
            if (better && conf / static_cast<float>(chars) >= RETRY) gains++;
            if (pieces.empty()) { out->unsure++; continue; }
            out->read++;
            if (conf / static_cast<float>(chars) < 45.0f) out->unsure++;
            pieces.front().x0 = static_cast<float>(l[i].x0); pieces.back().x1 = static_cast<float>(l[i].x1);
            pieces_to_words(pieces, grey, w, l[i], i, out);
        }
        t->api.Clear();
        return 0;
    } catch (const std::exception &e) { say(why, cap, e.what()); } catch (...) { say(why, cap, "the engine failed"); }
    t->broken = true;
    return -1;
}

extern "C" void mk_tess_words_free(mk_tess_words *o)
{
    if (!o) return;
    for (int i = 0; i < o->n; i++) free(o->w[i].text);
    free(o->w);
    memset(o, 0, sizeof *o);
}

extern "C" const char *mk_tess_version(void) { return tesseract::TessBaseAPI::Version(); }
