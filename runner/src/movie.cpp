// SPDX-License-Identifier: GPL-2.0-or-later
#include "movie.h"

#include <SDL3/SDL.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <thread>
#include <vector>

#include "log.h"
#include "video.h"

extern char** environ;

namespace df {

namespace {

// A child process whose standard output we read.
struct Child {
    pid_t pid = -1;
    int fd = -1;

    bool start(const std::vector<std::string>& args) {
        int p[2];
        if (pipe2(p, O_CLOEXEC) != 0) return false;
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, p[1], 1);
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        const int err = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&fa);
        close(p[1]);
        if (err != 0) {
            close(p[0]);
            pid = -1;
            return false;
        }
        fd = p[0];
        return true;
    }
    // Reads exactly n bytes; false at the end of the stream.
    bool read_all(void* buf, size_t n) {
        auto* b = static_cast<uint8_t*>(buf);
        while (n) {
            const ssize_t r = ::read(fd, b, n);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return false;
            b += r;
            n -= size_t(r);
        }
        return true;
    }
    // The process first: a reader of the pipe then sees its end.
    void stop() {
        if (pid > 0) {
            kill(pid, SIGKILL);  // not TERM: ffmpeg would finish its write into a full pipe first
            waitpid(pid, nullptr, 0);
            pid = -1;
        }
        if (fd >= 0) close(fd), fd = -1;
    }
    ~Child() { stop(); }
};

// Bink header: 'BIK' + version, ..., width (0x14), height (0x18), frame rate
// as dividend (0x1c) / divider (0x20).
bool read_header(const std::string& path, int& w, int& h, double& fps) {
    std::ifstream in(path, std::ios::binary);
    uint8_t b[0x24];
    if (!in.read(reinterpret_cast<char*>(b), sizeof b)) return false;
    if (b[0] != 'B' || b[1] != 'I' || b[2] != 'K') return false;
    auto u32 = [&](int o) { return uint32_t(b[o]) | uint32_t(b[o + 1]) << 8 | uint32_t(b[o + 2]) << 16 | uint32_t(b[o + 3]) << 24; };
    w = int(u32(0x14));
    h = int(u32(0x18));
    const uint32_t div = u32(0x20);
    fps = div ? double(u32(0x1c)) / div : 0;
    return w > 0 && w <= 4096 && h > 0 && h <= 4096 && fps > 0 && fps <= 120;
}

}  // namespace

bool movie_available() {
    const char* f = std::getenv("DF_FFMPEG");
    if (f && *f) return access(f, X_OK) == 0;
    const char* path = std::getenv("PATH");
    std::string p = path ? path : "/usr/bin:/bin";
    size_t pos = 0;
    while (pos <= p.size()) {
        const size_t end = p.find(':', pos);
        std::string dir = p.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        if (dir.empty()) dir = ".";
        if (access((dir + "/ffmpeg").c_str(), X_OK) == 0) return true;
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return false;
}

bool movie_play(const std::string& path) {
    int w = 0, h = 0;
    double fps = 0;
    if (!read_header(path, w, h, fps)) {
        DF_LOG("intro: %s is not a Bink video", path.c_str());
        return false;
    }
    const char* ffmpeg = std::getenv("DF_FFMPEG");
    const std::string exe = ffmpeg && *ffmpeg ? ffmpeg : "ffmpeg";

    Child video, sound;
    if (!video.start({exe, "-nostdin", "-v", "error", "-i", path, "-an", "-f", "rawvideo", "-pix_fmt", "bgra", "-"})) {
        DF_LOG("intro: cannot start %s (install ffmpeg for the intro video)", exe.c_str());
        return false;
    }
    std::vector<uint32_t> frame(size_t(w) * size_t(h));
    if (!video.read_all(frame.data(), frame.size() * 4)) {
        DF_LOG("intro: %s decoded nothing (install ffmpeg for the intro video)", exe.c_str());
        return false;
    }

    // The sound: its own stream on the default device, fed by a thread.
    constexpr int kRate = 44100;
    SDL_AudioStream* stream = nullptr;
    std::thread feeder;
    std::atomic<bool> stop_feed{false};
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, kRate};
        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    }
    if (stream && sound.start({exe, "-nostdin", "-v", "error", "-i", path, "-vn", "-f", "f32le", "-ac", "2", "-ar",
                               std::to_string(kRate), "-"})) {
        feeder = std::thread([&] {
            std::vector<uint8_t> buf(1 << 16);
            while (!stop_feed) {
                const ssize_t r = ::read(sound.fd, buf.data(), buf.size());
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) break;
                SDL_PutAudioStreamData(stream, buf.data(), int(r));
            }
        });
    }

    DF_LOG("intro: %s, %dx%d at %.2f frames/s (ffmpeg)", path.c_str(), w, h, fps);
    video_show(true);
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    if (stream) SDL_ResumeAudioStreamDevice(stream);
    bool skipped = false;
    long n = 0;
    for (;;) {
        // Frame n is due at n / fps.
        const auto due = start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(n / fps));
        video_present_xrgb(frame.data(), w, h);
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) {
                SDL_PushEvent(&e);  // for the game, once the video is gone
                skipped = true;
            } else if (e.type == SDL_EVENT_KEY_DOWN &&
                       (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_SPACE || e.key.key == SDLK_RETURN)) {
                skipped = true;
            } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                skipped = true;
            }
        }
        // Scripted runs: their screenshots and exit time (DF_SHOTS, DF_EXIT_AFTER).
        if (video_poll_script()) skipped = true;
        if (skipped) break;
        std::this_thread::sleep_until(due);
        ++n;
        if (!video.read_all(frame.data(), frame.size() * 4)) break;
    }
    DF_LOG("intro: %s after %ld frames", skipped ? "skipped" : "ended", n);

    // At the end let the last of the sound play out; when skipped, stop now.
    if (stream && !skipped) {
        const auto until = Clock::now() + std::chrono::seconds(2);
        while (SDL_GetAudioStreamQueued(stream) > 0 && Clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    stop_feed = true;
    if (sound.pid > 0) {  // ends the feeder's read
        kill(sound.pid, SIGKILL);
        waitpid(sound.pid, nullptr, 0);
        sound.pid = -1;
    }
    if (feeder.joinable()) feeder.join();
    sound.stop();
    if (stream) SDL_DestroyAudioStream(stream);
    video.stop();
    return true;
}

}  // namespace df
