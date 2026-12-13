// SPDX-License-Identifier: GPL-2.0-or-later
#include "d3d_raster.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#ifdef __linux__
#include <sched.h>
#endif

#include "../log.h"

namespace df::d3d {

namespace {

// D3DTEXTUREOP, D3DTA_*, D3DBLEND, D3DCMPFUNC, D3DTEXTUREADDRESS values.
enum : uint32_t {
    TOP_DISABLE = 1, TOP_SELECTARG1, TOP_SELECTARG2, TOP_MODULATE, TOP_MODULATE2X, TOP_MODULATE4X, TOP_ADD,
    TOP_ADDSIGNED, TOP_ADDSIGNED2X, TOP_SUBTRACT, TOP_ADDSMOOTH, TOP_BLENDDIFFUSEALPHA, TOP_BLENDTEXTUREALPHA,
    TOP_BLENDFACTORALPHA, TOP_BLENDTEXTUREALPHAPM, TOP_BLENDCURRENTALPHA,
};
enum : uint32_t { TA_DIFFUSE = 0, TA_CURRENT = 1, TA_TEXTURE = 2, TA_TFACTOR = 3, TA_SPECULAR = 4 };
constexpr uint32_t TA_COMPLEMENT = 0x10, TA_ALPHAREPLICATE = 0x20;
enum : uint32_t { CMP_NEVER = 1, CMP_LESS, CMP_EQUAL, CMP_LESSEQUAL, CMP_GREATER, CMP_NOTEQUAL, CMP_GREATEREQUAL };
enum : uint32_t { ADDR_WRAP = 1, ADDR_MIRROR, ADDR_CLAMP, ADDR_BORDER };

struct Color {
    int a, r, g, b;  // 0..255
};

Color unpack(uint32_t c) { return {int(c >> 24), int((c >> 16) & 0xFF), int((c >> 8) & 0xFF), int(c & 0xFF)}; }

inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
inline int mul255(int a, int b) { return (a * b + 128 + ((a * b + 128) >> 8)) >> 8; }  // a*b/255, rounded

bool compare(uint32_t func, uint32_t a, uint32_t b) {  // a FUNC b
    switch (func) {
    case CMP_NEVER: return false;
    case CMP_LESS: return a < b;
    case CMP_EQUAL: return a == b;
    case CMP_LESSEQUAL: return a <= b;
    case CMP_GREATER: return a > b;
    case CMP_NOTEQUAL: return a != b;
    case CMP_GREATEREQUAL: return a >= b;
    default: return true;  // ALWAYS
    }
}

int address(uint32_t mode, int i, int n) {
    switch (mode) {
    case ADDR_MIRROR: {
        int p = i % (2 * n);
        if (p < 0) p += 2 * n;
        return p < n ? p : 2 * n - 1 - p;
    }
    case ADDR_CLAMP:
    case ADDR_BORDER: return i < 0 ? 0 : i >= n ? n - 1 : i;
    default: {
        int p = i % n;
        return p < 0 ? p + n : p;
    }
    }
}

inline int ffloor(float f) {
    const int i = int(f);
    return i - (f < float(i));
}

// A stage's texture as sampled: set up once per primitive. Wrapping a
// power-of-two size (every texture the game makes) is a mask.
struct Sampler {
    const uint32_t* p = nullptr;
    int w = 1, h = 1, wmask = -1, hmask = -1;
    uint32_t au = ADDR_WRAP, av = ADDR_WRAP;
    bool linear = false;
    float fw = 1, fh = 1;

    void set(const Texture& t, const uint32_t* tss) {
        p = t.argb, w = t.w, h = t.h, fw = float(t.w), fh = float(t.h);
        au = tss[TSS_ADDRESSU], av = tss[TSS_ADDRESSV];
        linear = tss[TSS_MAGFILTER] >= 2 || tss[TSS_MINFILTER] >= 2;
        wmask = au == ADDR_WRAP && (w & (w - 1)) == 0 ? w - 1 : -1;
        hmask = av == ADDR_WRAP && (h & (h - 1)) == 0 ? h - 1 : -1;
    }
    int x(int i) const { return wmask >= 0 ? (i & wmask) : address(au, i, w); }
    int y(int i) const { return hmask >= 0 ? (i & hmask) : address(av, i, h); }

    // Texel at (u, v) in texture coordinates (0..1 across the texture).
    Color operator()(float u, float v) const {
        float fu = u * fw, fv = v * fh;
        if (!(std::fabs(fu) < 1e8f && std::fabs(fv) < 1e8f)) fu = fv = 0;  // far off or NaN
        if (!linear) return unpack(p[size_t(y(ffloor(fv))) * w + x(ffloor(fu))]);
        // Bilinear: texel centres at half coordinates; weights in 1/256.
        fu -= 0.5f, fv -= 0.5f;
        const int x0 = ffloor(fu), y0 = ffloor(fv);
        const int wx = int((fu - float(x0)) * 256.0f), wy = int((fv - float(y0)) * 256.0f);
        const int xa = x(x0), xb = x(x0 + 1);
        const uint32_t* ra = p + size_t(y(y0)) * w;
        const uint32_t* rb = p + size_t(y(y0 + 1)) * w;
        const uint32_t c00 = ra[xa], c10 = ra[xb], c01 = rb[xa], c11 = rb[xb];
        // Two channels at a time (the even and odd bytes), 8-bit weights.
        auto lerp2 = [](uint32_t a, uint32_t b, uint32_t w8) {  // a, b: 0x00XX00YY
            return ((a * (256 - w8) + b * w8) >> 8) & 0x00FF00FF;
        };
        const uint32_t wxu = uint32_t(wx), wyu = uint32_t(wy);
        const uint32_t rb_ = lerp2(lerp2(c00 & 0xFF00FF, c10 & 0xFF00FF, wxu), lerp2(c01 & 0xFF00FF, c11 & 0xFF00FF, wxu), wyu);
        const uint32_t ag = lerp2(lerp2((c00 >> 8) & 0xFF00FF, (c10 >> 8) & 0xFF00FF, wxu),
                                  lerp2((c01 >> 8) & 0xFF00FF, (c11 >> 8) & 0xFF00FF, wxu), wyu);
        return {int(ag >> 16), int(rb_ >> 16), int(ag & 0xFF), int(rb_ & 0xFF)};
    }
};

struct Args {
    Color diffuse, specular, current, texture, tfactor;
};

inline Color arg(const Args& in, uint32_t a) {
    Color c;
    switch (a & 0xF) {
    case TA_DIFFUSE: c = in.diffuse; break;
    case TA_TEXTURE: c = in.texture; break;
    case TA_TFACTOR: c = in.tfactor; break;
    case TA_SPECULAR: c = in.specular; break;
    default: c = in.current; break;  // CURRENT
    }
    if (a & TA_COMPLEMENT) c = {255 - c.a, 255 - c.r, 255 - c.g, 255 - c.b};
    if (a & TA_ALPHAREPLICATE) c.r = c.g = c.b = c.a;
    return c;
}

// One channel of a texture operation.
inline int op(uint32_t o, int x, int y, const Args& in) {
    switch (o) {
    case TOP_SELECTARG1: return x;
    case TOP_SELECTARG2: return y;
    case TOP_MODULATE: return mul255(x, y);
    case TOP_MODULATE2X: return clamp255(2 * mul255(x, y));
    case TOP_MODULATE4X: return clamp255(4 * mul255(x, y));
    case TOP_ADD: return clamp255(x + y);
    case TOP_ADDSIGNED: return clamp255(x + y - 128);
    case TOP_ADDSIGNED2X: return clamp255(2 * (x + y - 128));
    case TOP_SUBTRACT: return clamp255(x - y);
    case TOP_ADDSMOOTH: return clamp255(x + y - mul255(x, y));
    case TOP_BLENDDIFFUSEALPHA: return mul255(x, in.diffuse.a) + mul255(y, 255 - in.diffuse.a);
    case TOP_BLENDTEXTUREALPHA: return mul255(x, in.texture.a) + mul255(y, 255 - in.texture.a);
    case TOP_BLENDFACTORALPHA: return mul255(x, in.tfactor.a) + mul255(y, 255 - in.tfactor.a);
    case TOP_BLENDTEXTUREALPHAPM: return clamp255(x + mul255(y, 255 - in.texture.a));
    case TOP_BLENDCURRENTALPHA: return mul255(x, in.current.a) + mul255(y, 255 - in.current.a);
    default: return mul255(x, y);
    }
}

// A texture stage's operations, set up once per primitive.
struct Stage {
    uint32_t cop, ca1, ca2, aop, aa1, aa2;
    int set;
    bool textured;
    Sampler smp;
};

struct Stages {
    Stage st[kStages];
    int n = 0;
    Color tfactor;

    explicit Stages(const State& s) {
        tfactor = unpack(s.rs[RS_TEXTUREFACTOR]);
        for (; n < kStages; ++n) {
            const uint32_t* t = s.tss[n];
            if (t[TSS_COLOROP] == TOP_DISABLE) break;
            Stage& g = st[n];
            g.cop = t[TSS_COLOROP], g.ca1 = t[TSS_COLORARG1], g.ca2 = t[TSS_COLORARG2];
            g.aop = t[TSS_ALPHAOP], g.aa1 = t[TSS_ALPHAARG1], g.aa2 = t[TSS_ALPHAARG2];
            g.set = int(t[TSS_TEXCOORDINDEX] & 1);
            g.textured = s.tex[n].argb != nullptr;
            if (g.textured) g.smp.set(s.tex[n], t);
        }
    }

    // The stages for one pixel.
    Color operator()(Color diffuse, Color specular, const float (*uv)[2]) const {
        Args in;
        in.diffuse = diffuse;
        in.specular = specular;
        in.current = diffuse;
        in.tfactor = tfactor;
        in.texture = {255, 255, 255, 255};  // no texture: as white
        for (int i = 0; i < n; ++i) {
            const Stage& g = st[i];
            if (g.textured) in.texture = g.smp(uv[g.set][0], uv[g.set][1]);
            else in.texture = {255, 255, 255, 255};
            const Color c1 = arg(in, g.ca1), c2 = arg(in, g.ca2);
            Color out = in.current;
            out.r = op(g.cop, c1.r, c2.r, in);
            out.g = op(g.cop, c1.g, c2.g, in);
            out.b = op(g.cop, c1.b, c2.b, in);
            if (g.aop != TOP_DISABLE) out.a = op(g.aop, arg(in, g.aa1).a, arg(in, g.aa2).a, in);
            in.current = out;
        }
        return in.current;
    }
};

int blend_factor(uint32_t f, int channel, Color src, Color dst, int which) {
    // which: 0..2 colour channel (channel = that channel's source/dest value), 3 alpha
    (void)which;
    switch (f) {
    case 1: return 0;                     // ZERO
    case 2: return 255;                   // ONE
    case 3: return channel;               // SRCCOLOR (caller passes the source channel)
    case 4: return 255 - channel;         // INVSRCCOLOR
    case 5: return src.a;                 // SRCALPHA
    case 6: return 255 - src.a;           // INVSRCALPHA
    case 7: return dst.a;                 // DESTALPHA
    case 8: return 255 - dst.a;           // INVDESTALPHA
    case 9: return channel;               // DESTCOLOR (caller passes the dest channel)
    case 10: return 255 - channel;        // INVDESTCOLOR
    case 11: return std::min(src.a, 255 - dst.a);  // SRCALPHASAT
    default: return 255;
    }
}

Color blend(const State& s, Color src, Color dst) {
    uint32_t sf = s.rs[RS_SRCBLEND], df = s.rs[RS_DESTBLEND];
    if (sf == 12) sf = 5, df = 6;  // BOTHSRCALPHA
    if (sf == 13) sf = 6, df = 5;  // BOTHINVSRCALPHA
    auto mix = [&](int sc, int dc) {
        const int fs = blend_factor(sf, sf == 9 || sf == 10 ? dc : sc, src, dst, 0);
        const int fd = blend_factor(df, df == 3 || df == 4 ? sc : dc, src, dst, 0);
        return clamp255(mul255(sc, fs) + mul255(dc, fd));
    };
    return {mix(src.a, dst.a), mix(src.r, dst.r), mix(src.g, dst.g), mix(src.b, dst.b)};
}

Color read_color(const Target& t, int x, int y) {
    const uint8_t* row = t.color + size_t(y) * t.pitch;
    if (t.bpp == 32) {
        uint32_t c;
        std::memcpy(&c, row + 4 * x, 4);
        return {255, int((c >> 16) & 0xFF), int((c >> 8) & 0xFF), int(c & 0xFF)};
    }
    uint16_t c;
    std::memcpy(&c, row + 2 * x, 2);
    const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return {255, (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)};
}

void write_color(const Target& t, int x, int y, Color c) {
    uint8_t* row = t.color + size_t(y) * t.pitch;
    if (t.bpp == 32) {
        const uint32_t v = uint32_t(c.r) << 16 | uint32_t(c.g) << 8 | uint32_t(c.b);
        std::memcpy(row + 4 * x, &v, 4);
    } else {
        const uint16_t v = uint16_t((c.r >> 3) << 11 | (c.g >> 2) << 5 | (c.b >> 3));
        std::memcpy(row + 2 * x, &v, 2);
    }
}

uint32_t zmax(const Target& t) { return t.depth_bpp == 16 ? 0xFFFFu : (t.zbits >= 32 ? 0xFFFFFFFFu : (1u << t.zbits) - 1); }

void write_depth(const Target& t, int x, int y, uint32_t z) {
    uint8_t* row = t.depth + size_t(y) * t.depth_pitch;
    if (t.depth_bpp == 16) {
        const uint16_t v = uint16_t(z);
        std::memcpy(row + 2 * x, &v, 2);
    } else {
        z <<= t.zshift;
        std::memcpy(row + 4 * x, &z, 4);
    }
}

uint32_t depth_value(const Target& t, float z) {
    const double m = zmax(t);
    const double v = std::clamp(double(z), 0.0, 1.0) * m + 0.5;
    return uint32_t(std::min(v, m));
}

// Interpolated values: depth, 1/w, then (times 1/w) diffuse and specular
// ARGB and the two texture coordinate sets.
enum { A_Z, A_RHW, A_DA, A_DR, A_DG, A_DB, A_SA, A_SR, A_SG, A_SB, A_U0, A_V0, A_U1, A_V1, kAttrs };

void attrs_of(const Vertex& v, bool perspective, float* out) {
    const float w = perspective ? v.rhw : 1.0f;
    const Color d = unpack(v.diffuse), s = unpack(v.specular);
    out[A_Z] = v.z;
    out[A_RHW] = w;
    out[A_DA] = float(d.a) * w, out[A_DR] = float(d.r) * w, out[A_DG] = float(d.g) * w, out[A_DB] = float(d.b) * w;
    out[A_SA] = float(s.a) * w, out[A_SR] = float(s.r) * w, out[A_SG] = float(s.g) * w, out[A_SB] = float(s.b) * w;
    out[A_U0] = v.u[0] * w, out[A_V0] = v.v[0] * w, out[A_U1] = v.u[1] * w, out[A_V1] = v.v[1] * w;
}

// What every pixel goes through, set up once per primitive.
struct Pixel {
    const Target& t;
    const State& s;
    Stages stages;
    bool ztest, zwrite, atest, blending, specular, fog, need_spec;
    uint32_t zfunc, aref, afunc, zmask, zshift;
    double zscale;
    Color fogc;
    Pixel(const Target& t_, const State& s_) : t(t_), s(s_), stages(s_) {
        zmask = zmax(t), zscale = double(zmask), zshift = t.depth_bpp == 16 ? 0 : uint32_t(t.zshift);
        ztest = t.depth && s.rs[RS_ZENABLE] != 0, zwrite = t.depth && s.rs[RS_ZWRITEENABLE] != 0;
        zfunc = s.rs[RS_ZFUNC];
        atest = s.rs[RS_ALPHATESTENABLE] != 0, blending = s.rs[RS_ALPHABLENDENABLE] != 0;
        specular = s.rs[RS_SPECULARENABLE] != 0;
        fog = s.rs[RS_FOGENABLE] != 0 && s.rs[RS_FOGTABLEMODE] == 0;
        fogc = unpack(s.rs[RS_FOGCOLOR]);
        aref = s.rs[RS_ALPHAREF] & 0xFF, afunc = s.rs[RS_ALPHAFUNC];
        need_spec = specular || fog;
        for (int i = 0; i < stages.n; ++i)
            for (uint32_t a : {stages.st[i].ca1, stages.st[i].ca2, stages.st[i].aa1, stages.st[i].aa2})
                if ((a & 0xF) == TA_SPECULAR) need_spec = true;
    }
    uint32_t depth_of(float z) const {
        const double v = double(z < 0.0f ? 0.0f : z > 1.0f ? 1.0f : z) * zscale + 0.5;
        return v >= zscale ? zmask : uint32_t(v);
    }
    uint32_t depth_at(int x, int y) const {
        const uint8_t* p = t.depth + size_t(y) * t.depth_pitch;
        if (t.depth_bpp == 16) {
            uint16_t v;
            std::memcpy(&v, p + 2 * x, 2);
            return v;
        }
        uint32_t v;
        std::memcpy(&v, p + 4 * x, 4);
        return (v >> zshift) & zmask;
    }
    // The pixel at x, y with interpolated attributes `at`.
    inline void operator()(int x, int y, const float* at) const {
        uint32_t z = 0;
        if (ztest || zwrite) z = depth_of(at[A_Z]);
        if (ztest && !compare(zfunc, z, depth_at(x, y))) return;
        const float w = 1.0f / at[A_RHW];
        auto c8 = [&](int i) { return clamp255(int(at[i] * w + 0.5f)); };
        const Color diffuse{c8(A_DA), c8(A_DR), c8(A_DG), c8(A_DB)};
        const Color spec = need_spec ? Color{c8(A_SA), c8(A_SR), c8(A_SG), c8(A_SB)} : Color{0, 0, 0, 0};
        const float uv[2][2] = {{at[A_U0] * w, at[A_V0] * w}, {at[A_U1] * w, at[A_V1] * w}};
        Color c = stages(diffuse, spec, uv);
        if (specular) c.r = clamp255(c.r + spec.r), c.g = clamp255(c.g + spec.g), c.b = clamp255(c.b + spec.b);
        if (fog) {
            const int f = spec.a;
            c.r = mul255(c.r, f) + mul255(fogc.r, 255 - f);
            c.g = mul255(c.g, f) + mul255(fogc.g, 255 - f);
            c.b = mul255(c.b, f) + mul255(fogc.b, 255 - f);
        }
        if (atest && !compare(afunc, uint32_t(c.a), aref)) return;
        if (blending) c = blend(s, c, read_color(t, x, y));
        write_color(t, x, y, c);
        if (zwrite) write_depth(t, x, y, z);
    }
};

// Workers for large triangles: their rows split into bands, one per
// thread (rows of one triangle never touch the same pixels, so the picture
// is the same as drawn on one thread). The calling thread takes a band too
// and returns when all are done.
class Workers {
public:
    static Workers& get() {
        static Workers w;
        return w;
    }
    int bands() const { return int(threads_.size()) + 1; }

    void run(const std::function<void(int band)>& job) {
        if (threads_.empty()) return job(0);
        {
            std::lock_guard lock(m_);
            job_ = &job;
            pending_ = int(threads_.size());
            ++generation_;
        }
        go_.notify_all();
        job(0);
        std::unique_lock lock(m_);
        done_.wait(lock, [&] { return pending_ == 0; });
        job_ = nullptr;
    }

private:
    Workers() {
        // Half the machine's threads, at most 7 helpers: the emulated CPU,
        // sound and the window have theirs.
        const unsigned n = std::min(7u, unsigned(usable_cpus()) / 2);
        for (unsigned i = 1; i < n + 1 && n > 0; ++i) threads_.emplace_back([this, i] { loop(int(i)); });
        DF_LOG("d3d: drawing large triangles on %zu threads", threads_.size() + 1);
    }
    ~Workers() {
        {
            std::lock_guard lock(m_);
            quit_ = true;
        }
        go_.notify_all();
        for (auto& t : threads_) t.join();
    }
    void loop(int band) {
        uint64_t seen = 0;
        for (;;) {
            const std::function<void(int)>* job;
            {
                std::unique_lock lock(m_);
                go_.wait(lock, [&] { return quit_ || generation_ != seen; });
                if (quit_) return;
                seen = generation_;
                job = job_;
            }
            (*job)(band);
            std::lock_guard lock(m_);
            if (--pending_ == 0) done_.notify_one();
        }
    }

    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable go_, done_;
    const std::function<void(int)>* job_ = nullptr;
    int pending_ = 0;
    uint64_t generation_ = 0;
    bool quit_ = false;
};

}  // namespace

int usable_cpus() {
    static const int n = [] {
#ifdef __linux__
        cpu_set_t set;
        if (sched_getaffinity(0, sizeof set, &set) == 0 && CPU_COUNT(&set) > 0) return CPU_COUNT(&set);
#endif
        return std::max(1, int(std::thread::hardware_concurrency()));
    }();
    return n;
}

void default_state(State& s, bool has_depth) {
    s = State{};
    s.rs[RS_TEXTUREPERSPECTIVE] = 1;
    s.rs[RS_ZENABLE] = has_depth ? 1 : 0;
    s.rs[8] = 3;                 // FILLMODE: solid
    s.rs[RS_SHADEMODE] = 2;      // Gouraud
    s.rs[RS_ZWRITEENABLE] = 1;
    s.rs[RS_SRCBLEND] = 2;       // ONE
    s.rs[RS_DESTBLEND] = 1;      // ZERO
    s.rs[RS_CULLMODE] = 3;       // CCW
    s.rs[RS_ZFUNC] = CMP_LESSEQUAL;
    s.rs[RS_ALPHAFUNC] = 8;      // ALWAYS
    s.rs[RS_TEXTUREFACTOR] = 0xFFFFFFFF;
    s.rs[3] = ADDR_WRAP;         // TEXTUREADDRESS
    for (int st = 0; st < kStages; ++st) {
        uint32_t* t = s.tss[st];
        t[TSS_COLOROP] = st == 0 ? TOP_MODULATE : TOP_DISABLE;
        t[TSS_ALPHAOP] = st == 0 ? TOP_SELECTARG1 : TOP_DISABLE;
        t[TSS_COLORARG1] = t[TSS_ALPHAARG1] = TA_TEXTURE;
        t[TSS_COLORARG2] = t[TSS_ALPHAARG2] = TA_CURRENT;
        t[TSS_TEXCOORDINDEX] = uint32_t(st);
        t[TSS_ADDRESS] = t[TSS_ADDRESSU] = t[TSS_ADDRESSV] = ADDR_WRAP;
        t[TSS_MAGFILTER] = t[TSS_MINFILTER] = t[TSS_MIPFILTER] = 1;
    }
}

namespace {
bool triangle_px(const Pixel& pixel, const Vertex& a, const Vertex& b0, const Vertex& c0) {
    const State& s = pixel.s;
    // Positions in 1/16 pixel; far-off vertices are not drawn (no clipping:
    // the game asks for none).
    auto fix = [](float f) { return int64_t(std::llround(double(f) * 16.0)); };
    for (const Vertex* v : {&a, &b0, &c0})
        if (!(std::fabs(v->x) < 1e6f && std::fabs(v->y) < 1e6f)) return false;
    int64_t ax = fix(a.x), ay = fix(a.y), bx = fix(b0.x), by = fix(b0.y), cx = fix(c0.x), cy = fix(c0.y);
    int64_t area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
    if (area == 0) return false;
    // Culling by winding as seen on screen (y down): area > 0 is clockwise.
    const uint32_t cull = s.rs[RS_CULLMODE];
    if ((cull == 2 && area > 0) || (cull == 3 && area < 0)) return false;
    const Vertex* B = &b0;
    const Vertex* C = &c0;
    if (area < 0) {  // make it clockwise
        std::swap(B, C);
        std::swap(bx, cx), std::swap(by, cy);
        area = -area;
    }

    const int minx = std::max<int>(s.clip_l, int((std::min({ax, bx, cx}) + 15) >> 4));
    const int maxx = std::min<int>(s.clip_r - 1, int(std::max({ax, bx, cx}) >> 4));
    const int miny = std::max<int>(s.clip_t, int((std::min({ay, by, cy}) + 15) >> 4));
    const int maxy = std::min<int>(s.clip_b - 1, int(std::max({ay, by, cy}) >> 4));
    if (minx > maxx || miny > maxy) return false;

    // Edge functions; top-left rule: a pixel exactly on an edge belongs to
    // the triangle only for top and left edges.
    struct Edge {
        int64_t dx, dy, c;  // E(px, py) = dx * (py*16 - y0) - dy * (px*16 - x0) as A*px + B*py + C
        int64_t A, B;
    } e[3];
    auto edge = [](int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
        Edge g;
        g.dx = x1 - x0, g.dy = y1 - y0;
        g.A = -g.dy * 16, g.B = g.dx * 16;
        g.c = -g.dx * y0 + g.dy * x0;
        const bool top_left = (g.dy == 0 && g.dx > 0) || g.dy < 0;
        if (!top_left) g.c -= 1;
        return g;
    };
    e[0] = edge(bx, by, cx, cy);  // weight of A
    e[1] = edge(cx, cy, ax, ay);  // weight of B
    e[2] = edge(ax, ay, bx, by);  // weight of C

    // Attribute planes over pixel coordinates.
    const bool persp = s.rs[RS_TEXTUREPERSPECTIVE] != 0;
    float va[kAttrs], vb[kAttrs], vc[kAttrs];
    attrs_of(a, persp, va), attrs_of(*B, persp, vb), attrs_of(*C, persp, vc);
    if (s.rs[RS_SHADEMODE] == 1)  // flat: the first vertex's colours
        for (int i = A_DA; i <= A_SB; ++i) vb[i] = va[i] / va[A_RHW] * vb[A_RHW], vc[i] = va[i] / va[A_RHW] * vc[A_RHW];
    const double fx0 = double(ax) / 16, fy0 = double(ay) / 16, fx1 = double(bx) / 16, fy1 = double(by) / 16,
                 fx2 = double(cx) / 16, fy2 = double(cy) / 16;
    const double den = (fx1 - fx0) * (fy2 - fy0) - (fx2 - fx0) * (fy1 - fy0);
    float ddx[kAttrs], ddy[kAttrs], base[kAttrs];  // base: at (minx, miny)
    for (int i = 0; i < kAttrs; ++i) {
        const double d1 = double(vb[i]) - va[i], d2 = double(vc[i]) - va[i];
        ddx[i] = float((d1 * (fy2 - fy0) - d2 * (fy1 - fy0)) / den);
        ddy[i] = float((d2 * (fx1 - fx0) - d1 * (fx2 - fx0)) / den);
        base[i] = float(va[i] + ddx[i] * (minx - fx0) + ddy[i] * (miny - fy0));
    }

    // Rows y0..y1, each only over the span inside all three edges: E(x) =
    // E(minx) + A * (x - minx) >= 0 bounds x from one side for each edge.
    auto rows = [&](int y0, int y1) {
        for (int y = y0; y <= y1; ++y) {
            int lo = minx, hi = maxx;
            for (int k = 0; k < 3 && lo <= hi; ++k) {
                const int64_t A = e[k].A, w = A * minx + e[k].B * y + e[k].c;
                if (A == 0) {
                    if (w < 0) hi = lo - 1;
                } else if (A > 0) {  // E grows with x: from x >= minx + ceil(-w / A)
                    if (w < 0) lo = int(std::max<int64_t>(lo, minx + (-w + A - 1) / A));
                } else {  // E falls with x: up to x <= minx + floor(w / -A)
                    if (w < 0) hi = lo - 1;
                    else hi = int(std::min<int64_t>(hi, minx + w / -A));
                }
            }
            if (lo > hi) continue;
            float at[kAttrs];
            const float dx = float(lo - minx), dy = float(y - miny);
            for (int i = 0; i < kAttrs; ++i) at[i] = base[i] + ddx[i] * dx + ddy[i] * dy;
            for (int x = lo; x <= hi; ++x) {
                pixel(x, y, at);
                for (int i = 0; i < kAttrs; ++i) at[i] += ddx[i];
            }
        }
    };
    // A large triangle: its rows in interleaved bands of 8 over the threads
    // (interleaved so that each thread gets a share of the covered rows).
    const int64_t box = int64_t(maxx - minx + 1) * (maxy - miny + 1);
    Workers& workers = Workers::get();
    if (box >= 8192 && workers.bands() > 1) {
        const int n = workers.bands();
        workers.run([&](int band) {
            for (int y = miny + 8 * band; y <= maxy; y += 8 * n) rows(y, std::min(maxy, y + 7));
        });
    } else {
        rows(miny, maxy);
    }
    return true;
}

// A line from a to b, the last pixel left out (as Direct3D: a strip's
// lines do not draw their shared pixels twice): one pixel per step along
// the major axis.
bool line_px(const Pixel& pixel, const Vertex& a, const Vertex& b) {
    const State& s = pixel.s;
    for (const Vertex* v : {&a, &b})
        if (!(std::fabs(v->x) < 1e6f && std::fabs(v->y) < 1e6f)) return false;
    const bool persp = s.rs[RS_TEXTUREPERSPECTIVE] != 0;
    float va[kAttrs], vb[kAttrs], at[kAttrs], step[kAttrs];
    attrs_of(a, persp, va), attrs_of(b, persp, vb);
    const float dx = b.x - a.x, dy = b.y - a.y;
    const int n = int(std::lround(std::max(std::fabs(dx), std::fabs(dy))));
    if (n == 0) return false;
    for (int i = 0; i < kAttrs; ++i) at[i] = va[i], step[i] = (vb[i] - va[i]) / float(n);
    for (int k = 0; k < n; ++k) {
        const int x = int(std::floor(a.x + dx * float(k) / float(n) + 0.5f));
        const int y = int(std::floor(a.y + dy * float(k) / float(n) + 0.5f));
        if (x >= s.clip_l && x < s.clip_r && y >= s.clip_t && y < s.clip_b) pixel(x, y, at);
        for (int i = 0; i < kAttrs; ++i) at[i] += step[i];
    }
    return true;
}

bool point_px(const Pixel& pixel, const Vertex& a) {
    const State& s = pixel.s;
    if (!(std::fabs(a.x) < 1e6f && std::fabs(a.y) < 1e6f)) return false;
    const int x = int(std::floor(a.x + 0.5f)), y = int(std::floor(a.y + 0.5f));
    if (x < s.clip_l || x >= s.clip_r || y < s.clip_t || y >= s.clip_b) return false;
    float at[kAttrs];
    attrs_of(a, s.rs[RS_TEXTUREPERSPECTIVE] != 0, at);
    pixel(x, y, at);
    return true;
}

}  // namespace

bool triangle(const Target& t, const State& s, const Vertex& a, const Vertex& b, const Vertex& c) {
    return triangle_px(Pixel(t, s), a, b, c);
}
bool line(const Target& t, const State& s, const Vertex& a, const Vertex& b) { return line_px(Pixel(t, s), a, b); }
bool point(const Target& t, const State& s, const Vertex& a) { return point_px(Pixel(t, s), a); }

void draw(const Target& t, const State& s, Primitive type, const Vertex* v, size_t n) {
    const Pixel pixel(t, s);
    switch (type) {
    case Primitive::Points:
        for (size_t i = 0; i < n; ++i) point_px(pixel, v[i]);
        break;
    case Primitive::Lines:
        for (size_t i = 0; i + 1 < n; i += 2) line_px(pixel, v[i], v[i + 1]);
        break;
    case Primitive::Triangles:
        for (size_t i = 0; i + 2 < n; i += 3) triangle_px(pixel, v[i], v[i + 1], v[i + 2]);
        break;
    }
}

void clear(const Target& t, int l, int top, int r, int b, bool color, uint32_t argb, bool depth, float z) {
    l = std::max(l, 0), top = std::max(top, 0), r = std::min(r, t.w), b = std::min(b, t.h);
    if (l >= r || top >= b) return;
    const Color c = unpack(argb);
    const uint32_t zv = t.depth ? depth_value(t, z) : 0;
    for (int y = top; y < b; ++y)
        for (int x = l; x < r; ++x) {
            if (color && t.color) write_color(t, x, y, c);
            if (depth && t.depth) write_depth(t, x, y, zv);
        }
}

}  // namespace df::d3d
