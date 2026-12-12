// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

#include "guest_memory.h"
#include "log.h"

namespace df {

namespace {

constexpr int kOutRate = 44100;

struct Voice {
    uint32_t data = 0, size = 0;
    VoiceFormat fmt;
    bool playing = false, loop = false;
    double pos = 0;  // in frames
    float gain = 1, pan = 0;
};

std::recursive_mutex g_mu;
std::map<int, Voice> g_voices;
int g_next = 1;
SDL_AudioStream* g_stream = nullptr;
std::vector<float> g_mix;

// Without an audio device, positions still move with time.
using Clock = std::chrono::steady_clock;
Clock::time_point g_last_advance = Clock::now();

float sample(const Voice& v, uint32_t frame, int ch) {
    const uint32_t off = frame * uint32_t(v.fmt.bytes_per_frame()) + uint32_t(ch * v.fmt.bits / 8);
    if (off + uint32_t(v.fmt.bits / 8) > v.size) return 0;
    const uint8_t* p = guest_ptr(v.data + off);
    if (v.fmt.bits == 8) return (int(p[0]) - 128) / 128.0f;
    int16_t s;
    std::memcpy(&s, p, 2);
    return s / 32768.0f;
}

// Mix `frames` output frames (stereo) into g_mix, advancing the voices.
void mix(int frames) {
    g_mix.assign(size_t(frames) * 2, 0.0f);
    for (auto& [id, v] : g_voices) {
        if (!v.playing || v.size == 0) continue;
        const uint32_t total = v.size / uint32_t(v.fmt.bytes_per_frame());
        if (total == 0) continue;
        const double step = double(v.fmt.rate) / kOutRate;
        const float lg = v.gain * std::min(1.0f, 1.0f - v.pan), rg = v.gain * std::min(1.0f, 1.0f + v.pan);
        for (int i = 0; i < frames; ++i) {
            uint32_t f = uint32_t(v.pos);
            float l = sample(v, f, 0);
            float r = v.fmt.channels == 2 ? sample(v, f, 1) : l;
            g_mix[2 * i] += l * lg;
            g_mix[2 * i + 1] += r * rg;
            v.pos += step;
            if (v.pos >= total) {
                if (v.loop) {
                    v.pos -= total;
                } else {
                    v.playing = false;
                    v.pos = 0;
                    break;
                }
            }
        }
    }
    for (float& s : g_mix) s = std::clamp(s, -1.0f, 1.0f);
}

void SDLCALL feed(void*, SDL_AudioStream* stream, int additional, int) {
    std::lock_guard lock(g_mu);
    int frames = additional / int(2 * sizeof(float));
    if (frames <= 0) return;
    mix(frames);
    SDL_PutAudioStreamData(stream, g_mix.data(), int(g_mix.size() * sizeof(float)));
    g_last_advance = Clock::now();
}

// No device: advance voices by the time passed, without producing output.
void advance_silent() {
    if (g_stream) return;
    auto now = Clock::now();
    double secs = std::chrono::duration<double>(now - g_last_advance).count();
    g_last_advance = now;
    int frames = int(secs * kOutRate);
    if (frames > 0) mix(std::min(frames, kOutRate));
}

Voice* find(int id) {
    auto it = g_voices.find(id);
    return it == g_voices.end() ? nullptr : &it->second;
}

}  // namespace

bool audio_open() {
    if (g_stream) return true;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        DF_LOG("SDL audio: %s (no sound)", SDL_GetError());
        return false;
    }
    SDL_AudioSpec spec{SDL_AUDIO_F32, 2, kOutRate};
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, nullptr);
    if (!g_stream) {
        DF_LOG("SDL audio device: %s (no sound)", SDL_GetError());
        return false;
    }
    SDL_ResumeAudioStreamDevice(g_stream);
    DF_LOG("audio: %s, %d Hz stereo", SDL_GetCurrentAudioDriver(), kOutRate);
    return true;
}

int voice_new(uint32_t data, uint32_t size, const VoiceFormat& fmt) {
    std::lock_guard lock(g_mu);
    int id = g_next++;
    Voice v;
    v.data = data;
    v.size = size;
    v.fmt = fmt;
    g_voices[id] = v;
    return id;
}

void voice_free(int id) {
    std::lock_guard lock(g_mu);
    g_voices.erase(id);
}

void voice_play(int id, bool loop) {
    std::lock_guard lock(g_mu);
    advance_silent();
    if (Voice* v = find(id)) {
        v->playing = true;
        v->loop = loop;
    }
}

void voice_stop(int id) {
    std::lock_guard lock(g_mu);
    advance_silent();
    if (Voice* v = find(id)) v->playing = false;
}

bool voice_playing(int id) {
    std::lock_guard lock(g_mu);
    advance_silent();
    Voice* v = find(id);
    return v && v->playing;
}

uint32_t voice_position(int id) {
    std::lock_guard lock(g_mu);
    advance_silent();
    Voice* v = find(id);
    return v ? uint32_t(v->pos) * uint32_t(v->fmt.bytes_per_frame()) : 0;
}

void voice_set_position(int id, uint32_t bytes) {
    std::lock_guard lock(g_mu);
    if (Voice* v = find(id)) v->pos = double(bytes / uint32_t(v->fmt.bytes_per_frame()));
}

void voice_set_volume(int id, float gain) {
    std::lock_guard lock(g_mu);
    if (Voice* v = find(id)) v->gain = gain;
}

void voice_set_pan(int id, float pan) {
    std::lock_guard lock(g_mu);
    if (Voice* v = find(id)) v->pan = pan;
}

void voice_set_rate(int id, uint32_t rate) {
    std::lock_guard lock(g_mu);
    if (Voice* v = find(id)) v->fmt.rate = rate;
}

uint32_t voice_rate(int id) {
    std::lock_guard lock(g_mu);
    Voice* v = find(id);
    return v ? v->fmt.rate : 0;
}

}  // namespace df
