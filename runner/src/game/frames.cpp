// SPDX-License-Identifier: GPL-2.0-or-later
// Frames between the game's ticks, the camera interpolated (--fps N, the
// launcher's Frame rate; DF_FPS=N does the same). The same as the DF1
// runner's, at Df2.exe's addresses.
//
// The main loop (FUN_00468ab0) runs the current state's tick ([s+0x24],
// s = [0x6772f0]) for every 16 ms that have passed, then draws once
// ([s+0x28]); while less than 16 ms have passed it calls Sleep(0)
// (0x468b08). So the game draws at 62.5 frames/s, its tick rate.
//
// In a mission (draw FUN_00465e40) this draws more frames after that
// Sleep(0), up to N a second, and every frame's camera is placed between
// the last two ticks' by the time since the last tick: the picture is one
// tick (16 ms) behind, and moves smoothly. Only the camera: objects still
// move in ticks. With vsync on, the display's refresh paces the frames
// instead of N (one new frame per refresh).
//
// The camera: FUN_00413dd0 (from the world render at 0x466111) puts it at
// 0xbf2b48: x, y, z, then three angles (2^32 a turn), from the viewed
// object [0xbf2b44] (its +0x24..+0x38) or the third-person and fly-by
// modes ([0xbf2b40] 1-3). The render copies it right after. The mission
// tick reads it too (the sound listener, FUN_00418c80), so after each draw
// it is put back as computed. The viewed object's position and angles are
// blended and put back the same way (see Cam). An extra frame also puts
// back what the draw counts or flags for the tick: the frame counter
// 0x67d3ec (frames/s shown every 62 ticks), the drawn flag 0x67d410, and
// the fly-by camera's spot 0xbf2b60..0xbf2b6c, which the camera function
// moves when the viewed object gets far from it.
// DF_FPS_LOG=1 logs each frame's time, blend and camera.
#include <chrono>
#include <cstdlib>

#include "../log.h"
#include "../settings.h"
#include "native.h"

namespace df::game {

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kCam = 0xbf2b48, kCamObject = 0xbf2b44, kCamMode = 0xbf2b40;
constexpr uint32_t kFlyBy = 0xbf2b60;  // x, y, z
constexpr uint32_t kState = 0x6772f0, kMissionDraw = 0x465e40;
constexpr uint32_t kFrames = 0x67d3ec, kDrawn = 0x67d410;
constexpr double kTick = 0.016;

// What is blended: the camera (v[0..5]) and the viewed object's position
// and angles (+0x24..+0x38, v[6..11]): objects are drawn where they are,
// so the player's own gun, drawn at the object, would otherwise be a
// fraction of a tick away from the blended camera on every frame (seen in
// DF1 as two guns at 120 frames/s).
struct Cam {
    int32_t v[12];
};
constexpr int kVals = 12;

uint32_t val_addr(uint32_t object, int i) {
    return i < 6 ? kCam + 4 * uint32_t(i) : object + 0x24 + 4 * uint32_t(i - 6);
}
Cam read_cam(uint32_t object) {
    Cam c{};
    for (int i = 0; i < kVals; ++i)
        if (i < 6 || object) c.v[i] = ld<int32_t>(val_addr(object, i));
    return c;
}
void write_cam(uint32_t object, const Cam& c) {
    for (int i = 0; i < kVals; ++i)
        if (i < 6 || object) st(val_addr(object, i), c.v[i]);
}

int fps() {
    static const int v = [] {
        if (const char* e = std::getenv("DF_FPS"); e && *e) {
            const int n = std::atoi(e);
            return n > 62 ? n : 120;
        }
        return settings().fps;
    }();
    return v;
}
bool on() { return fps() > 62; }

struct State {
    bool extra = false;        // drawing an extra frame
    bool have = false;         // prev/cur hold two ticks' cameras
    Cam prev{}, cur{};         // the camera at the last two ticks (as computed)
    uint32_t object = 0, mode = 0;
    Clock::time_point tick{};   // when the last tick's frame was drawn
    Clock::time_point frame{};  // when the last frame was drawn
    bool saved = false;         // the computed camera to put back after the draw
    uint32_t saved_object = 0;
    Cam computed{};
};
State g;

double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// 0x466116: mov eax,[0xbf2b50], right after FUN_00413dd0 computed the camera.
DF_HOOK(0x466116, frame_camera, on) {
    {
        const uint32_t object = ld<uint32_t>(kCamObject), mode = ld<uint32_t>(kCamMode);
        const Cam c = read_cam(object);
        if (!g.extra) {  // the frame right after a tick: the new camera
            int64_t jump = 0;
            for (int i = 0; i < 3; ++i) jump += std::abs(int64_t(c.v[i]) - g.cur.v[i]);
            const bool snap = !g.have || object != g.object || mode != g.mode || jump > 0x100000;
            g.prev = snap ? c : g.cur;
            g.cur = c;
            g.have = true;
            g.object = object;
            g.mode = mode;
            g.tick = Clock::now();
        }
        double a = since(g.tick) / kTick;
        if (a > 1) a = 1;
        Cam b;
        for (int i = 0; i < kVals; ++i) {
            // Differences in 32 bits: angles wrap (2^32 a turn).
            const int32_t d = int32_t(uint32_t(g.cur.v[i]) - uint32_t(g.prev.v[i]));
            b.v[i] = int32_t(uint32_t(g.prev.v[i]) + uint32_t(int32_t(d * a)));
        }
        static const bool log = std::getenv("DF_FPS_LOG") != nullptr;
        if (log)
            DF_LOG("frame %.4f %s a %.3f x %d y %d z %d yaw %08x", since(Clock::time_point{}), g.extra ? "extra" : "tick ",
                   a, b.v[0], b.v[1], b.v[2], uint32_t(b.v[3]));
        g.computed = c;
        g.saved_object = object;
        g.saved = true;
        write_cam(object, b);
        g.frame = Clock::now();
    }
    r.eax = ld<uint32_t>(0xbf2b50);
    r.eip = 0x46611b;
}

void put_back() {
    if (g.saved) write_cam(g.saved_object, g.computed);
    g.saved = false;
}

// 0x468b3f: mov eax,[0x4f6bb0], after the loop's draw (or none).
DF_HOOK(0x468b3f, frame_done, on) {
    put_back();
    r.eax = ld<uint32_t>(0x4f6bb0);
    r.eip = 0x468b44;
}

// 0x468b0e: jmp 0x468b68, right after Sleep(0) (less than 16 ms since the
// last tick; EBX, the state's end flag, is 0 here).
DF_HOOK(0x468b0e, idle_after_sleep, on) {
    const uint32_t s = ld<uint32_t>(kState);
    if (g.have && s && ld<uint32_t>(s + 0x28) == kMissionDraw) {
        // With vsync the display sets the pace (each frame waits for its
        // refresh): a frame whenever the game is idle, at most 240 a second
        // in case the driver does not wait. Without, N a second.
        static const bool vsync = settings().vsync;
        const double interval = vsync ? 1.0 / 240 : 1.0 / fps();
        const double to_tick = kTick - since(g.tick);
        if (since(g.frame) >= interval && to_tick >= interval / 2) {
            const uint32_t frames = ld<uint32_t>(kFrames), drawn = ld<uint32_t>(kDrawn);
            uint32_t fly[3];
            for (int i = 0; i < 3; ++i) fly[i] = ld<uint32_t>(kFlyBy + 4 * uint32_t(i));
            g.extra = true;
            call_function(r, kMissionDraw, {}, 0);
            g.extra = false;
            put_back();
            st(kFrames, frames);
            st(kDrawn, drawn);
            for (int i = 0; i < 3; ++i) st(kFlyBy + 4 * uint32_t(i), fly[i]);
        }
    }
    r.eip = 0x468b68;
}

}  // namespace

}  // namespace df::game
