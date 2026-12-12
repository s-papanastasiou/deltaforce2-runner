// SPDX-License-Identifier: GPL-2.0-or-later
// KERNEL32 file functions, on the game's view of the file system (files.h).
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <set>
#include <strings.h>

#include "../log.h"
#include "api.h"
#include "files.h"
#include "handles.h"

namespace fs = std::filesystem;

namespace df::win32 {

namespace {

constexpr uint32_t kErrFileNotFound = 2, kErrPathNotFound = 3, kErrAccessDenied = 5, kErrFileExists = 80,
                   kErrNoMoreFiles = 18, kErrInvalidHandle = 6, kErrAlreadyExists = 183;
constexpr uint32_t kGenericWrite = 0x40000000;
constexpr uint32_t kAttrDirectory = 0x10, kAttrArchive = 0x20, kAttrReadOnly = 0x01;

struct ReadEdit {
    std::string win;
    uint64_t offset;
    std::string from, to;
    const char* what;
};
std::vector<ReadEdit>& read_edits() {
    static std::vector<ReadEdit> v;
    return v;
}

struct File : Object {
    int fd = -1;
    std::string win;
    std::vector<const ReadEdit*> edits;  // the read edits that apply (checked at open)
    ~File() override {
        if (fd >= 0) close(fd);
    }
    const char* kind() const override { return "file"; }
};

struct Find : Object {
    std::vector<std::string> names, hosts;
    size_t next = 0;
    const char* kind() const override { return "find search"; }
};

std::shared_ptr<File> file_of(uint32_t h) {
    auto f = handle_as<File>(h);
    if (!f) set_last_error(kErrInvalidHandle);
    return f;
}

// FILETIME: 100 ns units since 1601-01-01 UTC.
constexpr uint64_t kEpochDiff = 116444736000000000ull;
uint64_t to_filetime(std::time_t t) { return uint64_t(t) * 10000000ull + kEpochDiff; }
std::time_t from_filetime(uint64_t ft) { return std::time_t((ft - kEpochDiff) / 10000000ull); }

void put_filetime(uint32_t p, uint64_t ft) {
    guest_write<uint32_t>(p, uint32_t(ft));
    guest_write<uint32_t>(p + 4, uint32_t(ft >> 32));
}
uint64_t get_filetime(uint32_t p) {
    return guest_read<uint32_t>(p) | uint64_t(guest_read<uint32_t>(p + 4)) << 32;
}

uint32_t open_file(const std::string& win, bool write, uint32_t disposition) {
    constexpr uint32_t kCreateNew = 1, kCreateAlways = 2, kOpenExisting = 3, kOpenAlways = 4, kTruncate = 5;
    std::string existing = host_existing(win);
    std::error_code ec;
    if (!existing.empty() && fs::is_directory(existing, ec)) {
        set_last_error(kErrAccessDenied);
        return kInvalidHandle;
    }
    const bool exists = !existing.empty();
    if (disposition == kCreateNew && exists) {
        set_last_error(kErrFileExists);
        return kInvalidHandle;
    }
    if ((disposition == kOpenExisting || disposition == kTruncate) && !exists) {
        set_last_error(kErrFileNotFound);
        DF_TRACE("open %s: not found", win.c_str());
        return kInvalidHandle;
    }
    const bool truncate = disposition == kCreateAlways || disposition == kTruncate;
    const bool needs_write = write || truncate || !exists;
    std::string host;
    int flags = O_CLOEXEC;
    if (needs_write) {
        host = host_for_write(win, exists && !truncate);
        if (host.empty()) {
            set_last_error(kErrAccessDenied);
            return kInvalidHandle;
        }
        flags |= O_RDWR | O_CREAT | (truncate ? O_TRUNC : 0);
    } else {
        host = existing;
        flags |= O_RDONLY;
    }
    int fd = open(host.c_str(), flags, 0644);
    if (fd < 0) {
        set_last_error(kErrPathNotFound);
        DF_LOG("cannot open %s (%s)", host.c_str(), std::strerror(errno));
        return kInvalidHandle;
    }
    auto f = std::make_shared<File>();
    f->fd = fd;
    f->win = full_path(win);
    if (!needs_write)
        for (const ReadEdit& e : read_edits()) {
            if (strcasecmp(e.win.c_str(), f->win.c_str()) != 0) continue;
            std::string have(e.from.size(), '\0');
            if (pread(fd, have.data(), have.size(), off_t(e.offset)) == ssize_t(have.size()) && have == e.from) {
                f->edits.push_back(&e);
                DF_LOG("%s: %s", f->win.c_str(), e.what);
            } else {
                DF_LOG("%s: not as expected at %llu, left as it is (%s)", f->win.c_str(),
                       (unsigned long long)e.offset, e.what);
            }
        }
    DF_TRACE("open %s -> %s%s", f->win.c_str(), host.c_str(), needs_write ? " (write)" : "");
    if (disposition == kOpenAlways || disposition == kCreateAlways) set_last_error(exists ? kErrAlreadyExists : 0);
    return handle_new(f);
}

uint32_t read_file(uint32_t h, uint32_t buf, uint32_t n) {
    auto f = file_of(h);
    if (!f || !guest_valid(buf, n)) return 0xFFFFFFFF;
    const off_t start = f->edits.empty() ? 0 : lseek(f->fd, 0, SEEK_CUR);
    uint32_t total = 0;
    while (total < n) {
        ssize_t r = read(f->fd, guest_ptr(buf + total), n - total);
        if (r <= 0) break;
        total += uint32_t(r);
    }
    for (const ReadEdit* e : f->edits) {
        // The overlap of [start, start + total) and the edit.
        const uint64_t lo = std::max<uint64_t>(uint64_t(start), e->offset),
                       hi = std::min<uint64_t>(uint64_t(start) + total, e->offset + e->to.size());
        if (start >= 0 && lo < hi)
            std::memcpy(guest_ptr(buf + uint32_t(lo - uint64_t(start))), e->to.data() + (lo - e->offset), hi - lo);
    }
    return total;
}

uint32_t write_file(uint32_t h, uint32_t buf, uint32_t n) {
    auto f = file_of(h);
    if (!f || !guest_valid(buf, n)) return 0xFFFFFFFF;
    uint32_t total = 0;
    while (total < n) {
        ssize_t r = write(f->fd, guest_ptr(buf + total), n - total);
        if (r <= 0) break;
        total += uint32_t(r);
    }
    return total;
}

void fill_find_data(uint32_t p, const std::string& name, const std::string& host) {
    std::memset(guest_ptr(p), 0, 320);
    struct stat st{};
    stat(host.c_str(), &st);
    const bool dir = S_ISDIR(st.st_mode);
    guest_write<uint32_t>(p, dir ? kAttrDirectory : kAttrArchive);
    put_filetime(p + 4, to_filetime(st.st_mtime));
    put_filetime(p + 12, to_filetime(st.st_atime));
    put_filetime(p + 20, to_filetime(st.st_mtime));
    guest_write<uint32_t>(p + 28, uint32_t(uint64_t(st.st_size) >> 32));
    guest_write<uint32_t>(p + 32, dir ? 0 : uint32_t(st.st_size));
    guest_put_string(p + 44, 260, name);
    if (name.size() <= 12) guest_put_string(p + 304, 14, name);
}

}  // namespace

void add_read_edit(const std::string& win, uint64_t offset, const std::string& from, const std::string& to,
                   const char* what) {
    if (from.size() != to.size()) return;
    read_edits().push_back({full_path(win), offset, from, to, what});
}

// --- open, read, write ----------------------------------------------------------

uint32_t CreateFileA(Str name, uint32_t access, uint32_t, uint32_t, uint32_t disposition, uint32_t, uint32_t) {
    return open_file(name.str(), (access & kGenericWrite) != 0, disposition);
}

uint32_t ReadFile(uint32_t h, uint32_t buf, uint32_t n, Out<uint32_t> done, uint32_t) {
    uint32_t r = read_file(h, buf, n);
    if (r == 0xFFFFFFFF) return 0;
    done.set(r);
    return 1;
}

uint32_t WriteFile(uint32_t h, uint32_t buf, uint32_t n, Out<uint32_t> done, uint32_t) {
    uint32_t r = write_file(h, buf, n);
    if (r == 0xFFFFFFFF) return 0;
    done.set(r);
    return 1;
}

uint32_t SetFilePointer(uint32_t h, int32_t dist, uint32_t high, uint32_t method) {
    auto f = file_of(h);
    if (!f) return 0xFFFFFFFF;
    int64_t off = dist;
    if (high) off = int64_t(uint64_t(guest_read<uint32_t>(high)) << 32 | uint32_t(dist));
    off_t r = lseek(f->fd, off, method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END);
    if (r < 0) {
        set_last_error(131);  // ERROR_NEGATIVE_SEEK
        return 0xFFFFFFFF;
    }
    if (high) guest_write<uint32_t>(high, uint32_t(uint64_t(r) >> 32));
    return uint32_t(r);
}

uint32_t GetFileSize(uint32_t h, Out<uint32_t> high) {
    auto f = file_of(h);
    if (!f) return 0xFFFFFFFF;
    struct stat st{};
    fstat(f->fd, &st);
    high.set(uint32_t(uint64_t(st.st_size) >> 32));
    return uint32_t(st.st_size);
}

uint32_t GetFileType(uint32_t h) { return handle_as<File>(h) ? 1 : 0; }  // FILE_TYPE_DISK / UNKNOWN
uint32_t FlushFileBuffers(uint32_t h) { return file_of(h) ? 1 : 0; }

// 16-bit style file functions (HFILE_ERROR = -1).
uint32_t _lopen(Str name, uint32_t mode) {
    return open_file(name.str(), (mode & 3) != 0, 3 /* OPEN_EXISTING */);
}
uint32_t _lcreat(Str name, uint32_t) { return open_file(name.str(), true, 2 /* CREATE_ALWAYS */); }
uint32_t _lread(uint32_t h, uint32_t buf, uint32_t n) { return read_file(h, buf, n); }
uint32_t _hread(uint32_t h, uint32_t buf, uint32_t n) { return read_file(h, buf, n); }
uint32_t _lwrite(uint32_t h, uint32_t buf, uint32_t n) { return write_file(h, buf, n); }
uint32_t _hwrite(uint32_t h, uint32_t buf, uint32_t n) { return write_file(h, buf, n); }
uint32_t _llseek(uint32_t h, int32_t off, uint32_t origin) { return SetFilePointer(h, off, 0, origin); }
uint32_t _lclose(uint32_t h) { return handle_close(h) ? 0 : 0xFFFFFFFF; }

// --- folders and names -------------------------------------------------------------

uint32_t GetFileAttributesA(Str name) {
    std::string h = host_existing(name.str());
    if (h.empty()) {
        set_last_error(kErrFileNotFound);
        DF_TRACE("GetFileAttributesA(%s): not found", name.str().c_str());
        return 0xFFFFFFFF;
    }
    std::error_code ec;
    return fs::is_directory(h, ec) ? kAttrDirectory : kAttrArchive;
}

uint32_t DeleteFileA(Str name) {
    std::string win = name.str();
    std::string h = host_existing(win);
    if (h.empty()) {
        set_last_error(kErrFileNotFound);
        return 0;
    }
    std::string w = host_for_write(win, false);
    if (w != h) {
        // Only in the install, which is never changed.
        DF_LOG("DeleteFileA(%s): file in the install, not deleted", win.c_str());
        return 1;
    }
    return unlink(h.c_str()) == 0 ? 1 : 0;
}

uint32_t MoveFileA(Str from, Str to) {
    std::string src = host_existing(from.str());
    if (src.empty()) {
        set_last_error(kErrFileNotFound);
        return 0;
    }
    if (!host_existing(to.str()).empty()) {
        set_last_error(kErrAlreadyExists);
        return 0;
    }
    std::string dst = host_for_write(to.str(), false);
    std::error_code ec;
    if (host_for_write(from.str(), false) == src) fs::rename(src, dst, ec);
    else fs::copy_file(src, dst, ec);  // from the install: copy, the install keeps it
    return ec ? 0 : 1;
}

uint32_t GetCurrentDirectoryA(uint32_t size, uint32_t buf) {
    const std::string& d = current_dir();
    if (size <= d.size()) return uint32_t(d.size()) + 1;
    return guest_put_string(buf, size, d);
}

uint32_t GetFullPathNameA(Str name, uint32_t size, uint32_t buf, Out<uint32_t> file_part) {
    std::string full = full_path(name.str());
    if (size <= full.size()) return uint32_t(full.size()) + 1;
    guest_put_string(buf, size, full);
    size_t slash = full.rfind('\\');
    file_part.set(slash + 1 < full.size() ? buf + uint32_t(slash) + 1 : 0);
    return uint32_t(full.size());
}

// OpenFile(name, OFSTRUCT*, style), after Wine (dlls/kernel32/file.c).
// OFSTRUCT: cBytes, fFixedDisk (BYTEs), nErrCode, Reserved1/2 (WORDs:
// DOS date and time), szPathName[128]. HFILE_ERROR is -1.
uint32_t OpenFile(Str name, uint32_t ofs, uint32_t style) {
    constexpr uint32_t kParse = 0x100, kDelete = 0x200, kCreate = 0x1000, kExist = 0x4000, kReopen = 0x8000;
    if (!ofs) return 0xFFFFFFFF;
    guest_write<uint8_t>(ofs, 136);
    guest_write<uint16_t>(ofs + 2, 0);
    std::string win = (style & kReopen) ? guest_string(ofs + 8, 128) : name.str();
    const std::string full = full_path(win);
    if (full.size() >= 128) {
        set_last_error(13);  // ERROR_INVALID_DATA
        guest_write<uint16_t>(ofs + 2, 13);
        return 0xFFFFFFFF;
    }
    guest_put_string(ofs + 8, 128, full);
    if (style & kParse) {
        guest_write<uint8_t>(ofs + 1, 1);
        return 0;
    }
    uint32_t h;
    if (style & kCreate) {
        h = open_file(full, true, 2 /* CREATE_ALWAYS */);
    } else {
        if (host_existing(full).empty()) {
            set_last_error(kErrFileNotFound);
            guest_write<uint16_t>(ofs + 2, uint16_t(kErrFileNotFound));
            return 0xFFFFFFFF;
        }
        if (style & kDelete) return DeleteFileA(Str{name.addr}) ? 1 : 0xFFFFFFFF;
        h = open_file(full, (style & 3) != 0, 3 /* OPEN_EXISTING */);
    }
    if (h == kInvalidHandle) {
        guest_write<uint16_t>(ofs + 2, uint16_t(get_last_error()));
        return 0xFFFFFFFF;
    }
    if (style & kExist) {  // TRUE instead of a handle
        handle_close(h);
        return 1;
    }
    return h;
}

uint32_t SetEndOfFile(uint32_t h) {
    auto f = file_of(h);
    if (!f) return 0;
    const off_t pos = lseek(f->fd, 0, SEEK_CUR);
    return pos >= 0 && ftruncate(f->fd, pos) == 0 ? 1 : 0;
}

uint32_t FindFirstFileA(Str pattern, uint32_t data) {
    std::string full = full_path(pattern.str());
    size_t slash = full.rfind('\\');
    std::string dir = full.substr(0, slash == 2 ? 3 : slash), pat = full.substr(slash + 1);
    auto find = std::make_shared<Find>();
    std::set<std::string> seen;  // upper case
    for (const std::string& h : host_dirs(dir)) {
        std::error_code ec;
        std::vector<fs::directory_entry> entries(fs::directory_iterator(h, ec), fs::directory_iterator());
        std::sort(entries.begin(), entries.end());
        for (const auto& e : entries) {
            std::string n = e.path().filename().string();
            std::string up = n;
            for (char& c : up) c = char(std::toupper(static_cast<unsigned char>(c)));
            if (!wildcard_match(pat, n) || !seen.insert(up).second) continue;
            find->names.push_back(n);
            find->hosts.push_back(e.path().string());
        }
    }
    DF_TRACE("FindFirstFileA(%s): %zu matches", full.c_str(), find->names.size());
    if (find->names.empty()) {
        set_last_error(kErrFileNotFound);
        return kInvalidHandle;
    }
    fill_find_data(data, find->names[0], find->hosts[0]);
    find->next = 1;
    return handle_new(find);
}

uint32_t FindNextFileA(uint32_t h, uint32_t data) {
    auto f = handle_as<Find>(h);
    if (!f) {
        set_last_error(kErrInvalidHandle);
        return 0;
    }
    if (f->next >= f->names.size()) {
        set_last_error(kErrNoMoreFiles);
        return 0;
    }
    fill_find_data(data, f->names[f->next], f->hosts[f->next]);
    ++f->next;
    return 1;
}

uint32_t FindClose(uint32_t h) { return handle_close(h) ? 1 : 0; }

uint32_t GetVolumeInformationA(Str root, uint32_t label, uint32_t label_size, Out<uint32_t> serial,
                               Out<uint32_t> max_component, Out<uint32_t> flags, uint32_t fs_name,
                               uint32_t fs_name_size) {
    DF_LOG("GetVolumeInformationA(%s)", root.str().c_str());
    if (label && label_size) guest_put_string(label, label_size, "DELTAFORCE");
    serial.set(0x19981030);
    max_component.set(255);
    flags.set(0);
    if (fs_name && fs_name_size) guest_put_string(fs_name, fs_name_size, "FAT32");
    return 1;
}

// --- file times ---------------------------------------------------------------------

uint32_t FileTimeToLocalFileTime(uint32_t in, uint32_t out) {
    std::time_t t = from_filetime(get_filetime(in));
    std::tm lt;
    localtime_r(&t, &lt);
    put_filetime(out, get_filetime(in) + uint64_t(int64_t(lt.tm_gmtoff) * 10000000));
    return 1;
}

uint32_t LocalFileTimeToFileTime(uint32_t in, uint32_t out) {
    std::time_t t = from_filetime(get_filetime(in));
    std::tm lt;
    localtime_r(&t, &lt);
    put_filetime(out, get_filetime(in) - uint64_t(int64_t(lt.tm_gmtoff) * 10000000));
    return 1;
}

uint32_t FileTimeToSystemTime(uint32_t in, uint32_t out) {
    uint64_t ft = get_filetime(in);
    std::time_t t = from_filetime(ft);
    std::tm g;
    gmtime_r(&t, &g);
    const uint16_t v[8] = {uint16_t(g.tm_year + 1900), uint16_t(g.tm_mon + 1), uint16_t(g.tm_wday),
                           uint16_t(g.tm_mday),        uint16_t(g.tm_hour),    uint16_t(g.tm_min),
                           uint16_t(g.tm_sec),         uint16_t(ft / 10000 % 1000)};
    for (int i = 0; i < 8; ++i) guest_write<uint16_t>(out + 2 * i, v[i]);
    return 1;
}

uint32_t FileTimeToDosDateTime(uint32_t in, Out<uint16_t> date, Out<uint16_t> time) {
    std::time_t t = from_filetime(get_filetime(in));
    std::tm g;
    gmtime_r(&t, &g);
    date.set(uint16_t(((g.tm_year - 80) << 9) | ((g.tm_mon + 1) << 5) | g.tm_mday));
    time.set(uint16_t((g.tm_hour << 11) | (g.tm_min << 5) | (g.tm_sec / 2)));
    return 1;
}

uint32_t DosDateTimeToFileTime(uint32_t date, uint32_t time, uint32_t out) {
    std::tm g{};
    g.tm_year = int((date >> 9) & 0x7F) + 80;
    g.tm_mon = int((date >> 5) & 0xF) - 1;
    g.tm_mday = int(date & 0x1F);
    g.tm_hour = int((time >> 11) & 0x1F);
    g.tm_min = int((time >> 5) & 0x3F);
    g.tm_sec = int(time & 0x1F) * 2;
    put_filetime(out, to_filetime(timegm(&g)));
    return 1;
}

DF_API("KERNEL32.DLL", CreateFileA);
DF_API("KERNEL32.DLL", ReadFile);
DF_API("KERNEL32.DLL", WriteFile);
DF_API("KERNEL32.DLL", SetFilePointer);
DF_API("KERNEL32.DLL", GetFileSize);
DF_API("KERNEL32.DLL", GetFileType);
DF_API("KERNEL32.DLL", FlushFileBuffers);
DF_API("KERNEL32.DLL", _lopen);
DF_API("KERNEL32.DLL", _lcreat);
DF_API("KERNEL32.DLL", _lread);
DF_API("KERNEL32.DLL", _hread);
DF_API("KERNEL32.DLL", _lwrite);
DF_API("KERNEL32.DLL", _hwrite);
DF_API("KERNEL32.DLL", _llseek);
DF_API("KERNEL32.DLL", _lclose);
DF_API("KERNEL32.DLL", GetFileAttributesA);
DF_API("KERNEL32.DLL", DeleteFileA);
DF_API("KERNEL32.DLL", MoveFileA);
DF_API("KERNEL32.DLL", GetCurrentDirectoryA);
DF_API("KERNEL32.DLL", GetFullPathNameA);
DF_API("KERNEL32.DLL", OpenFile);
DF_API("KERNEL32.DLL", SetEndOfFile);
DF_API("KERNEL32.DLL", FindFirstFileA);
DF_API("KERNEL32.DLL", FindNextFileA);
DF_API("KERNEL32.DLL", FindClose);
DF_API("KERNEL32.DLL", GetVolumeInformationA);
DF_API("KERNEL32.DLL", FileTimeToLocalFileTime);
DF_API("KERNEL32.DLL", LocalFileTimeToFileTime);
DF_API("KERNEL32.DLL", FileTimeToSystemTime);
DF_API("KERNEL32.DLL", FileTimeToDosDateTime);
DF_API("KERNEL32.DLL", DosDateTimeToFileTime);

}  // namespace df::win32
