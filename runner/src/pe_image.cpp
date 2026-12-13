// SPDX-License-Identifier: GPL-2.0-or-later
#include "pe_image.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>

#include "guest_memory.h"
#include "log.h"

namespace df {

namespace {

template <typename T>
bool rd(const std::vector<uint8_t>& f, size_t off, T& v) {
    if (off + sizeof v > f.size()) return false;
    std::memcpy(&v, f.data() + off, sizeof v);
    return true;
}

std::string upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

bool pe_load(const std::string& path, PeImage& out) { return pe_load_at(path, out, 0); }

bool pe_load_at(const std::string& path, PeImage& out, uint32_t load_base) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        DF_LOG("cannot open %s", path.c_str());
        return false;
    }
    std::vector<uint8_t> f((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    uint32_t pe = 0, sig = 0;
    if (!rd(f, 0x3C, pe) || !rd(f, pe, sig) || sig != 0x00004550) {
        DF_LOG("%s: not a PE executable", path.c_str());
        return false;
    }
    uint16_t machine = 0, nsect = 0, opt_size = 0, magic = 0;
    rd(f, pe + 4, machine);
    rd(f, pe + 6, nsect);
    rd(f, pe + 20, opt_size);
    const size_t opt = pe + 24;
    rd(f, opt, magic);
    if (machine != 0x14C || magic != 0x10B) {
        DF_LOG("%s: not a 32-bit x86 executable", path.c_str());
        return false;
    }
    uint32_t entry_rva = 0, import_rva = 0, size_of_headers = 0, reloc_rva = 0, reloc_size = 0;
    rd(f, opt + 16, entry_rva);
    rd(f, opt + 28, out.image_base);
    rd(f, opt + 56, out.image_size);
    rd(f, opt + 60, size_of_headers);
    rd(f, opt + 72, out.stack_reserve);
    uint32_t export_rva = 0;
    rd(f, opt + 96, export_rva);
    rd(f, opt + 96 + 8 * 1, import_rva);
    rd(f, opt + 96 + 8 * 5, reloc_rva);
    rd(f, opt + 96 + 8 * 5 + 4, reloc_size);
    const uint32_t preferred = out.image_base;
    if (load_base) out.image_base = load_base;
    out.entry = out.image_base + entry_rva;

    if (!guest_valid(out.image_base, out.image_size) || out.image_base < mem::kStackTop ||
        uint64_t(out.image_base) + out.image_size > mem::kHeapBase) {
        DF_LOG("%s: image at %08x+%x does not fit the address space", path.c_str(), out.image_base, out.image_size);
        return false;
    }

    // Headers, then each section's file data; the rest stays zero (.bss).
    std::memcpy(guest_ptr(out.image_base), f.data(), std::min<size_t>(size_of_headers, f.size()));
    struct Raw { std::string name; uint32_t va, vsize, rawsize, rawptr; };
    std::vector<Raw> raw;
    const size_t table = opt + opt_size;
    for (int i = 0; i < nsect; ++i) {
        const size_t s = table + 40 * i;
        if (s + 40 > f.size()) break;
        Raw r;
        r.name.assign(reinterpret_cast<const char*>(f.data() + s), strnlen(reinterpret_cast<const char*>(f.data() + s), 8));
        rd(f, s + 8, r.vsize);
        rd(f, s + 12, r.va);
        rd(f, s + 16, r.rawsize);
        rd(f, s + 20, r.rawptr);
        raw.push_back(r);
    }
    std::sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) { return a.va < b.va; });
    for (size_t i = 0; i < raw.size(); ++i) {
        Raw& r = raw[i];
        uint32_t end = i + 1 < raw.size() ? raw[i + 1].va : out.image_size;
        uint32_t size = r.vsize ? r.vsize : end - r.va;
        if (r.va + size > out.image_size) {
            DF_LOG("%s: section %s lies outside the image", path.c_str(), r.name.c_str());
            return false;
        }
        if (r.rawptr) {
            uint32_t n = std::min(r.rawsize, size);
            if (size_t(r.rawptr) + n > f.size()) {
                DF_LOG("%s: section %s is cut short", path.c_str(), r.name.c_str());
                return false;
            }
            std::memcpy(guest_ptr(out.image_base + r.va), f.data() + r.rawptr, n);
        }
        out.sections.push_back({r.name, out.image_base + r.va, size});
    }

    // Imports: read from the loaded image (RVAs), names and IAT slots.
    auto in_image = [&](uint32_t rva, uint32_t len) { return rva < out.image_size && len <= out.image_size - rva; };
    for (uint32_t d = import_rva; import_rva && in_image(d, 20); d += 20) {
        const uint32_t base = out.image_base;
        uint32_t ilt = guest_read<uint32_t>(base + d), name_rva = guest_read<uint32_t>(base + d + 12),
                 iat = guest_read<uint32_t>(base + d + 16);
        if (name_rva == 0 && iat == 0) break;
        if (!in_image(name_rva, 1) || !in_image(iat, 4)) {
            DF_LOG("%s: bad import descriptor at %08x", path.c_str(), base + d);
            return false;
        }
        std::string dll = upper(guest_string(base + name_rva, 256));
        uint32_t lookup = ilt ? ilt : iat;
        for (uint32_t k = 0;; ++k) {
            if (!in_image(lookup + 4 * k, 4)) return false;
            uint32_t v = guest_read<uint32_t>(base + lookup + 4 * k);
            if (v == 0) break;
            PeImport imp;
            imp.dll = dll;
            imp.iat = base + iat + 4 * k;
            if (v & 0x80000000u) {
                imp.ordinal = uint16_t(v);
            } else if (in_image(v, 3)) {
                imp.name = guest_string(base + v + 2, 256);  // after the 2-byte hint
            }
            out.imports.push_back(imp);
        }
    }
    // Base relocations: blocks of (page RVA, block size, 16-bit entries).
    for (uint32_t off = 0; reloc_rva && off + 8 <= reloc_size && in_image(reloc_rva + off, 8);) {
        const uint32_t page = guest_read<uint32_t>(out.image_base + reloc_rva + off);
        const uint32_t size = guest_read<uint32_t>(out.image_base + reloc_rva + off + 4);
        if (size < 8 || !in_image(reloc_rva + off, size)) break;
        for (uint32_t i = 8; i + 2 <= size; i += 2) {
            const uint16_t e = guest_read<uint16_t>(out.image_base + reloc_rva + off + i);
            if (e >> 12 == 3) out.relocations.push_back(out.image_base + page + (e & 0xFFF));
        }
        off += size;
    }

    if (out.image_base != preferred) {
        const uint32_t delta = out.image_base - preferred;
        for (uint32_t a : out.relocations) guest_write<uint32_t>(a, guest_read<uint32_t>(a) + delta);
    }
    // Exports by name.
    if (export_rva && in_image(export_rva, 40)) {
        const uint32_t b = out.image_base, e = b + export_rva;
        const uint32_t n = guest_read<uint32_t>(e + 24), funcs = guest_read<uint32_t>(e + 28),
                       names = guest_read<uint32_t>(e + 32), ords = guest_read<uint32_t>(e + 36);
        for (uint32_t i = 0; i < n && in_image(names + 4 * i, 4) && in_image(ords + 2 * i, 2); ++i) {
            const uint16_t o = guest_read<uint16_t>(b + ords + 2 * i);
            if (!in_image(funcs + 4 * o, 4)) continue;
            out.exports[guest_string(b + guest_read<uint32_t>(b + names + 4 * i), 256)] =
                b + guest_read<uint32_t>(b + funcs + 4 * o);
        }
    }

    DF_LOG("loaded %s: base %08x size %x entry %08x, %zu sections, %zu imports, %zu relocations",
           path.c_str(), out.image_base, out.image_size, out.entry, out.sections.size(), out.imports.size(),
           out.relocations.size());
    return true;
}

}  // namespace df
