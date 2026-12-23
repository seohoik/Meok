# The trained data of the built-in text recognition

`hangul-lstm.traineddata` (536,779 bytes) is what the recognition engine (Tesseract 5, in the MuPDF source tree) knows about Hangul, Latin letters, digits and punctuation. The build puts it into
the program (`core/src/mk_ocr_read.c`, `.incbin`), so nothing is installed and nothing is downloaded.

| | |
|---|---|
| Origin | `script/Hangul.traineddata` of tessdata_fast 4.1.0, https://github.com/tesseract-ocr/tessdata_fast |
| Taken from | the Ubuntu package `tesseract-ocr-script-hang` 1:4.1.0-2 |
| Licence | Apache License 2.0 (`Apache-2.0.txt` among the licence texts) |
| Copyright | 1988-1995 Hewlett Packard Company; 2006-2022 Google Inc. |
| SHA-256 of the original | `cae2d12b8cdac6b62643b65915bec347e80970adc55228ca42ac1ec8909b198a` (4,845,849 bytes) |
| SHA-256 of this file | `0f25c981d7117dcdeb7c607a10fdcaae2af9bef1728f439e9eb9e0a6d2c78872` |

**Changed by the Meok project (2026-12-23):** the three word lists (`lstm-word-dawg`, `lstm-punc-dawg`, `lstm-number-dawg`) were taken out. The network itself, its character set and its recoder are
untouched. The word lists make up nine tenths of the file, and they pull a reading towards common words: on Meok's test pages the shorter file read names, numbers and addresses as well as the full
one. To make it again, with Tesseract's training tools:

```
combine_tessdata -u Hangul.traineddata h.
for p in lstm lstm-unicharset lstm-recoder version; do cp h.$p hangul-lstm.$p; done
combine_tessdata hangul-lstm.
```
