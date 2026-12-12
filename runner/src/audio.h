// SPDX-License-Identifier: GPL-2.0-or-later
// Software mixer on SDL3 audio, for DirectSound buffers.
//
// A voice plays PCM straight from guest memory (8/16-bit, mono/stereo, any
// rate) with volume, pan and frequency; looping or once. The mixer runs on
// SDL's audio thread; every function here locks it.
#pragma once
#include <cstdint>

namespace df {

bool audio_open();  // false: no sound (voices still keep time)

struct VoiceFormat {
    uint32_t rate = 22050;
    int channels = 1, bits = 16;
    int bytes_per_frame() const { return channels * bits / 8; }
};

int voice_new(uint32_t guest_data, uint32_t size, const VoiceFormat& fmt);  // id
void voice_free(int id);
void voice_play(int id, bool loop);
void voice_stop(int id);
bool voice_playing(int id);
// Play position in bytes; set it.
uint32_t voice_position(int id);
void voice_set_position(int id, uint32_t bytes);
void voice_set_volume(int id, float gain);  // linear 0..1
void voice_set_pan(int id, float pan);      // -1 left .. +1 right
void voice_set_rate(int id, uint32_t rate);
uint32_t voice_rate(int id);

}  // namespace df
