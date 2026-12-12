# LZMA SDK (decoder only)

LZMA and LZMA2 decoding for unpacking GOG's installer (Inno Setup) in the
launcher (`src/inno.cpp`), so no innoextract program is needed.

- Source: https://github.com/ip7z/7zip/releases/download/26.06/lzma2606.7z
  (linked from https://www.7-zip.org/sdk.html), folder `C/`
- Version: 26.06
- SHA-256 of the archive: `1d9da340870b12712e9068be178a4436fbad785486b62aed6e2aa88ea1e3bb65`
- License: public domain (Igor Pavlov; `DOC/lzma-sdk.txt` in the archive).

Unmodified: LzmaDec.c, LzmaDec.h, Lzma2Dec.c, Lzma2Dec.h, 7zTypes.h,
Compiler.h, Precomp.h.
