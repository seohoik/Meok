/* mk_test_name.c: in-process tests of the name layers (selftest suite `name`, design 5.3.3, WP-1.5).
 * Every test works on plain strings ("\n" is a line break, "\t" a table-cell gap), so the layers are tested without a PDF; the Appendix C
 * cases N-* are judged on the real file by tests/suites/t_pii.py. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mk_internal.h"
#include "mk_pii.h"
#include "mk_pii_name.h"

static void ckf(mk_test *t, int ok, const char *fmt, ...)
{
    char buf[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    mk_test_check(t, ok, __FILE__, __LINE__, buf);
}

typedef struct { mk_norm n; mk_pii_stream st; mk_pii_ml ml; } nr;

static void nr_run(nr *x, const char *s, const mk_name_ctx *c)
{
    memset(x, 0, sizeof *x);
    mk_pii_string_stream(&x->n, s);
    mk_pii_stream_of(&x->n, &x->st);
    mk_pii_name_scan(&x->st, c, &x->ml);
}

static void nr_free(nr *x) { mk_pii_ml_free(&x->ml); mk_norm_free(&x->n); }

static void put_range(const nr *x, int b, int e, char *out, size_t cap)
{
    size_t n = 0;
    int i;
    for (i = b; i < e && n + 5 < cap; i++) n += (size_t)mk_utf8_put(out + n, x->n.cp[i]);
    out[n] = '\0';
}

/* "text|C|layer|variant" for each match in reading order, joined by ';' (C is H, M or L; the mark when it differs: "text>mark") */
static void desc(const nr *x, char *out, size_t cap)
{
    int done = -1, k, i;
    size_t w = 0;
    out[0] = '\0';
    for (k = 0; k < x->ml.n; k++) {
        int best = -1;
        for (i = 0; i < x->ml.n; i++) if (x->ml.a[i].begin > done && (best < 0 || x->ml.a[i].begin < x->ml.a[best].begin)) best = i;
        if (best < 0) break;
        {
            const mk_pii_m *m = &x->ml.a[best];
            char a[64], b[64], line[200];
            put_range(x, m->begin, m->end, a, sizeof a);
            put_range(x, m->mb, m->me, b, sizeof b);
            snprintf(line, sizeof line, "%s%s%s|%c|%c|%s", a, m->me != m->end ? ">" : "", m->me != m->end ? b : "", m->conf == MK_CONF_HIGH ? 'H' : m->conf == MK_CONF_MEDIUM ? 'M' : 'L',
                     m->layer, m->variant);
            w += (size_t)snprintf(out + w, cap - w, "%s%s", w ? ";" : "", line);
        }
        done = x->ml.a[best].begin;
    }
}

static mk_name_ctx *ctx(const mk_name_query *q, int nq, int context, int sweep, int mark, const char *const *stop, int ns)
{
    mk_name_cfg cfg;
    cfg.context = context; cfg.sweep = sweep; cfg.mark_title = mark; cfg.stop = stop; cfg.n_stop = ns;
    return mk_name_ctx_new(q, nq, &cfg);
}

static int want(mk_test *t, const mk_name_ctx *c, const char *in, const char *expect)
{
    nr x;
    char got[600];
    int ok;
    nr_run(&x, in, c);
    desc(&x, got, sizeof got);
    ok = strcmp(got, expect) == 0;
    ckf(t, ok, "\"%.50s\": got \"%.150s\", want \"%.150s\"", in, got, expect);
    nr_free(&x);
    return ok;
}

static mk_name_query query(const char *name, const char *latin, const char *alias)
{
    mk_name_query q;
    memset(&q, 0, sizeof q);
    snprintf(q.display, sizeof q.display, "%s", name);
    if (latin) snprintf(q.latin, sizeof q.latin, "%s", latin);
    if (alias) snprintf(q.aliases[0], sizeof q.aliases[0], "%s", alias);
    return q;
}

/* ---------------------------------------------------------------- romanisation */

static void t_rr(mk_test *t)
{
    static const struct { const char *s; const char *rr; } k[] = {
        { "길", "gil" }, { "동", "dong" }, { "홍", "hong" }, { "김", "gim" }, { "영", "yeong" }, { "희", "hui" }, { "현", "hyeon" }, { "준", "jun" },
        { "철", "cheol" }, { "류", "ryu" }, { "의", "ui" }, { "박", "bak" }, { "최", "choe" }, { "꽃", "kkot" }, { "읽", "ik" }, { "값", "gap" }, { "한", "han" }, { NULL, NULL } };
    char b[32], all[24 * 8];
    int i, bad = 0;
    uint32_t c;
    for (i = 0; k[i].s; i++) {
        const char *p = k[i].s;
        c = mk_utf8_next(&p);
        ckf(t, mk_name_rr(c, b, sizeof b) > 0 && strcmp(b, k[i].rr) == 0, "RR of %s: got %s, want %s", k[i].s, b, k[i].rr);
    }
    MK_CHECK_INT(t, mk_name_rr('A', b, sizeof b), 0);                                   /* not a syllable */
    MK_CHECK_INT(t, mk_name_rr(0xAC00u - 1, b, sizeof b), 0);
    for (c = 0xAC00u; c <= 0xD7A3u; c++) if (mk_name_rr(c, b, sizeof b) <= 0) bad++;     /* every syllable has a Revised Romanization */
    MK_CHECK_INT(t, bad, 0);
    {
        const char *p = "영";
        c = mk_utf8_next(&p);
        MK_CHECK_INT(t, mk_name_given_spellings(c, all, sizeof all), 3);              /* the variants of the data file besides the RR */
        MK_CHECK_STR(t, all, "yeong young yung");
        p = "길"; c = mk_utf8_next(&p);
        MK_CHECK_INT(t, mk_name_given_spellings(c, all, sizeof all), 2);
        MK_CHECK_STR(t, all, "gil kil");
    }
}

static void t_rom_surname(mk_test *t)
{
    char b[96];
    const char *p = "김";
    uint32_t a = mk_utf8_next(&p), c;
    mk_name_surname_spellings(a, 0, b, sizeof b);
    MK_CHECK_STR(t, b, "gim kim");
    p = "이"; a = mk_utf8_next(&p);
    mk_name_surname_spellings(a, 0, b, sizeof b);
    ckf(t, strstr(b, "lee") && strstr(b, "yi") && strstr(b, "rhee"), "이: %s", b);
    p = "남궁"; a = mk_utf8_next(&p); c = mk_utf8_next(&p);
    mk_name_surname_spellings(a, c, b, sizeof b);
    MK_CHECK_STR(t, b, "namgung namkung");
}

/* the generated spellings of layer (a), and the rule that what the user typed is High and what was generated is Medium */
static void t_latin(mk_test *t)
{
    mk_name_query q = query("홍길동", "Hong Gildong", NULL), q0 = query("홍길동", NULL, NULL), q2 = query("남궁민수", "Namgung Minsu", NULL), q3 = query("김영희", NULL, NULL);
    mk_name_ctx *c = ctx(&q, 1, 0, 0, 0, NULL, 0), *c0 = ctx(&q0, 1, 0, 0, 0, NULL, 0), *c2 = ctx(&q2, 1, 0, 0, 0, NULL, 0), *c3 = ctx(&q3, 1, 0, 0, 0, NULL, 0);
    want(t, c, "Hong Gildong", "Hong Gildong|H|a|latin");
    want(t, c, "Gildong Hong", "Gildong Hong|H|a|latin");
    want(t, c, "HONG Gil-dong", "HONG Gil-dong|H|a|latin");
    want(t, c, "HONG Gil Dong", "HONG Gil Dong|H|a|latin");
    want(t, c, "Hong, Gildong", "Hong, Gildong|H|a|latin");
    want(t, c, "Hong\nGildong", "Hong\nGildong|H|a|latin");
    want(t, c, "Hong Kil-dong", "Hong Kil-dong|M|a|latin_generated");        /* generated: g -> k */
    want(t, c, "Hong Gilsoon", "");                                            /* near miss */
    want(t, c, "Hong", "");
    want(t, c, "Gildong", "");
    want(t, c, "Honga Gildong", "");                                           /* a word boundary on both sides */
    want(t, c, "Hong Gildong Hong Gildong", "Hong Gildong|H|a|latin;Hong Gildong|H|a|latin");
    want(t, c, "Hong Gildong Hong", "Hong Gildong|H|a|latin");                 /* a word is not used by two hits */
    want(t, c0, "Gildong Hong", "Gildong Hong|M|a|latin_generated");          /* decision 0002: no Latin form typed, so every spelling is generated */
    want(t, c0, "HONG Gil-dong", "HONG Gil-dong|M|a|latin_generated");
    want(t, c2, "Namgung Minsu", "Namgung Minsu|H|a|latin");                   /* a compound surname */
    want(t, c3, "Kim Young-hee", "Kim Young-hee|M|a|latin_generated");        /* young and hee are listed variants, the RR is yeong-hui */
    want(t, c3, "Gim Yeong Hui", "Gim Yeong Hui|M|a|latin_generated");
    want(t, c3, "Gim Young-hee", "Gim Young-hee|M|a|latin_generated");
    mk_name_ctx_free(c); mk_name_ctx_free(c0); mk_name_ctx_free(c2); mk_name_ctx_free(c3);
}

/* ---------------------------------------------------------------- layer (a) */

static void t_boundary(mk_test *t)
{
    mk_name_query q = query("홍길동", "Hong Gildong", "洪吉童");
    mk_name_ctx *c = ctx(&q, 1, 0, 0, 0, NULL, 0);
    want(t, c, "홍길동", "홍길동|H|a|exact");
    want(t, c, "홍 길 동", "홍 길 동|H|a|spaced");
    want(t, c, "홍길 동", "홍길 동|H|a|spaced");
    want(t, c, "홍길\n동", "홍길\n동|H|a|spaced");
    want(t, c, "홍\n길동", "홍\n길동|H|a|spaced");
    want(t, c, "홍길동님", "홍길동|H|a|suffix");
    want(t, c, "홍길동 대표이사", "홍길동|H|a|exact");
    want(t, c, "홍길동 귀하", "홍길동|H|a|exact");
    want(t, c, "홍길동과장님", "홍길동|H|a|suffix");                               /* a suffix chain attached */
    want(t, c, "홍길동 과장님께서", "홍길동|H|a|exact");
    want(t, c, "홍길동은", "홍길동|H|a|particle");
    want(t, c, "홍길동에게", "홍길동|H|a|particle");
    want(t, c, "홍길동님께서는", "홍길동|H|a|suffix");
    want(t, c, "홍길동(인)", "홍길동|H|a|exact");
    want(t, c, "홍길동은 / 홍길동의 / 홍길동에게", "홍길동|H|a|particle;홍길동|H|a|particle;홍길동|H|a|particle");
    want(t, c, "홍길동전", "홍길동|L|a|embedded");                                  /* inside a longer word: Low, and the mark is the name */
    want(t, c, "김홍길동", "홍길동|L|a|embedded");
    want(t, c, "대표 홍길동", "홍길동|H|a|exact");
    want(t, c, "홍길순", "");
    want(t, c, "홍보팀", "");
    want(t, c, "洪吉童", "洪吉童|H|a|alias");
    want(t, c, "홍길동\tHong", "홍길동|H|a|exact");
    {
        mk_norm m;                                                                /* NFD: conjoining jamo give the same hit */
        nr x;
        char got[200];
        mk_norm_init(&m);
        mk_norm_utf8(&m, "\xE1\x84\x92\xE1\x85\xA9\xE1\x86\xBC\xE1\x84\x80\xE1\x85\xB5\xE1\x86\xAF\xE1\x84\x83\xE1\x85\xA9\xE1\x86\xBC");
        MK_CHECK_INT(t, m.n, 3);                                                  /* nine jamo are three syllables */
        mk_norm_free(&m);
        nr_run(&x, "\xE1\x84\x92\xE1\x85\xA9\xE1\x86\xBC\xE1\x84\x80\xE1\x85\xB5\xE1\x86\xAF\xE1\x84\x83\xE1\x85\xA9\xE1\x86\xBC", c);
        desc(&x, got, sizeof got);
        MK_CHECK_STR(t, got, "홍길동|H|a|exact");
        nr_free(&x);
    }
    mk_name_ctx_free(c);
}

static void t_options(mk_test *t)
{
    mk_name_query q = query("홍길동", NULL, NULL), g = query("홍길동", NULL, NULL), s = query("홍길동", NULL, NULL);
    mk_name_ctx *c = ctx(&q, 1, 0, 0, 0, NULL, 0), *cg, *cs, *cm;
    g.given_only = 1; s.surname_title = 1;
    cg = ctx(&g, 1, 0, 0, 0, NULL, 0); cs = ctx(&s, 1, 0, 0, 0, NULL, 0); cm = ctx(&q, 1, 0, 0, 1, NULL, 0);
    want(t, c, "길동 씨", "");                                                    /* off by default */
    want(t, c, "홍 대표", "");
    want(t, cg, "길동 씨", "길동|M|a|given_only");
    want(t, cg, "홍길동 씨와 길동 씨", "홍길동|H|a|exact;길동|M|a|given_only");     /* the full name is not read twice */
    want(t, cg, "정길동전", "");                                                  /* a given name inside a word is not reported */
    want(t, cs, "홍 대표", "홍|L|a|surname_title");
    want(t, cs, "홍 과장님", "홍|L|a|surname_title");
    want(t, cs, "홍길동 대표", "홍길동|H|a|exact");
    want(t, cs, "홍 씨는", "홍|L|a|surname_title");
    want(t, cs, "홍보 대표", "");                                                 /* the surname must stand alone */
    want(t, cs, "홍 은 말했다", "");                                               /* a particle is not a title */
    want(t, cm, "홍길동님", "홍길동>홍길동님|H|a|suffix");                          /* 호칭·직함까지 가림 */
    want(t, cm, "홍길동 대표이사님께서", "홍길동>홍길동 대표이사님|H|a|exact");
    want(t, cm, "홍길동은", "홍길동|H|a|particle");                               /* a particle is never part of the mark */
    want(t, cm, "홍길동 (인)", "홍길동>홍길동 (인)|H|a|exact");
    want(t, cm, "홍길동", "홍길동|H|a|exact");
    mk_name_ctx_free(c); mk_name_ctx_free(cg); mk_name_ctx_free(cs); mk_name_ctx_free(cm);
}

/* ---------------------------------------------------------------- layers (b) and (c) */

static void t_context(mk_test *t)
{
    mk_name_ctx *c = ctx(NULL, 0, 1, 0, 0, NULL, 0);                              /* layer (b) alone */
    want(t, c, "성명: 김철수", "김철수|H|b|label");
    want(t, c, "담당자 이영희 과장", "이영희|H|b|label");
    want(t, c, "예금주\t박민수", "박민수|H|b|label");
    want(t, c, "신청인: 남궁민수", "남궁민수|M|b|label");
    want(t, c, "대표자: 허준", "허준|M|b|label");                                  /* two syllables */
    want(t, c, "최지우 귀하", "최지우|M|b|honorific");
    want(t, c, "정우성 드림", "정우성|M|b|honorific");
    want(t, c, "성명\n한지민", "한지민|M|b|label_above");                            /* the label alone in the cell above */
    want(t, c, "작성자: 김철수(인)", "김철수|H|b|label");
    want(t, c, "담당자:\n김철수", "김철수|H|b|label");                               /* the label ends the line */
    want(t, c, "김민수 과장이 검토하였다", "김민수|M|b|title");
    want(t, c, "김앤장 과장", "");                                                  /* a title needs both given-name syllables to be common ... */
    want(t, c, "김앤장 귀하", "김앤장|M|b|honorific");                                /* ... an honorific does not */
    want(t, c, "허준 귀하", "허준|M|b|honorific");                                    /* WP-2.3: an honorific names a person whatever the length of the name (it was "" in WP-1.5) */
    want(t, c, "김정훈님은", "김정훈|M|b|honorific");
    want(t, c, "김철수 (인)", "김철수|M|b|honorific");
    want(t, c, "성함 : 김철수", "김철수|H|b|label");                                 /* a space before the colon */
    want(t, c, "Name: 김철수", "김철수|H|b|label");
    want(t, c, "대표자: 독고영", "독고영|M|b|label");
    want(t, c, "대표자: 한국전력", "");                                              /* four syllables, one-syllable surname */
    want(t, c, "대표자: 한국전력공사", "");
    want(t, c, "수신: 신한은행", "");
    want(t, c, "담당자: 이사", "");                                                 /* stop list */
    want(t, c, "고객님 귀하", "");
    want(t, c, "이사회 귀중", "");
    want(t, c, "임대인: 주식회사 한솔", "");
    want(t, c, "성명: 정상화", "");
    want(t, c, "담당: 김앤장", "김앤장|M|b|label");                                  /* accepted false positives */
    want(t, c, "대표자: 이마트", "이마트|M|b|label");
    want(t, c, "현장 점검을 담당하고 하준영이 확인", "");                              /* a label must be followed by a separator; no trigger for 하준영 */
    want(t, c, "직원 조회 결과", "");                                               /* a two-syllable word after a label with only a space */
    want(t, c, "직원 허준 참석", "");                                               /* (a stop word is not the reason here: 허준 is a name) */
    want(t, c, "직원: 허준", "허준|M|b|label");                                     /* with a colon the two-syllable name is found */
    want(t, c, "Surname: 김철수", "");                                              /* the Latin label "name" needs a word boundary */
    want(t, c, "Name김철수", "");                                                   /* and the label needs a separator before the name */
    want(t, c, "예금주 | 박민수", "");                                              /* "|" is not a cell gap in a plain string */
    want(t, c, "계약자 하준영과 대리인 조민재는", "하준영|H|b|label;조민재|H|b|label");
    want(t, c, "신청인 서동혁은 서류를 제출", "서동혁|H|b|label");
    mk_name_ctx_free(c);
}

/* WP-2.3: the rules that the evaluation set (tools/mkeval_pii.py) asked for. Each line states the rule it covers; the set itself is judged by tests/suites/t_pii_eval.py. */
static void t_rules(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 0, 1, 0, NULL, 0);
    /* C20, weak label: a label followed by a space alone needs common given-name syllables after the surname and no modifier ending */
    want(t, b, "신청인 명의로 개설된 계좌", "");                                       /* 의 and 로 are not given-name syllables */
    want(t, b, "고객 민원을 접수한다", "");                                           /* 을 is not (the stem 민원 has two syllables: a weak label never takes it) */
    want(t, b, "작성자 연수를 이수한 후", "");
    want(t, b, "신청인 박서준 제출", "박서준|H|b|label");                               /* a name with common syllables passes */
    want(t, b, "신청인 박쿠민 제출", "박쿠민|L|b|label");                                /* a rare syllable inside the word: shown, Low, unchecked ... */
    want(t, b, "신청인 박서쿠 제출", "");                                              /* ... a rare syllable at the end after a space alone: not found (the price of the rule) ... */
    want(t, b, "신청인: 박서쿠", "박서쿠|M|b|label");                                  /* ... but a colon, a bracket, a cell gap or a line break keeps every candidate */
    want(t, b, "담당자(김민수)", "김민수|H|b|label");                                  /* a bracket opens the name */
    want(t, b, "신청인\t박서쿠", "박서쿠|M|b|label");
    /* modifier forms: a word that ends in 한, 할, 된, 될 or 함 is a verb or adjective unless a form says it is a name */
    want(t, b, "근로자 우수한 성과를 낸", "");
    want(t, b, "성명: 박수한", "박수한|H|b|label");
    want(t, cc, "우수한 성과 반영한 결과", "");
    /* verb forms: surname syllable plus an ending of two syllables or more, and stems that end in 다 */
    want(t, cc, "경우에 한하여 위하여 인하여 한한다 가진다", "");
    want(t, b, "성명: 주하", "주하|M|b|label");                                       /* one syllable after the surname is a name (서하, 지하) */
    want(t, b, "서하 귀하", "서하|M|b|honorific");
    /* open stems: a stop stem marked in the data also stops with a noun-forming suffix; a closed stop word does not */
    want(t, cc, "기준일 현재 가동률은 안내문과 연락처를 서명란에", "");
    want(t, cc, "이상일 이상훈", "이상일|L|c|sweep;이상훈|L|c|sweep");                  /* 이상 is closed: 이상일 and 이상훈 are names */
    want(t, b, "확인자 서명란에 날인", "");
    /* 1.1: the ordinary words and the addresses of a scanned contract */
    want(t, cc, "위 사람은 계약 내용을 확인하고 이 사람의 서명을", "");
    want(t, cc, "주소: 경기도 성남시 분당구 판교로 12", "");
    want(t, cc, "서울 마포구 월드컵로 101", "");
    want(t, cc, "마포구 월드컵로 101, 서울특별시 강동구", "");
    want(t, cc, "거주지\t성남시\t비고", "");                                      /* a city in a cell of its own */
    want(t, cc, "경기도\n시리얼 SN452907", "");
    want(t, cc, "담당 강동구 , 마포구", "강동구|L|c|sweep");
    want(t, cc, "강진구 이천구", "강진구|L|c|sweep;이천구|L|c|sweep");                     /* 강진 and 이천 have no 구: people */
    want(t, b, "서울 강진구 부장이", "강진구|M|b|title");
    want(t, cc, "오늘 강동구 모임에", "강동구|L|c|sweep");                                /* no address around it: still shown */
    want(t, cc, "대표를 김민수로 2020년에 바꾸고 서울 강동구 천호대로 7", "김민수|L|c|sweep");
    want(t, b, "성명: 조윤호 주민 등 록번호", "조윤호|H|b|label");                         /* the label of the number, taken apart by the recognition */
    want(t, b, "성명: 주민 연락처", "주민|M|b|label");
    want(t, b, "성명: 주민지", "주민지|H|b|label");
    /* labels: roles of people in forms and mail headers, and the job titles before a name */
    want(t, b, "간사: 황은정", "황은정|H|b|label");
    want(t, b, "참석자: 김지영, 박수빈", "김지영|H|b|label;박수빈|M|b|list");           /* the second name of a list */
    want(t, b, "김지영, 박수빈", "");                                                 /* a list needs the label at its head */
    want(t, b, "위원장 한상철", "한상철|H|b|label");
    want(t, b, "보낸 사람: 명서연", "명서연|H|b|label");
    want(t, b, "이사 선임을 결의", "");                                               /* a title before a stop word is nothing */
    want(t, b, "작성자 여보람", "여보람|H|b|label");                                   /* 람 is a given-name syllable since WP-2.3 */
    /* honorifics with two-syllable names, and the stop list that keeps them safe */
    want(t, b, "강영님", "강영|M|b|honorific");
    want(t, b, "감사합니다. 권석 올림", "권석|M|b|honorific");
    want(t, b, "육진님께서 요청", "육진|M|b|honorific");
    want(t, b, "고객님 귀하 정부 귀하", "");
    /* follow-up (the lead's held-out document): a compound surname written with a space is one name, and the mark covers both words */
    want(t, b, "황보 승현 귀하", "황보 승현|M|b|honorific");
    want(t, b, "제갈 윤 님", "제갈 윤|M|b|honorific");                                  /* a one-syllable given name */
    want(t, b, "성명: 남궁 민준", "남궁 민준|M|b|label");
    want(t, b, "선우 진 씨께 통지", "선우 진|M|b|honorific");
    want(t, b, "황보 지원 귀하", "황보 지원|M|b|honorific");                            /* 지원 is a stop word; the surname 황보 is not a word */
    want(t, b, "서문 지원 귀하", "");                                                 /* 서문 (preface) is a stop word: then the second word must not be one */
    want(t, b, "남궁 님", "남궁|M|b|honorific");                                      /* no merge with an honorific: the surname and its honorific, as before */
    want(t, b, "남궁 민준 부장 참석", "남궁 민준|M|b|title");                          /* a title after the spaced name */
    want(t, cc, "황보 승현 남궁 민준", "");                                            /* the sweep never reads the spaced form (no trigger) */
    /* follow-up: a list after a minutes label, with the separators of a list; every name is at least Medium and checked */
    want(t, b, "참석: 김지영, 박수빈 및 이도현", "김지영|H|b|label;박수빈|M|b|list;이도현|M|b|list");
    want(t, b, "배석: 한상철 / 오세훈", "한상철|H|b|label;오세훈|M|b|list");
    want(t, b, "불참: 장우진·정다은", "장우진|H|b|label;정다은|M|b|list");              /* the middle dot is a full stop in the stream */
    want(t, b, "서기: 이석, 박수빈", "이석|M|b|label;박수빈|M|b|list");
    want(t, b, "출석: 김지영 위원, 박서연 위원", "김지영|H|b|label;박서연|M|b|title");
    want(t, b, "참석: 김지영, 박쿠민", "김지영|H|b|label;박쿠민|M|b|list");                /* a list item needs only a name-like word, not three common syllables */
    want(t, b, "김지영, 박수빈", "");                                                 /* a list needs a name of layer b at its head */
    want(t, b, "참석: 김지영. 박수빈 확인", "김지영|H|b|label");                        /* a full stop with a space is a sentence, not a list */
    want(t, b, "참석: 김지영, 한도 설정", "김지영|H|b|label");
    want(t, b, "참석: 김지영, 우수한 성과", "김지영|H|b|label");                        /* a modifier is not a person */
    /* follow-up: a name in brackets with its title or its Latin rendering */
    want(t, b, "Kim Minji (김민지) 변호사", "김민지|M|b|bracket");
    want(t, b, "Prepared by Ok Seonyoung (옥선영)", "옥선영|M|b|bracket");
    want(t, b, "(김민지) 변호사", "김민지|M|b|bracket");
    want(t, b, "박정훈 (Park Junghoon) 이사", "박정훈|M|b|bracket");
    want(t, b, "박정훈 (Park Junghoon)", "박정훈|M|b|bracket");                         /* the rendering holds the surname */
    want(t, b, "박정훈 (Credit Desk) 이사", "박정훈|M|b|bracket");                      /* or a title follows the bracket */
    want(t, b, "Adjustment Plan (조정안)", "");                                       /* neither a title nor the surname in Latin */
    want(t, b, "Credit Desk (박정훈)", "");
    want(t, b, "조정안 (Adjustment Plan)", "");
    /* follow-up: a stop word plus one particle syllable that is a given-name syllable (이하 + 은) may be a name, where a form, an honorific or a bracket says so */
    want(t, b, "성명: 이하은", "이하은|H|b|label");
    want(t, b, "이하은 귀하", "이하은|M|b|honorific");
    want(t, b, "Haeun Lee (이하은)", "이하은|M|b|bracket");
    want(t, b, "신청인 이상은 그러하다", "");                                           /* a space alone is prose */
    want(t, cc, "이하은 이상은", "");                                                /* and the sweep never reads it */
    want(t, b, "이하는 이상은 같다", "");
    mk_name_ctx_free(b); mk_name_ctx_free(cc);
}

/* ---------------------------------------------------------------- WP-2.3b (carried C35, C38) */

/* C35, class 1: a name written one syllable at a time, with the guards that keep headings and enumerations out */
static void t_spaced(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 1, 1, 0, NULL, 0), *mk = ctx(NULL, 0, 1, 0, 1, NULL, 0);
    mk_name_query q = query("홍길동", NULL, NULL);
    mk_name_ctx *a = ctx(&q, 1, 1, 0, 0, NULL, 0);
    /* a closing mark, an honorific or a title after the syllables */
    want(t, b, "홍 길 동 드림", "홍 길 동|M|b|spaced");
    want(t, b, "은 지 호 (서명)", "은 지 호|M|b|spaced");
    want(t, b, "감사합니다. 박 서 준 올림", "박 서 준|M|b|spaced");
    want(t, b, "이 영 희 배상", "이 영 희|M|b|spaced");
    want(t, b, "홍 길 동 (인)", "홍 길 동|M|b|spaced");
    want(t, b, "홍 길 동 귀하", "홍 길 동|M|b|spaced");
    want(t, b, "홍 길 동 님", "홍 길 동|M|b|spaced");                                    /* 님 is a word of one syllable too */
    want(t, b, "홍 길 동 과장 검토", "홍 길 동|M|b|spaced");
    want(t, b, "허 준 드림", "허 준|M|b|spaced");                                       /* two syllables */
    want(t, b, "남 궁 민 수 드림", "남 궁 민 수|M|b|spaced");                              /* a compound surname */
    /* a label before them */
    want(t, b, "작성: 박 서 준", "박 서 준|H|b|spaced");
    want(t, b, "성명: 홍 길 동", "홍 길 동|H|b|spaced");
    want(t, b, "담당자 : 이 영 희 (인)", "이 영 희|H|b|spaced");
    want(t, b, "성 명 : 홍 길 동", "홍 길 동|H|b|spaced");                                /* the label spaced too */
    want(t, b, "신청인: 허 준", "허 준|M|b|spaced");                                    /* a form label reads a name of two syllables */
    want(t, b, "신청인 홍 길 동", "홍 길 동|M|b|spaced");                                  /* a space alone: three syllables and common given-name syllables */
    want(t, b, "신청인 허 준", "");                                                    /* ... and not two */
    want(t, b, "성명\n홍 길 동", "홍 길 동|M|b|spaced");                                  /* the cell above */
    /* no evidence, no name: headings, field labels, enumerations, running text */
    want(t, b, "계 약 서", "");
    want(t, b, "목 차", "");
    want(t, b, "신 청 서", "");
    want(t, b, "이 사 회 의 사 록", "");
    want(t, b, "서 명 (인)", "");                                                      /* 서명 is a word */
    want(t, b, "성 명", "");
    want(t, b, "이 름 (인)", "");                                                      /* a label is a word, not a name */
    want(t, b, "홍 길 동", "");                                                        /* a name with no cue is not read by layer (b) ... */
    want(t, cc, "홍 길 동", "");                                                       /* ... nor by the sweep */
    want(t, b, "가 나 다 라", "");
    want(t, b, "가 나 다 라 마", "");
    want(t, b, "성명: 가 나 다", "");                                                   /* 가 나 다 count things off, whatever stands before them */
    want(t, b, "일 이 삼 사 오 (인)", "");
    want(t, b, "김 이 박 최 정 귀하", "");                                               /* surnames in a row: 박 and 최 are not given-name syllables */
    want(t, b, "홍 길 동 은 서 울 에 서 근 무 합 니 다", "");                                /* letter-spaced prose is not a signature */
    want(t, b, "홍  길  동 드림", "홍 길 동|M|b|spaced");                                   /* the normaliser folds a run of spaces into one: the same as above */
    want(t, b, "홍 길 동\n드림", "");                                                  /* nor a line break */
    want(t, b, "대 표 이 사 홍 길 동 (인)", "홍 길 동|M|b|spaced");                          /* the label spaced, then the name: not 이 사 홍 길 (a window that leaves 동 behind) */
    want(t, b, "한 쿠 쿠 쿠 드림", "");                                                 /* a run of syllables that are no given-name syllables (a rare one three times) */
    want(t, b, "이 번 에 도 드림", "");                                                 /* an ordinary phrase: 이번 is a stop word and 에 도 are particles */
    want(t, b, "채 영 단 귀하", "");                                                    /* a group (채권단 the same), written one syllable at a time: not a person ... */
    want(t, b, "담당: 채 영 단", "채 영 단|H|b|spaced");                                  /* ... unless a label with a colon says that a person stands there */
    want(t, b, "이 하 나 드림", "");                                                    /* a run of syllables that count off (the price of the guard: a name made of them) */
    /* one hit per name, the mark covers every syllable and the spaces between; "호칭·직함까지 가림" extends it */
    want(t, mk, "홍 길 동 드림", "홍 길 동>홍 길 동 드림|M|b|spaced");
    want(t, b, "홍 길 동 드림 / 박 서 준 올림", "홍 길 동|M|b|spaced;박 서 준|M|b|spaced");
    /* a typed name keeps layer (a): the spaced form is High there and the rule of layer (b) does not repeat it */
    want(t, a, "홍 길 동 드림", "홍 길 동|H|a|spaced");
    mk_name_ctx_free(b); mk_name_ctx_free(cc); mk_name_ctx_free(mk); mk_name_ctx_free(a);
}

/* C35, class 2: a role, an office or a unit between a label and a name; a person field named by its ending */
static void t_role(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 1, 1, 0, NULL, 0);
    want(t, b, "참조: 준법감시인 서지후", "서지후|M|b|label");                              /* the lead's held-out line: Low before */
    want(t, b, "담당: 인프라투자팀 박서준", "박서준|M|b|label");
    want(t, b, "수신: 최고재무책임자 김민수", "김민수|M|b|label");
    want(t, b, "결재: 투자심사위원회 간사 한상철", "한상철|H|b|label");                       /* 간사 is a label of the list, directly before the name */
    want(t, b, "참조: 준법감시인 및 서지후", "");                                       /* a word that is no role in between: no chain */
    want(t, b, "보고: 법무지원실 육상우", "육상우|M|b|label");                              /* the field name is not in the label list: a colon is enough before a role word */
    want(t, b, "참조: 준법감시인 책임자 서지후", "서지후|M|b|label");                       /* two role words */
    want(t, b, "참조: 준법감시인 서지후 (인)", "서지후|M|b|label");
    want(t, b, "참조 인프라투자팀 박서준", "");                                          /* a space alone before the role word is not a form ... */
    want(t, b, "참조 준법감시인 서지후", "서지후|M|b|label");                              /* ... but a word that ends in 인 is a weak label of its own (and 서지후 has common syllables) */
    want(t, b, "참조: 준법감시인 정보", "");                                            /* the word after the role must be a name: 정보 is a stop word ... */
    want(t, b, "참조: 준법감시인 한도", "");                                            /* ... and so is 한도 */
    want(t, b, "참조: 준법감시인 우수한", "");                                          /* a modifier is no name */
    want(t, b, "수신: 주식회사 한솔", "");                                              /* a company is not a role: 사 after 회 */
    want(t, b, "수신: 재단법인 한솔", "");                                              /* nor 법인 */
    want(t, b, "임대인: 주식회사 한솔", "");                                            /* design N-N16 */
    want(t, cc, "참조: 준법감시인 서지후", "서지후|M|b|label");                           /* one hit, by layer (b) only */
    /* a person field named by its ending (자, 인) */
    want(t, b, "발표자: 김기영", "김기영|H|b|label");
    want(t, b, "발표자 김기영", "김기영|M|b|label");                                      /* with a space alone it is a weak label: common given-name syllables needed; Medium, the word is no entry of the list */
    want(t, b, "작성자 김기영", "김기영|H|b|label");                                      /* an entry of the list: High as before */
    want(t, b, "보고자: 윤서쿠", "윤서쿠|M|b|label");
    want(t, b, "보고자 윤서쿠 제출", "");
    want(t, b, "관리인 조정안을 제출한다", "");                                          /* a case particle on the word after a weak label of this kind: a sentence */
    want(t, b, "발표자 김기영 팀장이 보고", "김기영|M|b|label");                           /* a title after the name: a form (the particle is on the title) */
    want(t, b, "재단법인: 한솔", "");                                                  /* not 법인 */
    want(t, b, "글상자: 홍길동", "");                                                  /* a text box is no person (상자), nor are letters, figures, an investment ... */
    want(t, b, "해외투자: 박서준", "");
    want(t, b, "한국전자: 이영희", "");
    want(t, b, "삼성투자자: 이영희", "이영희|H|b|label");                                 /* 투자자 is: 자 after 자 */
    want(t, b, "투자: 정상수", "");                                                    /* a word of two syllables is not an agent noun */
    want(t, b, "발표자 정보를 공유", "");                                               /* a stop word after it */
    mk_name_ctx_free(b); mk_name_ctx_free(cc);
}

/* C35, class 3: a company or a group is not a person: a word that ends in 사 단 측 팀 is read as a name only after a label with a colon */
static void t_org(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 0, 1, 0, NULL, 0);
    want(t, b, "차주사 대표", "");                                                     /* the lead's held-out line: a Medium name before */
    want(t, b, "차주사 대표이사 참석", "");
    want(t, b, "채권단 대표 귀하", "");
    want(t, b, "신탁사 귀하", "");
    want(t, b, "시행사 대표는 참석", "");
    want(t, b, "차주측 귀하", "");
    want(t, b, "채영단 귀하", "");                                                    /* no stop word in it: the ending alone (a group) */
    want(t, b, "정민사 대표이사", "");                                                 /* the same with 사 */
    want(t, b, "정민팀 귀하", "");
    want(t, b, "차주사는 서명", "");
    want(t, b, "시공사, 시행사 및 신탁사", "");
    want(t, cc, "차주사 정산", "");                                                     /* the sweep does not read them either */
    want(t, cc, "채권단 협의", "");
    want(t, b, "신청인 차주사 제출", "");                                               /* nor does a label with a space alone */
    want(t, b, "담당: 차주사", "");                                                   /* 차주 is a stop word and 사 makes a company of it, whatever stands before */
    want(t, b, "담당: 시행사", "시행사|M|b|label");                                       /* a colon says that a person stands there: 시행 is no stop word, the word is read */
    want(t, b, "담당\t시행사", "시행사|M|b|label");
    want(t, b, "시행사 대표", "");
    want(t, b, "고정비 대표", "");                                                    /* a stop word and a suffix of an amount or a cost: a common noun */
    want(t, b, "한도액 귀하", "");
    want(t, b, "지급금 귀하", "");
    want(t, b, "상환금은 매월", "");
    want(t, cc, "정산금 지급", "");
    want(t, b, "이상원 귀하", "이상원|M|b|honorific");                                    /* a name that begins with a stop word is still a name (이상원, 이상일) */
    want(t, b, "이상일 대표", "이상일|M|b|title");
    want(t, b, "이상훈 대표", "이상훈|M|b|title");                                       /* a person with a title is unchanged */
    want(t, b, "박서준 귀하", "박서준|M|b|honorific");
    want(t, b, "정다은님", "정다은|M|b|honorific");
    mk_name_ctx_free(b); mk_name_ctx_free(cc);
}

/* C38: word spaces that the page implies by position. The stream has none; flags[i] says that the page has a boundary before entry i. The name tokeniser reads it as a space; the match is
 * mapped back to the stream's own positions, which never hold the space. */
static int flag_brk(const void *user, int i) { return ((const unsigned char *)user)[i]; }

static int want_split(mk_test *t, const mk_name_ctx *c, const char *in, const int *at, int nat, const char *expect)
{
    mk_norm m;
    mk_pii_stream st;
    mk_pii_ml ml;
    unsigned char *fl;
    nr x;
    char got[600];
    int k, ok;
    memset(&ml, 0, sizeof ml);
    mk_pii_string_stream(&m, in);
    mk_pii_stream_of(&m, &st);
    fl = (unsigned char *)calloc((size_t)m.n + 2, 1);
    for (k = 0; k < nat; k++) fl[at[k]] = 1;
    st.brk = flag_brk; st.user = fl;
    mk_pii_name_scan(&st, c, &ml);
    memset(&x, 0, sizeof x);
    x.n = m; x.ml = ml;
    desc(&x, got, sizeof got);
    ok = strcmp(got, expect) == 0;
    ckf(t, ok, "split \"%.40s\": got \"%.150s\", want \"%.150s\"", in, got, expect);
    mk_pii_ml_free(&ml); mk_norm_free(&m); free(fl);
    return ok;
}

static void t_split(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 1, 1, 0, NULL, 0), *mk = ctx(NULL, 0, 1, 0, 1, NULL, 0);
    mk_name_query q = query("홍길동", NULL, NULL);
    mk_name_ctx *a = ctx(&q, 1, 0, 0, 0, NULL, 0);
    /* a label glued to a name: 작성자홍길동 (the lead's held-out slides) */
    { int f[] = { 3 }; want_split(t, b, "작성자홍길동", f, 1, "홍길동|H|b|label"); }
    want(t, b, "작성자홍길동", "");                                                     /* the same text with no boundary: one word, no name (the stream is unchanged) */
    { int f[] = { 2 }; want_split(t, b, "담당박서준과장", f, 1, "박서준|H|b|label"); }
    { int f[] = { 2, 5 }; want_split(t, b, "담당박서준과장", f, 2, "박서준|H|b|label"); }           /* a boundary before the title too */
    { int f[] = { 2 }; want_split(t, b, "수신홍길동귀하", f, 1, "홍길동|H|b|label"); }
    want(t, b, "홍길동님께서 회의", "홍길동|M|b|honorific");                                 /* the same words with real spaces */
    want(t, b, "박서준 과장은", "박서준|M|b|title");
    /* a name before a title, glued to the word before it */
    { int f[] = { 4 }; want_split(t, b, "보고서이영희과장", f, 1, ""); }                              /* 이영희 + 과장: but a word before: 보고서 + 이영희과장 */
    { int f[] = { 3, 6 }; want_split(t, b, "보고서이영희과장", f, 2, "이영희|M|b|title"); }
    /* the sweep and the particles: 박서준이 작성한 */
    { int f[] = { 2 }; want_split(t, cc, "보고박서준이", f, 1, "박서준|L|c|sweep"); }
    /* a name spaced by position, one syllable at a time: tracking, a distributed cell */
    { int f[] = { 1, 2, 3 }; want_split(t, b, "홍길동드림", f, 3, "홍길동|M|b|spaced"); }
    { int f[] = { 3 }; want_split(t, b, "작성:홍길동", f, 1, "홍길동|H|b|label"); }                  /* a boundary after the colon: the colon is not a Hangul syllable, nothing is inserted */
    /* a typed name: 홍길동 inside 작성자홍길동 is a word of its own once the boundary is known */
    { int f[] = { 3 }; want_split(t, a, "작성자홍길동", f, 1, "홍길동|H|a|exact"); }
    want(t, a, "작성자홍길동", "홍길동|L|a|embedded");
    /* a boundary that is not between two Hangul syllables changes nothing */
    { int f[] = { 2, 3, 4 }; want_split(t, b, "성명: 홍길동", f, 3, "홍길동|H|b|label"); }
    /* heading and decoys on a page of position-spaced words */
    want(t, b, "차주사대표는", "");
    { int f[] = { 3 }; want_split(t, b, "차주사대표", f, 1, ""); }
    { int f[] = { 2 }; want_split(t, b, "이사회결의", f, 1, ""); }
    mk_name_ctx_free(b); mk_name_ctx_free(cc); mk_name_ctx_free(mk); mk_name_ctx_free(a);
}

/* random streams with random boundaries: no crash, every match inside the stream, the mark never shorter than the match, and never on an inserted space */
static void t_fuzz_split(mk_test *t)
{
    static const char *const alpha[] = { "홍", "길", "동", "김", "철", "수", "이", "은", "님", "과", "장", "성", "명", "대", "표", "자", "남", "궁", "서", "문", "드", "림", " ", ":", "\n", "\t", "(", ")", "인" };
    mk_name_query q = query("홍길동", NULL, NULL);
    mk_name_ctx *c;
    unsigned rnd = 777u;
    int it, bad = 0, found = 0;
    c = ctx(&q, 1, 1, 1, 1, NULL, 0);
    for (it = 0; it < 3000; it++) {
        char s[400];
        size_t w = 0;
        int k, len = 1 + (int)(rnd % 60u);
        mk_norm m;
        mk_pii_stream st;
        mk_pii_ml ml;
        unsigned char fl[600];
        memset(&ml, 0, sizeof ml);
        for (k = 0; k < len && w + 8 < sizeof s; k++) {
            rnd = rnd * 1664525u + 1013904223u;
            w += (size_t)snprintf(s + w, sizeof s - w, "%s", alpha[(rnd >> 8) % (sizeof alpha / sizeof alpha[0])]);
        }
        mk_pii_string_stream(&m, s);
        mk_pii_stream_of(&m, &st);
        memset(fl, 0, sizeof fl);
        for (k = 1; k < m.n && k < 599; k++) { rnd = rnd * 1664525u + 1013904223u; fl[k] = (unsigned char)(((rnd >> 12) & 3u) == 0); }
        st.brk = flag_brk; st.user = fl;
        mk_pii_name_scan(&st, c, &ml);
        for (k = 0; k < ml.n; k++) {
            const mk_pii_m *mt = &ml.a[k];
            if (mt->begin < 0 || mt->begin >= mt->end || mt->end > m.n || mt->mb < 0 || mt->mb > mt->begin || mt->me < mt->end || mt->me > m.n || !mt->norm[0] || !mt->layer || !mt->variant) bad++;
            found++;
        }
        mk_pii_ml_free(&ml); mk_norm_free(&m);
    }
    ckf(t, bad == 0 && found > 100, "3000 random streams with random boundaries: %d matches, %d out of range or malformed", found, bad);
    mk_name_ctx_free(c);
}

/* a column of names under a label: every cell is checked against the label at the head of its column */
static void t_column(mk_test *t)
{
    mk_name_ctx *c = ctx(NULL, 0, 1, 0, 0, NULL, 0);
    want(t, c, "성명\t소속\t연락처\n유성민\t투자관리팀\t010-3344-5566\n홍서윤\t리스크관리팀\t010-7788-9900\n임재원\t준법감시팀\t02-345-6789",
         "유성민|M|b|label_above;홍서윤|M|b|label_above;임재원|M|b|label_above");
    want(t, c, "소속\t성명\n투자관리팀\t유성민\n준법감시팀\t임재원", "유성민|M|b|label_above;임재원|M|b|label_above");   /* the second column */
    want(t, c, "성명:\t소속\n김철수\t투자팀", "김철수|M|b|label_above");               /* a colon after the label in the header cell */
    want(t, c, "소속\t성명\n투자관리팀\t유성민", "유성민|M|b|label_above");
    want(t, c, "구분\t금액\n유동성\t이상수", "");                                       /* the cell above is not a label */
    want(t, c, "성명\t소속\n투자팀\t유성민", "");                                       /* the name is in the other column */
    want(t, c, "성명\n한지민\n금융투자팀 소속", "한지민|M|b|label_above");
    /* 1.1: a list of any length. The sixth name and those after it were only the sweep's (Low), or nobody's when a syllable is not a common one */
    want(t, c, "번호\t성명\n1\t김민수\n2\t이서연\n3\t박쿠민\n4\t최은영\n5\t정우성\n6\t강하늘\n7\t임꺽정\n8\t윤슬\n9\t한뫼",
         "김민수|M|b|label_above;이서연|M|b|label_above;박쿠민|M|b|label_above;최은영|M|b|label_above;정우성|M|b|label_above;강하늘|M|b|label_above;임꺽정|M|b|label_above;윤슬|M|b|label_above;한뫼|L|b|label_above");
    want(t, c, "번호\t성명\n1\t김민수\n2\t이빛나라\n3\t박지훈\n4\t미정\n5\t-\n6\t최은영", "김민수|M|b|label_above;박지훈|M|b|label_above;최은영|M|b|label_above");      /* a cell or two of the list that hold no name */
    want(t, c, "번호\t성명\n1\t김민수\n2\t-\n3\t-\n4\t-\n5\t최은영", "김민수|M|b|label_above");                                                                   /* three, and the column is over */
    want(t, c, "번호\t담당\n1\t김민수\n2\t이빛나라\n3\t박지훈", "김민수|M|b|label_above");                                                                         /* a role: the first cell that holds something else ends it, as before */
    want(t, c, "성명\t소속\n김민수\t투자팀\n구분\t금액\n조정안\t백만원", "김민수|M|b|label_above");                                                                 /* the next table: no digit beside its header */
    want(t, c, "번호\t성명\n1\t최뿔\n2\t김두한\n3\t합계", "최뿔|L|b|label_above;김두한|M|b|label_above");                                                             /* what the tables of syllables do not know, under a label that says "name" */
    {
        static char in[40000], out[60];
        nr x;
        size_t w = (size_t)sprintf(in, "성명\t번호");
        int k, all = 1;
        for (k = 0; k < 1500; k++) w += (size_t)sprintf(in + w, "\n박쿠민\t%d", k + 1);
        nr_run(&x, in, c);
        for (k = 0; k < x.ml.n; k++) if (x.ml.a[k].conf != MK_CONF_MEDIUM) all = 0;
        snprintf(out, sizeof out, "%d %d", x.ml.n, all);
        MK_CHECK_STR(t, out, "1500 1");
        nr_free(&x);
    }
    mk_name_ctx_free(c);
}

static void t_sweep(mk_test *t)
{
    mk_name_ctx *c = ctx(NULL, 0, 0, 1, 0, NULL, 0), *none = ctx(NULL, 0, 0, 0, 0, NULL, 0), *both = ctx(NULL, 0, 1, 1, 0, NULL, 0);
    want(t, c, "박서준이 작성한 보고서", "박서준|L|c|sweep");
    want(t, c, "한지민", "한지민|L|c|sweep");
    want(t, c, "정다은이 주도하여", "정다은|L|c|sweep");                               /* 은 is a particle and the last syllable of a name: the longer stem wins */
    want(t, c, "한서준과 이하윤이 검토", "한서준|L|c|sweep;이하윤|L|c|sweep");
    want(t, c, "조정안", "조정안|L|c|sweep");                                        /* accepted false positive of layer (c) */
    want(t, c, "황보민서는 참석", "황보민서|L|c|sweep");                               /* four syllables with a compound surname */
    want(t, c, "선순위 대출", "");
    want(t, c, "이자율 상승", "");
    want(t, c, "정기적으로 점검", "");                                               /* 적 is not a given-name syllable */
    want(t, c, "지정된 일자", "");                                                  /* neither is 된 */
    want(t, c, "전환사채, 신주인수권, 조기상환", "");
    want(t, c, "우선주", "");
    want(t, c, "한국전력", "");
    want(t, c, "모형을 검토", "");                                                  /* a particle syllable is not a given-name syllable (을) */
    want(t, c, "부장은 참석", "");                                                  /* a title is a word, not a name */
    want(t, c, "유효한 계약", "");                                                  /* a stop word with an ending of a 하다 word */
    want(t, c, "지원하는 업무", "");
    want(t, c, "예금주", "");                                                      /* a label is a word, not a name */
    want(t, c, "김철수 이영희", "김철수|L|c|sweep;이영희|L|c|sweep");
    want(t, none, "박서준 한지민", "");
    want(t, both, "성명: 김철수 박서준", "김철수|H|b|label;박서준|L|c|sweep");           /* a word is reported by one layer only */
    mk_name_ctx_free(c); mk_name_ctx_free(none); mk_name_ctx_free(both);
}

static void t_stop(mk_test *t)
{
    static const char *const extra[] = { "허준", "한솔", "abc", "홍" };          /* the user's own words: Hangul only, two to eight syllables */
    mk_name_ctx *c = ctx(NULL, 0, 1, 1, 0, NULL, 0), *x = ctx(NULL, 0, 1, 1, 0, extra, 4);
    uint32_t w[4] = { 0xD5C8u, 0xC900u, 0xC740u, 0 };                              /* 허준은 */
    uint32_t y[3] = { 0xC774u, 0xC0ACu, 0xD68Cu };                                /* 이사회 */
    want(t, c, "대표자: 허준", "허준|M|b|label");
    want(t, x, "대표자: 허준", "");                                                 /* "항상 제외" */
    want(t, x, "대표자: 허준은", "");
    want(t, x, "신청인: 김철수", "김철수|H|b|label");
    MK_CHECK_INT(t, mk_name_stopped(c, w, 3), 0);
    MK_CHECK_INT(t, mk_name_stopped(x, w, 3), 1);                                 /* a stop word and a particle */
    MK_CHECK_INT(t, mk_name_stopped(c, y, 3), 1);
    MK_CHECK_INT(t, mk_name_stopped(c, y, 2), 1);                                 /* 이사 */
    MK_CHECK_INT(t, mk_name_stopped(c, y + 1, 2), 1);                             /* 사회: a label of the minutes since the follow-up, so a stop word */
    MK_CHECK_INT(t, mk_name_stopped(c, w + 0, 2), 0);                             /* 허준 is not */
    mk_name_ctx_free(c); mk_name_ctx_free(x);
}

/* 1.1: words for the people of a document and words of forms: not listed, with a particle neither; a word whose last two syllables are a given name that people have is still shown, not ticked */
static void t_words(mk_test *t)
{
    static const char *const no[] = { "소비자", "신고자", "권리자", "권한자", "배우자", "장애인", "조사원", "봉사자", "지배인", "추천인", "한국인", "어린이", "조건부", "문서명", "서류명", "주소지", "채용시", "방송국", "안전모", "장학금",
                                      "왕복표", "길이가", "엄마가", "소비자는", "권리자에게", "어린이의", "배우자와" };
    static const char *const yes[] = { "이용자", "구성원", "지원자", "임원진", "하수인", "고용주" };
    mk_name_ctx *c = ctx(NULL, 0, 1, 1, 0, NULL, 0);
    char w[80];
    size_t i;
    for (i = 0; i < sizeof no / sizeof *no; i++) { snprintf(w, sizeof w, "그리고 %s 서류를 낸다", no[i]); want(t, c, w, ""); }
    for (i = 0; i < sizeof yes / sizeof *yes; i++) { char e[60]; snprintf(w, sizeof w, "그리고 %s 서류를 낸다", yes[i]); snprintf(e, sizeof e, "%s|L|c|sweep", yes[i]); want(t, c, w, e); }
    want(t, c, "추천인 성명: 이서연", "이서연|H|b|label");                                /* the word before a name does not hide it */
    want(t, c, "배우자 이서연", "이서연|M|b|label");
    mk_name_ctx_free(c);
}

/* 1.1: words of legal language that a tester found in the list of names (손해, 하여금, 사사건 of a wrapped 형사사건); both layers on, as in the program */
static void t_legal(mk_test *t)
{
    static const char *const own[] = { "조세" };
    static const char *const nouns[] = { "조세는", "조세가", "조세도", "조세의", "조세를", "조세와" };
    static const char *const names[] = { "조세은", "고소은", "전세은", "기소은", "여지은", "손해은", "원고은", "이송이", "이용자" };       /* real names that begin like a noun: swept as before */
    mk_name_ctx *both = ctx(NULL, 0, 1, 1, 0, NULL, 0), *x = ctx(NULL, 0, 1, 1, 0, own, 1);
    size_t i;
    /* 배상 closes a letter, so 손해 before it was read through the honorific rule */
    want(t, both, "손해배상", "");
    want(t, both, "손해배상을 청구한다", "");
    want(t, both, "손해 배상", "");
    want(t, both, "손해 배상 청구", "");
    want(t, both, "손해를 입었다", "");
    want(t, both, "손해가 발생", "");
    want(t, both, "손해도 크다", "");
    want(t, both, "피해배상", "");
    want(t, both, "국가배상", "");
    want(t, both, "피해자", "");
    want(t, both, "원고는", "");
    want(t, both, "원고가 주장한다", "");
    want(t, both, "피고인", "");
    want(t, both, "조세가 부과된다", "");
    want(t, both, "위약금 배상 책임을 진다", "");
    /* a surname syllable and two common given-name syllables: the sweep */
    want(t, both, "갑으로 하여금 이행하게 한다", "");
    want(t, both, "형사사건", "");                                                    /* control: the whole word is no name */
    /* agreement entries ("조세~"): a noun that ends in a vowel takes no 은, so 조세은 is judged as a name; every other particle leaves the noun stopped */
    for (i = 0; i < sizeof nouns / sizeof *nouns; i++) {
        uint32_t w[8];
        const char *p = nouns[i];
        int n = 0;
        while (n < 8 && (w[n] = mk_utf8_next(&p)) != 0) n++;
        MK_CHECK_INT(t, mk_name_stopped(both, w, n), 1);
    }
    for (i = 0; i < sizeof names / sizeof *names; i++) {
        char expect[64];
        snprintf(expect, sizeof expect, "%s|L|c|sweep", names[i]);
        want(t, both, names[i], expect);
    }
    want(t, both, "성명: 진실", "진실|M|b|label");
    want(t, both, "성명: 이용자", "이용자|H|b|label");
    /* the same with what may follow a name behind the 은 이 을 */
    want(t, both, "조세은이", "조세은|L|c|sweep");
    want(t, both, "조세은에게", "조세은|L|c|sweep");
    want(t, both, "조세은을", "조세은|L|c|sweep");
    want(t, both, "고소은에게", "고소은|L|c|sweep");
    want(t, both, "전세은이", "전세은|L|c|sweep");
    want(t, both, "원고은을", "원고은|L|c|sweep");
    /* ... but not an ending of the noun or another noun */
    want(t, both, "조세이다", "");
    want(t, both, "경우이므로", "");
    want(t, both, "피해은행", "");
    want(t, both, "조세이론", "");
    /* words that were stop words already, as labels of a form, keep that: no agreement rule for them */
    want(t, both, "감사은", "");
    want(t, both, "사회은", "");
    want(t, both, "심의은", "");
    want(t, x, "조세은", "");                                                          /* the person's own "항상 제외" word still applies */
    mk_name_ctx_free(both); mk_name_ctx_free(x);
}

/* 1.1: 배상 closes a letter (홍길동 배상) and is also the word for damages. It is an honorific only at the end of its line, and then a word of two syllables before it is shown, Low, unchecked, when nothing else says that it is a name */
static void t_damages(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *both = ctx(NULL, 0, 1, 1, 0, NULL, 0);
    want(t, b, "홍길동 배상", "홍길동|M|b|honorific");
    want(t, b, "홍길동 배상\n다음", "홍길동|M|b|honorific");
    want(t, b, "홍길동 배상 (인)", "홍길동|M|b|honorific");
    want(t, b, "허준 배상", "허준|L|b|honorific");
    want(t, b, "허준 배상\n다음", "허준|L|b|honorific");
    want(t, b, "허준 배상\t2024", "허준|L|b|honorific");                                 /* a cell gap ends the line too */
    want(t, b, "허준 배상 (인)", "허준|L|b|honorific");
    want(t, b, "허준배상", "허준|L|b|honorific");                                      /* glued to the word */
    want(t, b, "허준 님", "허준|M|b|honorific");
    want(t, b, "허준 귀하", "허준|M|b|honorific");
    want(t, b, "허준님 배상", "허준|M|b|honorific");                                    /* another honorific beside it */
    want(t, b, "허준님 배상 책임", "허준|M|b|honorific");
    want(t, b, "허준 (인)", "허준|M|b|honorific");
    want(t, b, "성명: 허준 배상", "허준|M|b|label");                                    /* a label is evidence of its own */
    want(t, b, "참석: 김지영, 허준 배상", "김지영|H|b|label;허준|M|b|honorific");       /* and so is a list */
    /* one full stop may follow the closing */
    want(t, b, "홍길동 배상.", "홍길동|M|b|honorific");
    want(t, b, "허준 배상.", "허준|L|b|honorific");
    /* 배상 that goes on into its sentence names nobody */
    want(t, b, "위약금 배상. 다음 조항", "");
    want(t, b, "허준 배상. 다음 조항", "");
    want(t, b, "허준 배상을 청구", "");
    want(t, b, "허준배상을 청구", "");
    want(t, b, "허준 배상 책임을 진다", "");
    want(t, b, "(허준) 배상 책임", "");
    want(t, b, "김민수 배상 책임을 진다", "");
    want(t, both, "김민수 배상 책임을 진다", "김민수|L|c|sweep");                        /* listed as the sweep lists any bare name */
    mk_name_ctx_free(b); mk_name_ctx_free(both);
}

/* 1.1: Korean lines wrap at any syllable. A word of legal language that a line break cut (형 | 사사건) is not swept */
static void t_wrap(mk_test *t)
{
    mk_name_ctx *both = ctx(NULL, 0, 1, 1, 0, NULL, 0);
    want(t, both, "형\n사사건의 경우", "");
    want(t, both, "형\n사사건", "");
    want(t, both, "지체\n상금은", "");                                                 /* 지체상금: a first piece of two syllables */
    /* controls: no stop word runs across the break */
    want(t, both, "금 1,000,000 원\n장민호에게 지급한다", "장민호|L|c|sweep");           /* 원장 does, but 민호 is no ending */
    want(t, both, "금 1,000,000 원\n장하은에게 지급한다", "장하은|L|c|sweep");           /* 원장 takes one syllable of the second line only, though 하 and 은 pass as endings */
    want(t, both, "손해\n이가은", "이가은|L|c|sweep");                                  /* 손해 ends at the break; 이 가 은 would each pass as a particle */
    want(t, both, "형,\n사사건", "사사건|L|c|sweep");                                   /* the line does not end in the word */
    want(t, both, "형\t사사건", "사사건|L|c|sweep");                                    /* a cell gap is no line break */
    /* controls: layer (b) is not touched */
    want(t, both, "신청인\n이도은", "이도은|M|b|label_above");
    want(t, both, "채무자는\n홍길동은 다음과 같이", "홍길동|L|c|sweep");                  /* (the sweep's, and kept: nothing runs across) */
    want(t, both, "형\n사사건 귀하", "사사건|M|b|honorific");
    want(t, both, "형\n사사건 대표", "사사건|M|b|title");
    mk_name_ctx_free(both);
}

/* the generated tables: what the matcher relies on */
static void t_tables(mk_test *t)
{
    int i, ok = 1, j;
    MK_CHECK(t, mk_nm_n_stops > 150 && mk_nm_n_labels > 40 && mk_nm_n_tails > 50 && mk_nm_n_compound == 8);
    for (i = 1; i < mk_nm_n_stops && ok; i++) {                                   /* binary search needs the order */
        uint32_t w[8];
        for (j = 0; j < mk_nm_stops[i].n; j++) w[j] = 0xAC00u + mk_nm_stops[i].s[j];
        ok = mk_nm_stops[i - 1].n > 0 && mk_name_stopped(NULL, w, mk_nm_stops[i].n) == 1;
    }
    MK_CHECK(t, ok);
    for (i = 1; i < mk_nm_n_labels; i++) MK_CHECK(t, mk_nm_labels[i - 1].n >= mk_nm_labels[i].n);      /* the longest label is tried first */
    for (i = 1; i < mk_nm_n_tails; i++) MK_CHECK(t, mk_nm_tails[i - 1].n >= mk_nm_tails[i].n);
    MK_CHECK(t, (mk_nm_surname_bits[(0xAE40u - 0xAC00u) >> 3] >> ((0xAE40u - 0xAC00u) & 7) & 1) == 1);       /* 김 is U+AE40 */
    MK_CHECK(t, (mk_nm_given_bits[(0xC801u - 0xAC00u) >> 3] >> ((0xC801u - 0xAC00u) & 7) & 1) == 0);         /* 적 is not a given-name syllable */
    MK_CHECK(t, (mk_nm_given_bits[(0xB41Cu - 0xAC00u) >> 3] >> ((0xB41Cu - 0xAC00u) & 7) & 1) == 0);         /* 된 neither */
}

/* random streams over the alphabet of the layers: no crash, every match inside the stream, the mark never shorter than the match */
static void t_fuzz(mk_test *t)
{
    static const char *const alpha[] = { "홍", "길", "동", "김", "철", "수", "이", "은", "님", "과", "장", "성", "명", "대", "표", "자", "남", "궁", "서", "문", " ", " ", ":", ")", "(", "인",
                                         "\n", "\t", "H", "o", "n", "g", "l", "d", "-", ",", ".", "G", "i", "洪", "吉", "童", "예", "금", "주" };
    mk_name_query q[2] = { query("홍길동", "Hong Gildong", "洪吉童"), query("남궁철수", NULL, NULL) };
    mk_name_ctx *c;
    unsigned rnd = 12345u;
    int it, bad = 0, found = 0;
    q[0].given_only = 1; q[0].surname_title = 1;
    c = ctx(q, 2, 1, 1, 1, NULL, 0);
    for (it = 0; it < 3000; it++) {
        char s[400];
        size_t w = 0;
        int k, len = 1 + (int)(rnd % 70u);
        nr x;
        for (k = 0; k < len && w + 8 < sizeof s; k++) {
            rnd = rnd * 1664525u + 1013904223u;
            w += (size_t)snprintf(s + w, sizeof s - w, "%s", alpha[(rnd >> 8) % (sizeof alpha / sizeof alpha[0])]);
        }
        nr_run(&x, s, c);
        for (k = 0; k < x.ml.n; k++) {
            const mk_pii_m *m = &x.ml.a[k];
            if (m->begin < 0 || m->begin >= m->end || m->end > x.n.n || m->mb != m->begin || m->me < m->end || m->me > x.n.n || !m->norm[0] || !m->layer || !m->variant) bad++;
            found++;
        }
        nr_free(&x);
    }
    ckf(t, bad == 0 && found > 200, "3000 random streams: %d matches, %d out of range or malformed", found, bad);
    mk_name_ctx_free(c);
}

/* ---------------------------------------------------------------- WP-2.3c (carried C69) */

/* As want(), through mk_pii_run_matchers with the given types (names beside numbers need the matchers of the numbers); only the names are described. */
static int want_run(mk_test *t, const mk_name_ctx *c, unsigned types, const char *in, const char *expect)
{
    nr x;
    mk_pii_cfg cfg;
    char got[600];
    int ok, i, j;
    memset(&x, 0, sizeof x);
    memset(&cfg, 0, sizeof cfg);
    cfg.names = c;
    mk_pii_string_stream(&x.n, in);
    mk_pii_stream_of(&x.n, &x.st);
    mk_pii_run_matchers(&x.st, &cfg, types, &x.ml);
    for (i = 0, j = 0; i < x.ml.n; i++) if (x.ml.a[i].type == MK_PII_NAME) x.ml.a[j++] = x.ml.a[i];        /* keep the names only */
    x.ml.n = j;
    desc(&x, got, sizeof got);
    ok = strcmp(got, expect) == 0;
    ckf(t, ok, "\"%.50s\": got \"%.150s\", want \"%.150s\"", in, got, expect);
    nr_free(&x);
    return ok;
}

#define T_NAMES   (1u << MK_PII_NAME)
#define T_ALL3    ((1u << MK_PII_NAME) | (1u << MK_PII_RRN) | (1u << MK_PII_PHONE))

/* class 1: the names of an approval grid (결재란, 협조란, 확인란) */
static void t_grid(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 1, 1, 0, NULL, 0);
    /* a row of roles, a row of names under it: the name is read when the cell above, in the same column, holds a role */
    want(t, b, "담당\t팀장\t상무\n윤재희\t백승우\t남도경", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");
    want(t, b, "기안\t승인\n차은솔\t피성호", "차은솔|M|b|label_above;피성호|M|b|label_above");                       /* the two-cell grid: 기안 and 협조 are roles of the list */
    want(t, b, "협조\t확인\n강민재\t허준", "강민재|M|b|label_above;허준|M|b|label_above");                       /* a name of two syllables too */
    want(t, b, "담당\n윤재희", "윤재희|M|b|label_above");                                                         /* a role and its name in one cell on two lines */
    want(t, b, "결재\t담당\t팀장\t상무\n윤재희\t백승우\t남도경", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");   /* a label to the left of the grid */
    want(t, b, "품 의 서\t담당\t팀장\t상무\n윤재희\t백승우\t남도경", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");   /* the title of the form shares the baseline of the roles */
    want(t, b, "담당\t팀장\t상무\n윤재희\t백승우\t남도경\n(인)\t(인)\t(인)\n12/21\t12/22\t12/22", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");   /* stamps and dates are not names */
    want(t, b, "담당\t팀장\n윤재희\t백승우\n2026.12.21\t2026.12.21", "윤재희|M|b|label_above;백승우|M|b|label_above");
    want(t, b, "담 당\t팀 장\t상 무\n윤재희\t백승우\t남도경", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");        /* letter-spaced roles */
    want(t, b, "(담당)\t(팀장)\n윤재희\t백승우", "윤재희|M|b|label_above;백승우|M|b|label_above");                       /* roles in brackets or with a colon */
    want(t, b, "담당/팀장\t상무 전무\n윤재희\t백승우", "윤재희|M|b|label_above;백승우|M|b|label_above");                 /* a cell with two roles */
    want(t, b, "재무팀\t법무팀\t준법감시인\n윤재희\t백승우\t남도경", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");        /* the departments of a 협조란 */
    want(t, b, "담당\t팀장\n임재원\t김민석", "임재원|M|b|label_above;김민석|M|b|label_above");                           /* a name that ends like a post (원 석) is a name, not a role */
    want(t, b, "담당\t팀장\t상무\n윤재희 (인)\t백승우(인)\t남도경 인", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");   /* a name and its stamp in one cell */
    want(t, b, "담당\n윤재희\n(인)\n박서준", "윤재희|M|b|label_above");                                                      /* a stamp ends the column of names: what follows is no signer (the rework: a table that begins under a seal) */
    want(t, b, "담당\n윤재희\n박서준", "윤재희|M|b|label_above;박서준|M|b|label_above");                                      /* a column of names under one role */
    want(t, b, "Reviewed by\tApproved by\n윤재희\t백승우", "윤재희|M|b|label_above;백승우|M|b|label_above");              /* English roles */
    /* the second form: a row of names under a row of roles, whatever the positions: the roles hold a cell of the form's own title (품의서), the first name is not under a role by position */
    want(t, b, "품의서\t담당\t팀장\t상무\n윤재희\t백승우\t남도경", "윤재희|M|b|label_above;백승우|M|b|label_above;남도경|M|b|label_above");
    want(t, b, "결재\n담당\t팀장\n윤재희\t백승우", "윤재희|M|b|label_above;백승우|M|b|label_above");                        /* a lone label row between is passed over */
    want(t, b, "기안\t합의\t승인\n차은솔\t피성호\t남도경", "차은솔|M|b|label_above;피성호|M|b|label_above;남도경|M|b|label_above");
    want(t, b, "전결\t대결\t부서장\n차은솔\t피성호\t남도경", "차은솔|M|b|label_above;피성호|M|b|label_above;남도경|M|b|label_above");
want(t, b, "담당\t팀장\n(인)\t(인)\n윤재희\t백승우", "");                                                                  /* a stamp row or a date row between the roles and the names: the names are under the stamps (a table of other things that begins under a seal is no sign-off) */
    want(t, b, "담당\t팀장\n12/21\t12/22\n윤재희\t백승우", "");
    want(t, b, "담당\t팀장\n가결\t서명\n구분\t단가\n현금화\t조정안", "");                                                /* a cell with 서명 (a label before a name) holds a seal, not a role */
    want(t, b, "담당\t서명\n윤재희\t백승우", "윤재희|M|b|label_above");                                                  /* the second column is under the seal: not read */
    want(t, b, "담당\t팀장\n가결\t직인\n구분\t단가\n현금화\t조정안", "");                                                /* the case that showed it: a table under a row of states and seals */
    want(t, b, "결\t품의서\t담당\t팀장\n윤재희\t백승우", "윤재희|M|b|label_above;백승우|M|b|label_above");               /* the second form: a piece of the 결재 and the title of the form in the role row */
    /* guards */
    want(t, b, "소재지\t연락처\t담당\t팀장\n윤재희\t백승우", "");                                                   /* the names are not under the roles: two cells in the role row are no roles */
    want(t, b, "품의서\t담당\n윤재희", "");                                                                        /* a single role does not make a role row */
    want(t, b, "담당\t팀장\n윤재희\t백승우\t남도경", "윤재희|M|b|label_above;백승우|M|b|label_above");                   /* more names than roles: the third is under no role */
    want(t, b, "담당\t팀장\n(인)\t(인)", "");                                                                       /* a role row with no names under it */
    want(t, b, "담당\t팀장\n12/21\t12/22", "");
    want(t, b, "담당\t팀장\n-\t-", "");
    want(t, b, "담당\t팀장\t상무", "");                                                                             /* the roles themselves are no names */
    want(t, b, "금액\t기간\t비고\n윤재희\t백승우\t남도경", "");                                                      /* a header that is not made of roles */
    want(t, b, "담당 업무\t소요 기간\n윤재희\t3개월", "");                                                           /* "담당 업무" is not a role cell: another word is in it */
    want(t, b, "구분\t담당\n조정안\t윤재희", "윤재희|M|b|label_above");                                              /* the noun under 구분 is none; the second column is read */
    want(t, b, "담당\t팀장\n금액\t기간\n윤재희\t백승우", "");                                                           /* a header that is no role between the roles and the names stops the search */
    want(t, b, "담당\t팀장\n조정안은 검토 결과를 별첨한다.", "");                                                     /* a paragraph under a role row is no name */
    want(t, b, "담당\t팀장\n정산서\t계약서", "");                                                                    /* stop words */
    want(t, b, "담당\t팀장\t상무\n정상\t완료\t반려", "");                                                            /* the rework: approval states in the cells where the names go */
    want(t, b, "담당\t팀장\n전결\t대결", "");
    want(t, b, "담당\t팀장\n가결\t부결", "");
    want(t, b, "담당\t팀장\n보류\t계류", "");
    want(t, b, "담당\t팀장\n오픈\t승인", "");
    want(t, b, "담당\t팀장\n서명\t날인", "");
    want(t, b, "담당\t팀장\n기결\t공결", "기결|L|b|label_above;공결|L|b|label_above");                                  /* two syllables, no name of three beside them: shown, Low, unchecked */
    want(t, b, "담당\t팀장\n오픈 시스템\t양호", "");
    want(t, b, "담당\t팀장\n소프트\t오토", "");                                                                      /* no common given-name syllable in them: no name (nothing in a list knows 소프트 or 오토) */
    want(t, b, "담당\t팀장\n윤재희\t허준", "윤재희|M|b|label_above;허준|M|b|label_above");                              /* a two-syllable name beside a name of three is read */
    want(t, b, "담당\t팀장\n허준\t오세", "허준|L|b|label_above;오세|L|b|label_above");                                    /* the price: a row of two-syllable names under two roles is shown, Low */
    want(t, b, "담당\n강원", "");                                                                                  /* a place under a role */
    want(t, b, "담당\n허준", "허준|M|b|label_above");                                                                /* one header over a name: as before */
    want(t, b, "성명\n허준", "허준|M|b|label_above");
    want(t, b, "거래처\t매출처\n신세계\t이마트", "");                                                                /* 처 is a place (a column of companies), not a department of a grid */
    want(t, b, "연락처\t비고\n윤재희\t백승우", "");
    want(t, b, "담당\n한국전력", "");                                                                               /* four syllables, one-syllable surname */
    want(t, b, "담당\t팀장\n윤재희 외 2인\t백승우", "윤재희|M|b|label_above;백승우|M|b|label_above");                      /* a name and a count of others is a cell of names */
    want(t, b, "담당\t팀장\n윤재희 관련 서류\t백승우", "백승우|M|b|label_above");                                          /* other words in the cell: not a name cell */
    want(t, b, "담당 팀장 상무\n결재 윤재희 백승우 남도경", "윤재희|H|b|label;백승우|M|b|label_above;남도경|M|b|label_above");   /* narrow cells that run into one: a label first (it labels the first name), then the names */
    want(t, b, "성명\n한지민\n금융투자팀 소속", "한지민|M|b|label_above");                                             /* the old rule stands */
    want(t, b, "구분\t금액\n유동성\t이상수", "");
    /* the sweep still sees what the rule leaves alone, as Low */
    want(t, cc, "금액\t기간\n윤재희\t백승우", "윤재희|L|c|sweep;백승우|L|c|sweep");
    mk_name_ctx_free(b); mk_name_ctx_free(cc);
}

/* class 2: a person label with a qualifier before the colon */
static void t_qual(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 1, 1, 0, NULL, 0);
    want(t, b, "신청인 정보: 김하린", "김하린|H|b|label");
    want(t, b, "고객 성명: 백도윤", "백도윤|H|b|label");
    want(t, b, "계약자 인적사항: 진우람", "진우람|H|b|label");
    want(t, b, "대리인(성명): 허준", "허준|M|b|label");                                                             /* the qualifier in brackets, a name of two syllables */
    want(t, b, "피보험자 명: 남궁민수", "남궁민수|M|b|label");
    want(t, b, "신청인 정보 : 김하린", "김하린|H|b|label");                                                        /* a space before the colon */
    want(t, b, "작성자명: 최지우", "최지우|H|b|label");                                                            /* the qualifier attached to the label */
    want(t, b, "고객성명: 백도윤", "백도윤|H|b|label");
    want(t, b, "계약자 내역: 한지민", "한지민|H|b|label");
    want(t, b, "수익자 이름: 정우성", "정우성|H|b|label");
    want(t, b, "신청인 정보\t김하린", "김하린|H|b|label");                                                          /* a cell gap */
    want(t, b, "성명(한글): 윤재희", "윤재희|H|b|label");                                                          /* the brackets after 성명 */
    want(t, b, "성명 (국문) : 윤재희", "윤재희|H|b|label");
    want(t, b, "신청인 정보\n김하린", "김하린|M|b|label_above");                                                     /* the label alone above the name */
    want(t, b, "신청인 정보\t소속\n김하린\t투자팀", "김하린|M|b|label_above");
    want(t, b, "신청인 정보 김하린 확인", "김하린|H|b|label");                                                      /* a space only: the weak label of WP-2.3 */
    want(t, b, "신청인 정보 의견을 제출", "");
    /* guards: more words between the qualifier and the colon, a qualifier alone, a label that is no person label */
    want(t, b, "고객 정보 보호 정책: 김하린", "");
    want(t, b, "고객 정보 보호: 김하린", "");
    want(t, b, "신청인 정보 확인 절차: 김하린", "");
    want(t, b, "정보: 김하린", "");
    want(t, b, "사항: 김하린", "");
    want(t, b, "투자 정보: 김하린", "");
    want(t, cc, "고객 정보 보호 정책: 조정안", "조정안|L|c|sweep");                                                  /* the sweep sees it, Low */
    want(t, cc, "신청인 정보: 조정안", "조정안|H|b|label");                                                         /* a noun after a real label stays what it was: the accepted false positive N-N36, as "신청인: 조정안" */
    want(t, cc, "신청인: 조정안", "조정안|H|b|label");
    want(t, b, "성명(한글): 한글", "");                                                                            /* the qualifier is not a name */
    want(t, b, "신청인 정보: 상동", "");                                                                            /* the rework: a placeholder in a field that wants a person */
    want(t, b, "계약자 성명: 시스템", "");                                                                          /* "system": a stop word, and no common given-name syllable in it either */
    want(t, b, "신청인: 상동", "");
    want(t, b, "대리인 인적사항: 미정", "");
    want(t, b, "신청인: 해당없음", "");
    want(t, b, "작성자: 시스템", "");
    want(t, b, "작성자: 자동", "");
    want(t, b, "신청인 정보: 오토", "오토|M|b|label");                                                              /* a form keeps every candidate, also a word with no common given-name syllable at all (PROP-FORMS-01: 김딱쥐): only the list of placeholders turns a word away here */
    want(t, b, "신청인: 소프트", "소프트|M|b|label");
    want(t, b, "신청인: 박서쿠", "박서쿠|M|b|label");                                                                /* a name with one common syllable is still read */
    want(t, b, "신청인: 본인", "");
    want(t, b, "성명: 강원", "강원|M|b|label");                                                                    /* a person called like a province is a person where a colon label says so (the place classes are read by the rules that read a name from its place only) */
    want(t, b, "신청인: 남원", "남원|M|b|label");
    mk_name_ctx_free(b); mk_name_ctx_free(cc);
}

/* class 3: a name beside its own number */
static void t_number(mk_test *t)
{
    mk_name_ctx *b = ctx(NULL, 0, 1, 0, 0, NULL, 0), *cc = ctx(NULL, 0, 1, 1, 0, NULL, 0), *none = ctx(NULL, 0, 0, 0, 0, NULL, 0);
    want_run(t, b, T_ALL3, "김하린 (930412-2xxxxxx)", "김하린|M|b|number");                                          /* a masked number is a hit */
    want_run(t, b, T_ALL3, "백도윤, 010-1234-5678", "백도윤|M|b|number");
    want_run(t, b, T_ALL3, "성명 미상: 진우람 / 851103-1xxxxxx", "진우람|M|b|number");
    want_run(t, b, T_ALL3, "허준 | 010-2345-6789", "허준|M|b|number");
    want_run(t, b, T_ALL3, "윤재희\t930412-2xxxxxx\t분석팀", "윤재희|M|b|number");                                  /* a cell gap */
    want_run(t, b, T_ALL3, "윤재희010-1234-5678", "윤재희|M|b|number");                                            /* no separator: the runs of a page that spaces its words by position only */
    want_run(t, b, T_ALL3, "남궁민수 (011-234-5678)", "남궁민수|M|b|number");
    want_run(t, b, T_ALL3, "한지민 010.2345.6789", "한지민|M|b|number");
    want_run(t, b, T_ALL3, "윤재희 930412-2123456", "윤재희|M|b|number");                                          /* a number written out */
    want_run(t, b, T_ALL3, "정우성 연락처 010-1234-5678", "정우성|M|b|number");                                     /* one word that names the number between */
    want_run(t, b, T_ALL3, "김하린 주민등록번호: 930412-2xxxxxx", "김하린|M|b|number");
    want_run(t, b, T_ALL3, "한지민 ☎ 010-7777-6666", "한지민|M|b|number");
    want_run(t, b, T_ALL3, "다솜 이랑", "");                                                                        /* no number, no trigger */
    want_run(t, b, T_ALL3, "윤랑희, 010-1234-5678", "윤랑희|M|b|number");                                          /* a rare syllable inside the word does not matter: the last one is a common given-name syllable (the rule of the list and the bracket) */
    want_run(t, b, T_ALL3, "윤이랑, 010-1234-5678", "윤이랑|L|b|number");                                              /* the price of that rule: the last syllable is rare, so the word is shown, Low, not ticked */
    want_run(t, b, T_NAMES, "백도윤, 010-1234-5678", "백도윤|M|b|number");                                         /* the number matchers run for the names even when the caller did not ask for them */
    want_run(t, b, T_NAMES, "김하린 (930412-2xxxxxx)", "김하린|M|b|number");
    want_run(t, b, T_ALL3, "성명: 김하린 010-1234-5678", "김하린|H|b|label");                                       /* a label is stronger: the old rule wins */
    want_run(t, b, T_ALL3, "주민등록증\n류윤철\n930412-2123456\n서울특별시 마포구", "류윤철|M|b|number");                  /* the copy of an identity card: the name has a row of its own, the number begins the next */
    want_run(t, b, T_ALL3, "주민등록증\n윤재희(尹在熙)\n930412-2xxxxxx", "윤재희|M|b|number");
    want_run(t, b, T_ALL3, "백도윤 참석 확인\n930412-2123456", "");             /* not alone on its row */
    want_run(t, b, T_ALL3, "주민등록증\n930412-2123456", "");                                                       /* no name between */
    want_run(t, b, T_ALL3, "성남시\n930412-2123456", "");
    want_run(t, b, T_ALL3, "주민등록증\n신원하\n930412-2123456", "신원하|M|b|number");                                  /* begins like the noun 신원 */
    want_run(t, b, T_ALL3, "신원하 930412-2123456", "");
    /* guards */
    want_run(t, b, T_ALL3, "담당 010-1234-5678", "");                                                              /* a role before the number */
    want_run(t, b, T_ALL3, "대표 02-123-4567", "");
    want_run(t, b, T_ALL3, "과장 010-1234-5678", "");
    want_run(t, b, T_ALL3, "상무, 010-1234-5678", "");
    want_run(t, b, T_ALL3, "사무실 010-1234-5678", "");                                                            /* a place or a label of a number */
    want_run(t, b, T_ALL3, "모바일 010-1234-5678", "");
    want_run(t, b, T_ALL3, "문의처 010-1234-5678", "");
    want_run(t, b, T_ALL3, "연락처 010-1234-5678", "");
    want_run(t, b, T_ALL3, "차주사, 010-1234-5678", "");                                                           /* a company or a group */
    want_run(t, b, T_ALL3, "채권단 010-1234-5678", "");
    want_run(t, b, T_ALL3, "채영단, 010-1234-5678", "");                                                           /* no stop word in them: the ending alone says a group or a company */
    want_run(t, b, T_ALL3, "정민사 010-1234-5678", "");
    want_run(t, b, T_ALL3, "한솔센터 010-1234-5678", "");
    want_run(t, b, T_ALL3, "신한은행, 1588-1234", "");
    want_run(t, b, T_ALL3, "백도윤, 02-345-6789", "");                                                             /* a landline, a representative number and a number that is none */
    want_run(t, b, T_ALL3, "백도윤, 1588-1234", "");
    want_run(t, b, T_ALL3, "백도윤, 070-1234-5678", "");
    want_run(t, b, T_ALL3, "백도윤 2707033394537", "");                                                            /* a digit string with no checksum and no label: not a hit */
    want_run(t, b, T_ALL3, "백도윤 010-1234-5678 / 김하린 930412-2xxxxxx", "백도윤|M|b|number;김하린|M|b|number");        /* the numbers of two kinds, in the order of the page */
    want_run(t, b, T_ALL3, "백도윤 010-1234-56789", "");
    want_run(t, b, T_ALL3, "백도윤 010-1234-5678-9012", "");                                                        /* a longer chain of groups: a hit of Low confidence, no anchor */
    want_run(t, b, T_ALL3, "우수한 010-1234-5678", "");                                                            /* a modifier form is no name */
    want_run(t, b, T_ALL3, "010-1234-5678 백도윤", "");                                                            /* the number comes first: no promotion */
    want_run(t, b, T_ALL3, "백도윤\n010-1234-5678", "");                                                            /* the next row: not beside it */
    want_run(t, b, T_ALL3, "백도윤은 010-1234-5678", "백도윤|M|b|number");                                          /* a particle after the name does not hide it */
    want_run(t, b, T_ALL3, "참고 번호 백도윤 02-2026-1219", "");
    /* the rework (the lead's precision probe): classes of ordinary words before a mobile number */
    want_run(t, b, T_ALL3, "문자 010-1234-5678", "");                                                              /* a contact channel */
    want_run(t, b, T_ALL3, "채팅 010-1234-5678", "");
    want_run(t, b, T_ALL3, "카톡: 010-1234-5678", "");
    want_run(t, b, T_ALL3, "화상, 010-1234-5678", "");
    want_run(t, b, T_ALL3, "상담원 010-1234-5678", "");                                                            /* service-desk staff */
    want_run(t, b, T_ALL3, "안내원, 010-1234-5678", "");
    want_run(t, b, T_ALL3, "도우미: 010-1234-5678", "");
    want_run(t, b, T_ALL3, "변경: 010-1234-5678", "");                                                            /* the markers of two syllables: only the list knows them */
    want_run(t, b, T_ALL3, "이관, 010-1234-5678", "");
    want_run(t, b, T_ALL3, "변경후: 010-1234-5678", "");                                                          /* "after the change:" */
    want_run(t, b, T_ALL3, "변경전: 010-1234-5678", "");
    want_run(t, b, T_ALL3, "정리후: 010-1234-5678", "");                                                          /* an ending 후 before a colon, by structure */
    want_run(t, b, T_ALL3, "서울 010-1234-5678", "");                                                              /* a place name */
    want_run(t, b, T_ALL3, "강원, 010-1234-5678", "");                                                             /* ... also when it could be a person's name: the price of the class */
    want_run(t, b, T_ALL3, "부산, 010-1234-5678", "");
    want_run(t, b, T_ALL3, "강남구 010-1234-5678", "");                                                            /* with its suffix */
    want_run(t, b, T_ALL3, "고양시: 010-1234-5678", "");
    want_run(t, b, T_ALL3, "경기도 010-1234-5678", "");
    want_run(t, b, T_ALL3, "관리실 010-1234-5678", "");                                                            /* a room, an office, a hall, a shop, by their ending */
    want_run(t, b, T_ALL3, "정수실 010-1234-5678", "");
    want_run(t, b, T_ALL3, "연구소, 010-1234-5678", "");
    want_run(t, b, T_ALL3, "주차장 010-1234-5678", "");
    want_run(t, b, T_ALL3, "변경전 010-1234-5678", "");
    want_run(t, b, T_ALL3, "백다솜 010-1234-5678", "백다솜|L|b|number");                                                /* a mobile number needs a word that looks like a name: the last syllable is rare, so it is shown, Low */
    want_run(t, b, T_ALL3, "백다솜 930412-2xxxxxx", "백다솜|M|b|number");                                          /* a 주민등록번호 is stronger: one common syllable is enough */
    want_run(t, b, T_ALL3, "허준 010-1234-5678", "허준|L|b|number");                                                  /* a word of two syllables after a space alone: nouns of two syllables are far more than names of two: shown, Low */
    want_run(t, b, T_ALL3, "허준, 010-1234-5678", "허준|M|b|number");                                              /* ... with a strong separator it is read */
    want_run(t, b, T_ALL3, "허준: 010-1234-5678", "허준|M|b|number");
    want_run(t, b, T_ALL3, "허준 | 010-1234-5678", "허준|M|b|number");
    want_run(t, b, T_ALL3, "허준 연락처 010-1234-5678", "허준|M|b|number");
    want_run(t, b, T_ALL3, "정지원 010-1234-5678", "정지원|M|b|number");                                            /* names that end like a staff noun stay names */
    want_run(t, b, T_ALL3, "김서후 010-1234-5678", "김서후|M|b|number");                                            /* ... also with 후 */
    want_run(t, b, T_ALL3, "(백도윤) 010-1234-5678", "백도윤|M|b|number");                                          /* a name in its own brackets */
    want_run(t, b, T_ALL3, "[진우람] 930412-2xxxxxx", "진우람|M|b|number");
    want_run(t, b, T_ALL3, "(백도윤 010-1234-5678", "백도윤|M|b|number");
    want_run(t, b, T_ALL3, "밖(아래): 900101-1234568", "");                                                          /* a bracket stuck to the word before it qualifies that word: no name in its own brackets */
    want_run(t, b, T_ALL3, "아래: 900101-1234568", "");                                                              /* and a position word is none */
    want_run(t, b, T_ALL3, "위반(허준): 010-1234-5678", "");
    want_run(t, none, T_ALL3, "백도윤, 010-1234-5678", "");                                                         /* layer (b) off: nothing */
    want_run(t, cc, T_ALL3, "백도윤, 010-1234-5678 박서준 010-1111-2222 정민재 02-345-6789", "백도윤|M|b|number;박서준|M|b|number;정민재|L|c|sweep");
    mk_name_ctx_free(b); mk_name_ctx_free(cc); mk_name_ctx_free(none);
}

const mk_test_case mk_tests_name[] = {
    { "name.rr", t_rr },
    { "name.rom.surname", t_rom_surname },
    { "name.latin", t_latin },
    { "name.boundary", t_boundary },
    { "name.options", t_options },
    { "name.context", t_context },
    { "name.rules", t_rules },
    { "name.spaced", t_spaced },
    { "name.role", t_role },
    { "name.org", t_org },
    { "name.split", t_split },
    { "name.fuzz_split", t_fuzz_split },
    { "name.column", t_column },
    { "name.sweep", t_sweep },
    { "name.stop", t_stop },
    { "name.legal", t_legal },
    { "name.words", t_words },
    { "name.damages", t_damages },
    { "name.wrap", t_wrap },
    { "name.tables", t_tables },
    { "name.fuzz", t_fuzz },
    { "name.grid", t_grid },
    { "name.qual", t_qual },
    { "name.number", t_number },
    { NULL, NULL } };
