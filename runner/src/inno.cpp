// SPDX-License-Identifier: GPL-2.0-or-later
// Inno Setup installers (data version 5.5.7, Unicode, one .exe): the format
// as innoextract 1.9 reads it (https://constexpr.org/innoextract/, zlib
// license; its src/loader, src/stream and src/setup), only the parts these
// installers use.
//
// The .exe holds a table (magic "rDlPtS" + version bytes, CRC32-checked)
// with the offsets of the setup headers and of the file data. The headers
// are two blocks (CRC32, stored size, compressed flag; then 4 KiB pieces
// each after its CRC32; LZMA1 with a 5-byte properties header): the first
// holds the main header and the entry lists (languages, messages, ...,
// directories, files, ...), the second the data entries: where each file's
// bytes are (a chunk at data offset + chunk offset, "zlb\x1a" then the
// chunk's LZMA stream; the file at an offset in the decompressed chunk),
// with its SHA-1. Files of executables have their CALL/JMP targets made
// relative before compression (the "call instruction optimized" flag):
// undone here (innoextract's inno_exe_decoder_5200, 5.3.9 variant).
#include "inno.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <vector>

#include "log.h"

extern "C" {
#include "Lzma2Dec.h"
#include "LzmaDec.h"
}

namespace df {

namespace {

// --- checksums ---------------------------------------------------------------

uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc = 0) {
    static const auto table = [] {
        std::vector<uint32_t> t(256);
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return ~crc;
}

class Sha1 {
public:
    void update(const uint8_t* p, size_t n) {
        len_ += n;
        while (n) {
            const size_t k = std::min(n, size_t(64) - fill_);
            std::memcpy(buf_ + fill_, p, k);
            fill_ += k, p += k, n -= k;
            if (fill_ == 64) block(buf_), fill_ = 0;
        }
    }
    void final(uint8_t out[20]) {
        const uint64_t bits = len_ * 8;
        const uint8_t pad = 0x80, zero = 0;
        update(&pad, 1);
        while (fill_ != 56) update(&zero, 1);
        uint8_t l[8];
        for (int i = 0; i < 8; ++i) l[i] = uint8_t(bits >> (56 - 8 * i));
        update(l, 8);
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 4; ++j) out[4 * i + j] = uint8_t(h_[i] >> (24 - 8 * j));
    }

private:
    static uint32_t rol(uint32_t v, int n) { return v << n | v >> (32 - n); }
    void block(const uint8_t* b) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i) w[i] = uint32_t(b[4 * i]) << 24 | b[4 * i + 1] << 16 | b[4 * i + 2] << 8 | b[4 * i + 3];
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h_[0], bb = h_[1], c = h_[2], d = h_[3], e = h_[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) f = (bb & c) | (~bb & d), k = 0x5A827999;
            else if (i < 40) f = bb ^ c ^ d, k = 0x6ED9EBA1;
            else if (i < 60) f = (bb & c) | (bb & d) | (c & d), k = 0x8F1BBCDC;
            else f = bb ^ c ^ d, k = 0xCA62C1D6;
            const uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = rol(bb, 30), bb = a, a = t;
        }
        h_[0] += a, h_[1] += bb, h_[2] += c, h_[3] += d, h_[4] += e;
    }
    uint32_t h_[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    uint8_t buf_[64];
    size_t fill_ = 0;
    uint64_t len_ = 0;
};

// --- the installer file --------------------------------------------------------

struct File {
    std::FILE* f = nullptr;
    uint64_t size = 0;
    ~File() {
        if (f) std::fclose(f);
    }
    bool open(const std::string& path) {
        f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        std::fseek(f, 0, SEEK_END);
        size = uint64_t(ftello(f));
        return true;
    }
    bool read(uint64_t at, void* p, size_t n) {
        return at <= size && n <= size - at && fseeko(f, off_t(at), SEEK_SET) == 0 && std::fread(p, 1, n, f) == n;
    }
};

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

// --- decompression -------------------------------------------------------------

void* sz_alloc(ISzAllocPtr, size_t n) { return std::malloc(n); }
void sz_free(ISzAllocPtr, void* p) { std::free(p); }
const ISzAlloc kAlloc = {sz_alloc, sz_free};

// Input: a range of the installer file, read in pieces.
struct Range {
    File* file;
    uint64_t pos, end;
    size_t read(uint8_t* p, size_t n) {
        n = size_t(std::min<uint64_t>(n, end - pos));
        if (n && !file->read(pos, p, n)) return 0;
        pos += n;
        return n;
    }
};

enum class Method { Stored, Lzma1, Lzma2 };

// A decompressing reader. Inno's LZMA1 streams start with the 5 bytes of
// LZMA properties, its LZMA2 streams with the 1-byte dictionary size.
class Decoder {
public:
    Decoder(Method m, Range in) : m_(m), in_(in), buf_(1 << 20) {}
    ~Decoder() {
        if (alloc1_) LzmaDec_Free(&d1_, &kAlloc);
        if (alloc2_) Lzma2Dec_Free(&d2_, &kAlloc);
    }
    const std::string& error() const { return error_; }

    // Up to n bytes; fewer only at the end of the stream (or on an error).
    size_t read(uint8_t* out, size_t n) {
        size_t got = 0;
        while (got < n && error_.empty() && !ended_) {
            if (pos_ == len_ && !in_ended_) {
                len_ = in_.read(buf_.data(), buf_.size());
                pos_ = 0;
                in_ended_ = len_ == 0;
            }
            if (m_ == Method::Stored) {
                if (pos_ == len_) {
                    ended_ = true;
                    break;
                }
                const size_t k = std::min(n - got, len_ - pos_);
                std::memcpy(out + got, buf_.data() + pos_, k);
                got += k, pos_ += k;
                continue;
            }
            if (!start()) {
                if (!error_.empty()) break;
                continue;  // more input for the header first
            }
            SizeT out_n = n - got, in_n = len_ - pos_;
            ELzmaStatus st;
            const SRes res = m_ == Method::Lzma1
                                 ? LzmaDec_DecodeToBuf(&d1_, out + got, &out_n, buf_.data() + pos_, &in_n, LZMA_FINISH_ANY, &st)
                                 : Lzma2Dec_DecodeToBuf(&d2_, out + got, &out_n, buf_.data() + pos_, &in_n, LZMA_FINISH_ANY, &st);
            if (res != SZ_OK) {
                error_ = "damaged installer (compressed data, LZMA error " + std::to_string(res) + ")";
                break;
            }
            got += out_n, pos_ += in_n;
            if (st == LZMA_STATUS_FINISHED_WITH_MARK || (out_n == 0 && in_n == 0 && in_ended_)) ended_ = true;
        }
        return got;
    }

private:
    // The stream's header, from the input.
    bool start() {
        if (alloc1_ || alloc2_) return true;
        const size_t need = m_ == Method::Lzma1 ? LZMA_PROPS_SIZE : 1;
        while (head_n_ < need) {
            if (pos_ == len_) {
                if (in_ended_) {
                    error_ = "compressed data cut short";
                    return false;
                }
                return false;  // more input first
            }
            head_[head_n_++] = buf_[pos_++];
        }
        const SRes res = m_ == Method::Lzma1 ? LzmaDec_Allocate(&d1_, head_, LZMA_PROPS_SIZE, &kAlloc)
                                             : Lzma2Dec_Allocate(&d2_, head_[0], &kAlloc);
        if (res != SZ_OK) {
            error_ = "bad LZMA properties";
            return false;
        }
        if (m_ == Method::Lzma1) LzmaDec_Init(&d1_), alloc1_ = true;
        else Lzma2Dec_Init(&d2_), alloc2_ = true;
        return true;
    }

    Method m_;
    Range in_;
    std::vector<uint8_t> buf_;
    size_t pos_ = 0, len_ = 0;
    bool in_ended_ = false, ended_ = false;
    uint8_t head_[LZMA_PROPS_SIZE] = {};
    size_t head_n_ = 0;
    CLzmaDec d1_{};
    CLzma2Dec d2_{};
    bool alloc1_ = false, alloc2_ = false;
    std::string error_;
};

// A header block at `pos`: its data, and where the next one starts.
std::string read_block(File& f, uint64_t pos, std::vector<uint8_t>& out, uint64_t& next) {
    uint8_t h[9];
    if (!f.read(pos, h, 9)) return "setup header cut short";
    if (crc32(h + 4, 5) != le32(h)) return "setup header damaged (CRC)";
    const uint32_t stored = le32(h + 4);
    next = pos + 9 + stored;
    std::vector<uint8_t> raw(stored), data;
    if (!f.read(pos + 9, raw.data(), stored)) return "setup header cut short";
    for (size_t i = 0; i < raw.size();) {
        if (raw.size() - i < 4) return "setup header damaged";
        const size_t n = std::min<size_t>(4096, raw.size() - i - 4);
        if (crc32(raw.data() + i + 4, n) != le32(raw.data() + i)) return "setup header damaged (CRC)";
        data.insert(data.end(), raw.begin() + long(i) + 4, raw.begin() + long(i + 4 + n));
        i += 4 + n;
    }
    if (!h[8]) {
        out = std::move(data);
        return "";
    }
    out.clear();
    CLzmaDec d;
    LzmaDec_Construct(&d);
    if (data.size() < LZMA_PROPS_SIZE || LzmaDec_Allocate(&d, data.data(), LZMA_PROPS_SIZE, &kAlloc) != SZ_OK)
        return "setup header damaged (LZMA)";
    LzmaDec_Init(&d);
    size_t in = LZMA_PROPS_SIZE;
    std::vector<uint8_t> tmp(1 << 16);
    std::string err;
    for (;;) {
        SizeT out_n = tmp.size(), in_n = data.size() - in;
        ELzmaStatus st;
        if (LzmaDec_DecodeToBuf(&d, tmp.data(), &out_n, data.data() + in, &in_n, LZMA_FINISH_ANY, &st) != SZ_OK) {
            err = "setup header damaged (LZMA)";
            break;
        }
        out.insert(out.end(), tmp.begin(), tmp.begin() + long(out_n));
        in += in_n;
        if (st == LZMA_STATUS_FINISHED_WITH_MARK || (out_n == 0 && in_n == 0)) break;
    }
    LzmaDec_Free(&d, &kAlloc);
    return err;
}

// Reads the decoded header data.
struct Cursor {
    const std::vector<uint8_t>& d;
    size_t p = 0;
    bool bad = false;
    bool need(size_t n) {
        if (bad || d.size() - p < n) bad = true;
        return !bad;
    }
    uint64_t num(size_t n) {
        if (!need(n)) return 0;
        uint64_t v = 0;
        for (size_t i = 0; i < n; ++i) v |= uint64_t(d[p + i]) << (8 * i);
        p += n;
        return v;
    }
    uint32_t u32() { return uint32_t(num(4)); }
    void skip(size_t n) {
        if (need(n)) p += n;
    }
    // A string: its byte length, then the bytes (UTF-16LE in Unicode setups).
    std::string str() {
        const uint32_t n = u32();
        if (!need(n)) return {};
        std::string s(d.begin() + long(p), d.begin() + long(p + n));
        p += n;
        return s;
    }
    void strs(int n) {
        for (int i = 0; i < n; ++i) str();
    }
};

// UTF-16LE to UTF-8.
std::string utf8(const std::string& u16) {
    std::string o;
    for (size_t i = 0; i + 1 < u16.size(); i += 2) {
        uint32_t c = uint8_t(u16[i]) | uint8_t(u16[i + 1]) << 8;
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < u16.size()) {
            const uint32_t c2 = uint8_t(u16[i + 2]) | uint8_t(u16[i + 3]) << 8;
            if (c2 >= 0xDC00 && c2 < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00), i += 2;
        }
        if (c < 0x80) o += char(c);
        else if (c < 0x800) o += char(0xC0 | c >> 6), o += char(0x80 | (c & 0x3F));
        else if (c < 0x10000) o += char(0xE0 | c >> 12), o += char(0x80 | ((c >> 6) & 0x3F)), o += char(0x80 | (c & 0x3F));
        else
            o += char(0xF0 | c >> 18), o += char(0x80 | ((c >> 12) & 0x3F)), o += char(0x80 | ((c >> 6) & 0x3F)),
                o += char(0x80 | (c & 0x3F));
    }
    return o;
}

// "{app}\a\b" -> "a/b"; anything not in {app}: empty.
std::string app_path(const std::string& dest) {
    static const std::string kApp = "{app}";
    if (dest.size() < kApp.size()) return {};
    for (size_t i = 0; i < kApp.size(); ++i)
        if (std::tolower(uint8_t(dest[i])) != kApp[i]) return {};
    std::string rel = dest.substr(kApp.size());
    std::replace(rel.begin(), rel.end(), '\\', '/');
    while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
    // No way out of the folder.
    for (size_t a = 0; a <= rel.size();) {
        size_t b = rel.find('/', a);
        if (b == std::string::npos) b = rel.size();
        const std::string part = rel.substr(a, b - a);
        if (part == "." || part == "..") return {};
        a = b + 1;
    }
    return rel;
}

struct DataEntry {
    uint32_t first_slice = 0, last_slice = 0, chunk_offset = 0;
    uint64_t file_offset = 0, file_size = 0, chunk_size = 0;
    uint8_t sha1[20] = {};
    int64_t filetime = 0;
    uint16_t flags = 0;
    std::vector<std::string> dests;  // {app} paths that get this data
};
constexpr uint16_t kCallFilter = 1 << 4, kEncrypted = 1 << 6, kCompressed = 1 << 7;

// Undoes the CALL/JMP address transform (Inno Setup 5.3.9 and later),
// on a whole file.
void call_filter(std::vector<uint8_t>& b) {
    const size_t n = b.size();
    uint32_t offset = 0;
    for (size_t i = 0; i < n;) {
        const uint8_t byte = b[i++];
        ++offset;
        if (byte != 0xe8 && byte != 0xe9) continue;
        if (0x10000 - ((offset - 1) % 0x10000) < 5) continue;  // spans 64 KiB blocks
        if (n - i < 4) break;                                   // the rest as it is
        uint8_t* a = &b[i];
        i += 4, offset += 4;
        if (a[3] == 0x00 || a[3] == 0xff) {
            uint32_t rel = uint32_t(a[0]) | a[1] << 8 | a[2] << 16;
            rel -= offset & 0xffffff;
            a[0] = uint8_t(rel), a[1] = uint8_t(rel >> 8), a[2] = uint8_t(rel >> 16);
            if (rel & 0x800000) a[3] = uint8_t(~a[3]);
        }
    }
}

void set_mtime(const std::string& path, int64_t filetime) {
    constexpr int64_t kUnixEpoch = 116444736000000000LL;  // 1970 in 100 ns since 1601
    if (filetime < kUnixEpoch) return;
    const int64_t t = filetime - kUnixEpoch;
    struct timespec ts[2];
    ts[0].tv_sec = ts[1].tv_sec = time_t(t / 10000000);
    ts[0].tv_nsec = ts[1].tv_nsec = long(t % 10000000) * 100;
    utimensat(AT_FDCWD, path.c_str(), ts, 0);
}

}  // namespace

std::string inno_unpack_app(const std::string& setup_exe, const std::string& out_dir, InnoProgress* progress) {
    InnoProgress dummy;
    InnoProgress& prog = progress ? *progress : dummy;
    File f;
    if (!f.open(setup_exe)) return "cannot open " + setup_exe;

    // The offset table: in the setup program's resources, near the start.
    static const uint8_t kMagic[12] = {'r', 'D', 'l', 'P', 't', 'S', 0xcd, 0xe6, 0xd7, 0x7b, 0x0b, 0x2a};
    uint32_t header_offset = 0, data_offset = 0;
    {
        bool found = false;
        std::vector<uint8_t> buf(1 << 20);
        for (uint64_t at = 0; at < std::min<uint64_t>(f.size, 32u << 20) && !found; at += buf.size() - 64) {
            const size_t n = size_t(std::min<uint64_t>(buf.size(), f.size - at));
            if (!f.read(at, buf.data(), n)) break;
            for (size_t i = 0; i + 44 <= n && !found; ++i) {
                if (std::memcmp(&buf[i], kMagic, 12) != 0) continue;
                const uint8_t* t = &buf[i];
                if (crc32(t, 40) != le32(t + 40)) continue;
                // revision, total size, exe offset, exe size, exe CRC, header, data
                header_offset = le32(t + 32), data_offset = le32(t + 36);
                found = true;
            }
            if (n < buf.size()) break;
        }
        if (!found) return "not an Inno Setup installer (or an unknown version)";
    }

    char ver[65] = {};
    if (!f.read(header_offset, ver, 64)) return "setup header cut short";
    const std::string version(ver);
    if (version != "Inno Setup Setup Data (5.5.7) (u)" && version != "Inno Setup Setup Data (5.5.7) (U)")
        return "unsupported installer format: " + version;
    if (data_offset == 0) return "installers with separate .bin files are not supported";

    std::vector<uint8_t> h1, h2;
    uint64_t next = 0, next2 = 0;
    if (std::string e = read_block(f, header_offset + 64, h1, next); !e.empty()) return e;
    if (std::string e = read_block(f, next, h2, next2); !e.empty()) return e;

    // The main header (innoextract's setup::header::load, for 5.5.7 Unicode).
    Cursor c{h1};
    c.strs(32);
    uint32_t n[16];
    for (uint32_t& v : n) v = c.u32();
    const uint32_t languages = n[0], messages = n[1], permissions = n[2], types = n[3], components = n[4],
                   tasks = n[5], directories = n[6], files = n[7], data_entries = n[8];
    // Windows versions 20, colours 8, alpha 1, password 28, disk space 12,
    // log mode, dir-exists warning, privileges, language dialog, detection 5.
    c.skip(20 + 8 + 1 + 28 + 12 + 5);
    const uint64_t compression = c.num(1);  // 0 stored, 1 zlib, 2 bzip2, 3 LZMA1, 4 LZMA2
    // Architectures 2, dir/group pages 2, display size 8, 47 option bits.
    c.skip(2 + 2 + 8 + 6);
    if (compression != 3 && compression != 4) return "unsupported compression in the installer";
    const Method method = compression == 3 ? Method::Lzma1 : Method::Lzma2;

    std::vector<std::string> language_names;
    for (uint32_t i = 0; i < languages; ++i) {
        language_names.push_back(utf8(c.str()));
        c.strs(9);
        c.skip(4 + 16 + 1);
    }
    for (uint32_t i = 0; i < messages; ++i) c.strs(2), c.skip(4);
    for (uint32_t i = 0; i < permissions; ++i) c.strs(1);
    for (uint32_t i = 0; i < types; ++i) c.strs(4), c.skip(20 + 1 + 1 + 8);
    for (uint32_t i = 0; i < components; ++i) c.strs(5), c.skip(8 + 4 + 1 + 20 + 1 + 8);
    for (uint32_t i = 0; i < tasks; ++i) c.strs(6), c.skip(4 + 1 + 20 + 1);
    std::vector<std::string> dirs;
    for (uint32_t i = 0; i < directories; ++i) {
        const std::string name = app_path(utf8(c.str()));
        c.strs(6);
        c.skip(4 + 20 + 2 + 1);
        if (!name.empty()) dirs.push_back(name);
    }
    struct FileEntry {
        std::string dest, langs;
        uint32_t location;
    };
    std::vector<FileEntry> file_list;
    for (uint32_t i = 0; i < files; ++i) {
        FileEntry e;
        c.str();  // source
        e.dest = utf8(c.str());
        c.strs(2);  // font name, assembly name
        c.strs(2);  // components, tasks
        e.langs = utf8(c.str());
        c.strs(3);  // check, after install, before install
        c.skip(20);
        e.location = c.u32();
        c.skip(4 + 8 + 2 + 4 + 1);
        file_list.push_back(e);
    }
    if (c.bad) return "setup header not understood";
    DF_LOG("inno: %s: %u languages (first %s), %u files, %u data entries", version.c_str(), languages,
           language_names.empty() ? "-" : language_names[0].c_str(), files, data_entries);

    Cursor c2{h2};
    std::vector<DataEntry> data(data_entries);
    for (DataEntry& d : data) {
        d.first_slice = c2.u32(), d.last_slice = c2.u32(), d.chunk_offset = c2.u32();
        d.file_offset = c2.num(8), d.file_size = c2.num(8), d.chunk_size = c2.num(8);
        if (c2.need(20)) std::memcpy(d.sha1, &h2[c2.p], 20), c2.p += 20;
        d.filetime = int64_t(c2.num(8));
        c2.skip(8);
        d.flags = uint16_t(c2.num(2));
    }
    if (c2.bad || c2.p != h2.size()) return "setup data list not understood";

    // {app} files. Files only for some languages: the English one when
    // several land on the same path (none of these installers has any).
    std::map<std::string, size_t> chosen;  // path -> file_list index
    for (size_t i = 0; i < file_list.size(); ++i) {
        const FileEntry& e = file_list[i];
        const std::string rel = app_path(e.dest);
        if (rel.empty() || e.location >= data.size()) continue;
        auto it = chosen.find(rel);
        if (it == chosen.end()) chosen[rel] = i;
        else if (e.langs.empty() || e.langs.find("english") != std::string::npos) it->second = i;
    }
    for (auto& [rel, i] : chosen) data[file_list[i].location].dests.push_back(rel);

    // Chunks (solid: several files each), in file order.
    std::map<std::pair<uint32_t, uint64_t>, std::vector<size_t>> chunks;  // (offset, size) -> entries
    uint64_t total = 0;
    for (size_t i = 0; i < data.size(); ++i) {
        const DataEntry& d = data[i];
        if (d.dests.empty()) continue;
        if (d.first_slice != 0 || d.last_slice != 0) return "installers in several parts are not supported";
        if (d.flags & kEncrypted) return "the installer is encrypted";
        chunks[{d.chunk_offset, d.chunk_size}].push_back(i);
    }
    // Also what has to be decoded before each file in its chunk.
    for (auto& [key, list] : chunks) {
        uint64_t end = 0;
        for (size_t i : list) end = std::max(end, data[i].file_offset + data[i].file_size);
        total += end;
    }
    prog.total = total;

    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);
    for (const std::string& d : dirs) std::filesystem::create_directories(out_dir + "/" + d, ec);

    std::vector<uint8_t> buf(1 << 20);
    for (auto& [key, list] : chunks) {
        std::sort(list.begin(), list.end(), [&](size_t a, size_t b) { return data[a].file_offset < data[b].file_offset; });
        const uint64_t at = uint64_t(data_offset) + key.first;
        uint8_t magic[4];
        if (!f.read(at, magic, 4) || std::memcmp(magic, "zlb\x1a", 4) != 0) return "file data damaged (chunk)";
        const Method m = (data[list[0]].flags & kCompressed) ? method : Method::Stored;
        Decoder dec(m, Range{&f, at + 4, at + 4 + key.second});
        uint64_t pos = 0;
        for (size_t idx : list) {
            const DataEntry& d = data[idx];
            if (d.file_offset < pos) return "overlapping files in the installer";
            while (pos < d.file_offset) {  // skip to the file
                if (prog.cancel) return "cancelled";
                const size_t k = size_t(std::min<uint64_t>(buf.size(), d.file_offset - pos));
                if (dec.read(buf.data(), k) != k) return dec.error().empty() ? "file data cut short" : dec.error();
                pos += k;
                prog.done += k;
            }
            std::vector<std::unique_ptr<std::FILE, int (*)(std::FILE*)>> outs;
            for (const std::string& rel : d.dests) {
                const std::string path = out_dir + "/" + rel;
                std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
                std::FILE* o = std::fopen(path.c_str(), "wb");
                if (!o) return "cannot write " + path;
                outs.emplace_back(o, std::fclose);
            }
            Sha1 sha;
            auto emit = [&](const uint8_t* p, size_t k) {
                sha.update(p, k);
                for (auto& o : outs)
                    if (std::fwrite(p, 1, k, o.get()) != k) return false;
                return true;
            };
            if (d.flags & kCallFilter) {  // executables: whole, then filtered
                std::vector<uint8_t> whole(d.file_size);
                if (dec.read(whole.data(), whole.size()) != whole.size())
                    return dec.error().empty() ? "file data cut short" : dec.error();
                call_filter(whole);
                if (!emit(whole.data(), whole.size())) return "cannot write " + d.dests[0] + " (disk full?)";
                pos += d.file_size;
                prog.done += d.file_size;
            } else {
                for (uint64_t left = d.file_size; left;) {
                    if (prog.cancel) return "cancelled";
                    const size_t k = size_t(std::min<uint64_t>(buf.size(), left));
                    if (dec.read(buf.data(), k) != k) return dec.error().empty() ? "file data cut short" : dec.error();
                    if (!emit(buf.data(), k)) return "cannot write " + d.dests[0] + " (disk full?)";
                    left -= k, pos += k;
                    prog.done += k;
                }
            }
            outs.clear();
            uint8_t sum[20];
            sha.final(sum);
            if (std::memcmp(sum, d.sha1, 20) != 0) return "damaged installer: " + d.dests[0] + " fails its checksum";
            for (const std::string& rel : d.dests) set_mtime(out_dir + "/" + rel, d.filetime);
            if (prog.cancel) return "cancelled";
        }
    }
    DF_LOG("inno: unpacked %zu files into %s", chosen.size(), out_dir.c_str());
    return "";
}

}  // namespace df
