# Sources of the name data (design 5.3.3, WP-1.5)

Written 2026-12-18 (KST). The design says the Korean surname, given-name and label lists of the Presidio Korean recognisers (MIT) are the
starting data, with attribution here. **They do not exist there, so nothing was taken from Presidio.** The data files are the design's seed
lists plus lists compiled for this package, as set out below. Nothing in this folder is read at run time: `tools/gen_tables.py` compiles it
into `core/src/mk_pii_name_tables.c`.

## 1. What was checked in Presidio

- Repository: <https://github.com/microsoft/presidio> (GitHub now redirects it to `data-privacy-stack/presidio`). Read only, with `curl`, on
  2026-12-18 about 17:43 KST; nothing was uploaded.
- Commit read: `9cb03c10f69e702f78db84a26fd750cc743bb5f9` (`main`, committed 2026-12-17T06:59:38Z, "Improve CreditCardRecognizer recall ...
  (#2646)").
- How: the git tree through `https://api.github.com/repos/microsoft/presidio/git/trees/main?recursive=1` (1,113 entries, not truncated) and the
  snapshot of that commit, `https://codeload.github.com/microsoft/presidio/tar.gz/9cb03c10f69e702f78db84a26fd750cc743bb5f9`
  (108,219,752 bytes, SHA-256 `f283f31d91e4af17f6fe124f11632f8287bfa005433e0bd0a35cff2612700bd1`), searched for Hangul and for surname, given-name,
  first-name and last-name lists.
- Result: the Korean recognisers are the five files below (and their tests). They recognise 주민등록번호, 외국인등록번호, 사업자등록번호,
  운전면허번호 and 여권번호; four of them carry Hangul context words for those numbers (`kr_rrn_recognizer.py` has none). Hangul appears in eight
  files in the whole repository: those four recognisers, `test_kr_passport_recognizer.py`, `test_text_normalizers.py`, and two files about a
  Hugging Face NER recogniser (`huggingface_ner_recognizer.py`, `test_huggingface_ner_recognizer.py`) that use one example sentence with a
  name and a particle; none holds a list of surnames, given names or name labels. The sentence of `docs/research/01_oss_landscape.md` section D ("Names, addresses: Korean
  surname, given-name and address lists in the same repo") is not borne out by this commit.

| File (under `presidio-analyzer/presidio_analyzer/predefined_recognizers/country_specific/korea/`) | SHA-256 | Taken |
|---|---|---|
| `__init__.py` | `9da30dc2f7040191172ce3e7838dba98fc5186e4a8938fe854a51134719ad200` | nothing |
| `kr_rrn_recognizer.py` | `6edd38b849823b8a01ae46d748dd74cd08e9899b6019bf38c899803d9b2c77f4` | nothing (numbers: WP-1.4 wrote its own matchers) |
| `kr_frn_recognizer.py` | `5150882b794ba6b3af350ddbdb9c069244f0248da1f0277ce78540215a41250f` | nothing |
| `kr_brn_recognizer.py` | `bf03065aa4e35e7ed094a6cefffab188abacdd1e9985414fa54b07ab97bf61bb` | nothing |
| `kr_driver_license_recognizer.py` | `06f423665d9c51abe6b9a7747aa29ea5f80b74a1f59536ed245c51512b9d1418` | nothing |
| `kr_passport_recognizer.py` | `d9b71a5ffd733e2fad4812f5abe617f99c09800c94aa138f924fa093cd8db9a7` | nothing |

Licence of the repository (`LICENSE`, SHA-256 `f3e86ee59a49bcfb0d9a9547484d55224ea7b2d04f95b1947b4d18d17f6de535`), reproduced because the design asks
for it, although nothing was copied:

> The MIT License (MIT)
>
> Copyright (c) Presidio Contributors.
>
> Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the
> "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish,
> distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to
> the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
> MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
> CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
> SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## 2. Where each data file comes from

No network source other than the Presidio check above was used (the work package allowed no other network use), so nothing below was downloaded
or compared with its public reference table. **These lists were typed, not fetched.**

| File | Origin | Verified against a public table? |
|---|---|---|
| `ko_name_labels.txt` | The list printed in design 5.3.3 (46 Korean labels and the five Latin ones), unchanged. | The design's own list; no external check. |
| `ko_name_suffix.txt` | The suffix and particle lists printed in design 5.3.3, unchanged, sorted into honorific, title and particle; the `[verbal]` endings (하다 verbs, used only to stop words such as 유효한) are WP-1.5's. | As above. |
| `ko_name_stop.txt` | `[seed]` is the 136 words printed in design 5.3.3, unchanged (checked by script). `[added]` and `[general]` are words of finance and office language that begin with a surname syllable, written by the WP-1.5 agent from general knowledge (191 and 58 words); `[general]` was added after the first measurement on `names-prose.pdf` (see the build note). | No. |
| `ko_surnames.txt` | Compiled from memory of the commonest surnames of the Statistics Korea (KOSIS) 2015 Population and Housing Census, table "성씨 및 본관" (<https://kosis.kr>), 112 one-syllable surnames and the eight compound surnames of design 5.3.3. Rare surnames are left out on purpose. | **No.** The KOSIS table was not read; this is the public statistical list the design names, cited as the reference to check against. |
| `ko_surname_latin.txt` | Spellings of those surnames as they appear in passports and on business cards, from general knowledge, plus the examples of design 5.3.3 (김, 이, 박, 최, 정, 홍). The program adds the Revised Romanization. | No. |
| `ko_given_syllables.txt` | 185 syllables common in Korean given names, from general knowledge (design: "about 250"; rare syllables and four particle syllables were left out to keep layer (c) precise). The Latin variants include those of design 5.3.3 (영, 현, 준, 우, 석, 성, 희, 수, 길, 동). The public reference to check against is the yearly statistics of newborns' names of the Supreme Court of Korea (대법원). | **No.** |

Consequences, so that nobody reads more into the data than it holds: the surname set may miss or wrongly include a surname; the given-syllable set
decides the confidence of layer (b) (High needs both syllables in it) and what layer (c) finds at all. Both are first versions to be measured and
grown from real documents (design: stop list "to be grown from corpus false positives in WP-2.3"). Names of real people are not used anywhere:
these files hold single syllables and common words only.

## 3. Regenerating

`python3 tools/gen_tables.py` writes `core/src/mk_pii_name_tables.c`; `python3 tools/gen_tables.py --check` fails when the committed file is out of
date (the header of the C file lists the SHA-256 of every data file it was made from). `configure.py` does not run the generator.

## 4. The data files as committed (SHA-256, 2026-12-18)

| File | SHA-256 |
|---|---|
| `ko_surnames.txt` | `a7340a9795585353012a6bd614137328235c09c6ef99ec94dba441ba9140ca9e` |
| `ko_surname_latin.txt` | `97fd1eab928848f6016def2cd1134444e590ef3c81652e3c284a9f6c8bb338e1` |
| `ko_given_syllables.txt` | `ba383a25080ef63ba68e62fe8dd5e62b6e3653bdd55f7f2ec6e2347b52f7948d` |
| `ko_name_labels.txt` | `ef77b889aa43cb5b78cc30606b77cd7b991ef0c4b809f6196dcb192792e26835` |
| `ko_name_suffix.txt` | `05143ee437a662e6806604b01125cdac9c1e17f3db4ad6d848e3f3ef2bdc7ee4` |
| `ko_name_stop.txt` | `727e7d1e9028b277a6f18507d85ac6caae7fc98adda2fb1b5a37bca835ed4ef4` |
