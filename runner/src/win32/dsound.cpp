// SPDX-License-Identifier: GPL-2.0-or-later
// DirectSound (DirectX 3) on the software mixer (audio.h). Buffer memory is
// guest memory: the game writes samples into it after Lock, and the mixer
// reads them from there.
#include <algorithm>
#include <cmath>

#include "../audio.h"
#include "../guest_heap.h"
#include "../log.h"
#include "api.h"
#include "com.h"

namespace df::win32 {

namespace {

constexpr uint32_t DS_OK = 0, DSERR_INVALIDPARAM = E_INVALIDARG, DSERR_OUTOFMEMORY = E_OUTOFMEMORY,
                   DSERR_INVALIDCALL = 0x88780032, DSERR_BADFORMAT = 0x88780064;
constexpr uint32_t DSBCAPS_PRIMARYBUFFER = 1, DSBCAPS_STATIC = 2, DSBCAPS_LOCSOFTWARE = 8;
constexpr uint32_t DSBSTATUS_PLAYING = 1, DSBSTATUS_LOOPING = 4, DSBPLAY_LOOPING = 1;
constexpr uint32_t DSBLOCK_FROMWRITECURSOR = 1, DSBLOCK_ENTIREBUFFER = 2;

std::vector<std::string> ds_methods() {
    return {"QueryInterface", "AddRef", "Release", "CreateSoundBuffer", "GetCaps", "DuplicateSoundBuffer", "SetCooperativeLevel", "Compact", "GetSpeakerConfig",
            "SetSpeakerConfig", "Initialize"};
}
std::vector<std::string> buffer_methods() {
    return {"QueryInterface", "AddRef", "Release", "GetCaps", "GetCurrentPosition", "GetFormat", "GetVolume",
            "GetPan", "GetFrequency", "GetStatus", "Initialize", "Lock", "Play", "SetCurrentPosition", "SetFormat",
            "SetVolume", "SetPan", "SetFrequency", "Stop", "Unlock", "Restore"};
}
uint32_t vt_sound() { return com_vtable("DSOUND.DLL", "IDirectSound", ds_methods()); }
uint32_t vt_buffer() { return com_vtable("DSOUND.DLL", "IDirectSoundBuffer", buffer_methods()); }

struct Sound : ComObject {};

struct Data {  // sample memory, shared by duplicated buffers
    uint32_t addr = 0, size = 0;
    ~Data() {
        if (addr) heap_free(addr);
    }
};

struct Buffer : ComObject {
    bool primary = false;
    uint32_t flags = 0;
    VoiceFormat fmt;
    std::shared_ptr<Data> data;
    int voice = 0;
    int32_t volume = 0, pan = 0;  // hundredths of a dB
    ~Buffer() override {
        if (voice) voice_free(voice);
    }
};

VoiceFormat read_format(uint32_t wfx) {
    VoiceFormat f;
    f.channels = guest_read<uint16_t>(wfx + 2);
    f.rate = guest_read<uint32_t>(wfx + 4);
    f.bits = guest_read<uint16_t>(wfx + 14);
    return f;
}

void write_format(uint32_t wfx, const VoiceFormat& f) {
    guest_write<uint16_t>(wfx, 1);  // WAVE_FORMAT_PCM
    guest_write<uint16_t>(wfx + 2, uint16_t(f.channels));
    guest_write<uint32_t>(wfx + 4, f.rate);
    guest_write<uint32_t>(wfx + 8, f.rate * uint32_t(f.bytes_per_frame()));
    guest_write<uint16_t>(wfx + 12, uint16_t(f.bytes_per_frame()));
    guest_write<uint16_t>(wfx + 14, uint16_t(f.bits));
}

float db_to_gain(int32_t hundredths) { return hundredths <= -10000 ? 0.0f : std::pow(10.0f, hundredths / 2000.0f); }

void apply_mix(const Buffer& b) {
    if (!b.voice) return;
    voice_set_volume(b.voice, db_to_gain(b.volume));
    // Pan attenuates one side: linear pan p with 1 - |p| = that side's gain.
    float side = db_to_gain(-std::abs(b.pan));
    voice_set_pan(b.voice, b.pan < 0 ? -(1 - side) : (1 - side));
}

std::shared_ptr<Buffer> buf(uint32_t self) { return com_as<Buffer>(self); }

}  // namespace

uint32_t DirectSoundCreate(uint32_t guid, Out<uint32_t> out, uint32_t outer) {
    audio_open();
    out.set(com_new(std::make_shared<Sound>(), vt_sound()));
    return DS_OK;
}

// --- IDirectSound ----------------------------------------------------------------------

uint32_t DS_QueryInterface(uint32_t self, uint32_t riid, Out<uint32_t> out) {
    DF_LOG("IDirectSound::QueryInterface(%s): not supported", guid_string(riid).c_str());
    out.set(0);
    return E_NOINTERFACE;
}
uint32_t DS_AddRef(uint32_t self) { return com_addref(self); }
uint32_t DS_Release(uint32_t self) { return com_release(self); }
uint32_t DS_SetCooperativeLevel(uint32_t self, uint32_t hwnd, uint32_t level) { return DS_OK; }
uint32_t DS_Compact(uint32_t self) { return DS_OK; }
uint32_t DS_GetSpeakerConfig(uint32_t self, Out<uint32_t> cfg) {
    cfg.set(4);  // DSSPEAKER_STEREO
    return DS_OK;
}
uint32_t DS_SetSpeakerConfig(uint32_t self, uint32_t) { return DS_OK; }

uint32_t DS_GetCaps(uint32_t self, uint32_t caps) {
    uint32_t size = guest_read<uint32_t>(caps);
    std::memset(guest_ptr(caps), 0, std::clamp<uint32_t>(size, 4, 96));
    guest_write<uint32_t>(caps, size);
    // DSCAPS_PRIMARYMONO|STEREO|8BIT|16BIT, CONTINUOUSRATE, EMULDRIVER off.
    guest_write<uint32_t>(caps + 4, 0x1 | 0x2 | 0x4 | 0x8 | 0x10);
    guest_write<uint32_t>(caps + 8, 4000);    // dwMinSecondarySampleRate
    guest_write<uint32_t>(caps + 12, 48000);  // dwMaxSecondarySampleRate
    guest_write<uint32_t>(caps + 16, 1);      // dwPrimaryBuffers
    guest_write<uint32_t>(caps + 20, 64);     // dwMaxHwMixingAllBuffers
    guest_write<uint32_t>(caps + 24, 64);     // dwMaxHwMixingStaticBuffers
    guest_write<uint32_t>(caps + 28, 64);     // dwMaxHwMixingStreamingBuffers
    guest_write<uint32_t>(caps + 32, 64);     // dwFreeHwMixingAllBuffers
    guest_write<uint32_t>(caps + 36, 64);
    guest_write<uint32_t>(caps + 40, 64);
    return DS_OK;
}

uint32_t DS_CreateSoundBuffer(uint32_t self, uint32_t desc, Out<uint32_t> out, uint32_t outer) {
    const uint32_t flags = guest_read<uint32_t>(desc + 4);
    const uint32_t bytes = guest_read<uint32_t>(desc + 8);
    const uint32_t wfx = guest_read<uint32_t>(desc + 16);
    auto b = std::make_shared<Buffer>();
    b->flags = flags;
    if (flags & DSBCAPS_PRIMARYBUFFER) {
        b->primary = true;
        b->fmt = {22050, 2, 16};
        DF_LOG("CreateSoundBuffer: primary");
    } else {
        if (!wfx || bytes == 0) return DSERR_INVALIDPARAM;
        b->fmt = read_format(wfx);
        if ((b->fmt.bits != 8 && b->fmt.bits != 16) || b->fmt.channels < 1 || b->fmt.channels > 2)
            return DSERR_BADFORMAT;
        b->data = std::make_shared<Data>();
        b->data->size = bytes;
        b->data->addr = heap_alloc(bytes, 16, true);
        if (!b->data->addr) return DSERR_OUTOFMEMORY;
        b->voice = voice_new(b->data->addr, bytes, b->fmt);
        DF_TRACE("CreateSoundBuffer: %u bytes, %u Hz %d-bit %s", bytes, b->fmt.rate, b->fmt.bits,
                 b->fmt.channels == 2 ? "stereo" : "mono");
    }
    out.set(com_new(b, vt_buffer()));
    return DS_OK;
}

uint32_t DS_DuplicateSoundBuffer(uint32_t self, uint32_t orig, Out<uint32_t> out) {
    auto o = buf(orig);
    if (!o || o->primary) return DSERR_INVALIDCALL;
    auto b = std::make_shared<Buffer>();
    b->flags = o->flags;
    b->fmt = o->fmt;
    b->data = o->data;
    b->voice = voice_new(b->data->addr, b->data->size, b->fmt);
    b->volume = o->volume;
    b->pan = o->pan;
    apply_mix(*b);
    out.set(com_new(b, vt_buffer()));
    return DS_OK;
}

// --- IDirectSoundBuffer ----------------------------------------------------------------

uint32_t DSB_QueryInterface(uint32_t self, uint32_t riid, Out<uint32_t> out) {
    DF_LOG("IDirectSoundBuffer::QueryInterface(%s): not supported", guid_string(riid).c_str());
    out.set(0);
    return E_NOINTERFACE;
}
uint32_t DSB_AddRef(uint32_t self) { return com_addref(self); }
uint32_t DSB_Release(uint32_t self) { return com_release(self); }
uint32_t DSB_Restore(uint32_t self) { return DS_OK; }
uint32_t DSB_Initialize(uint32_t self, uint32_t, uint32_t) { return 0x88780082; }  // DSERR_ALREADYINITIALIZED

uint32_t DSB_GetCaps(uint32_t self, uint32_t caps) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    guest_write<uint32_t>(caps + 4, b->flags | DSBCAPS_LOCSOFTWARE);
    guest_write<uint32_t>(caps + 8, b->data ? b->data->size : 0);
    guest_write<uint32_t>(caps + 12, 0);
    guest_write<uint32_t>(caps + 16, 0);
    return DS_OK;
}

uint32_t DSB_GetFormat(uint32_t self, uint32_t wfx, uint32_t size, Out<uint32_t> written) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    if (wfx && size >= 16) write_format(wfx, b->fmt);
    if (wfx && size >= 18) guest_write<uint16_t>(wfx + 16, 0);
    written.set(18);
    return DS_OK;
}

uint32_t DSB_SetFormat(uint32_t self, uint32_t wfx) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    b->fmt = read_format(wfx);
    DF_LOG("primary buffer format %u Hz %d-bit %d channel(s)", b->fmt.rate, b->fmt.bits, b->fmt.channels);
    return DS_OK;
}

uint32_t DSB_GetCurrentPosition(uint32_t self, Out<uint32_t> play, Out<uint32_t> write) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    if (!b->voice) {
        play.set(0);
        write.set(0);
        return DS_OK;
    }
    uint32_t p = voice_position(b->voice);
    // The write cursor is a little ahead of the play cursor (~15 ms).
    uint32_t ahead = (b->fmt.rate * uint32_t(b->fmt.bytes_per_frame()) * 15 / 1000) & ~3u;
    play.set(p);
    write.set((p + ahead) % b->data->size);
    return DS_OK;
}

uint32_t DSB_SetCurrentPosition(uint32_t self, uint32_t pos) {
    auto b = buf(self);
    if (!b || !b->voice) return DSERR_INVALIDCALL;
    voice_set_position(b->voice, pos % b->data->size);
    return DS_OK;
}

uint32_t DSB_GetStatus(uint32_t self, Out<uint32_t> status) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    uint32_t s = 0;
    if (b->primary) s = DSBSTATUS_PLAYING | DSBSTATUS_LOOPING;
    else if (voice_playing(b->voice)) s = DSBSTATUS_PLAYING;
    status.set(s);
    return DS_OK;
}

uint32_t DSB_Play(uint32_t self, uint32_t, uint32_t, uint32_t flags) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    if (b->voice) voice_play(b->voice, (flags & DSBPLAY_LOOPING) != 0);
    return DS_OK;
}

uint32_t DSB_Stop(uint32_t self) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    if (b->voice) voice_stop(b->voice);
    return DS_OK;
}

uint32_t DSB_Lock(uint32_t self, uint32_t offset, uint32_t bytes, Out<uint32_t> p1, Out<uint32_t> n1,
                  Out<uint32_t> p2, Out<uint32_t> n2, uint32_t flags) {
    auto b = buf(self);
    if (!b || !b->data) return DSERR_INVALIDCALL;
    const uint32_t size = b->data->size;
    if (flags & DSBLOCK_FROMWRITECURSOR) {
        uint32_t ahead = (b->fmt.rate * uint32_t(b->fmt.bytes_per_frame()) * 15 / 1000) & ~3u;
        offset = (voice_position(b->voice) + ahead) % size;
    }
    if (flags & DSBLOCK_ENTIREBUFFER) bytes = size;
    if (offset >= size || bytes > size) return DSERR_INVALIDPARAM;
    const uint32_t first = std::min(bytes, size - offset);
    p1.set(b->data->addr + offset);
    n1.set(first);
    p2.set(first < bytes ? b->data->addr : 0);
    n2.set(bytes - first);
    return DS_OK;
}

uint32_t DSB_Unlock(uint32_t self, uint32_t, uint32_t, uint32_t, uint32_t) { return DS_OK; }

uint32_t DSB_GetVolume(uint32_t self, Out<int32_t> v) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    v.set(b->volume);
    return DS_OK;
}
uint32_t DSB_SetVolume(uint32_t self, int32_t v) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    b->volume = std::clamp(v, -10000, 0);
    apply_mix(*b);
    return DS_OK;
}
uint32_t DSB_GetPan(uint32_t self, Out<int32_t> v) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    v.set(b->pan);
    return DS_OK;
}
uint32_t DSB_SetPan(uint32_t self, int32_t v) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    b->pan = std::clamp(v, -10000, 10000);
    apply_mix(*b);
    return DS_OK;
}
uint32_t DSB_GetFrequency(uint32_t self, Out<uint32_t> f) {
    auto b = buf(self);
    if (!b) return DSERR_INVALIDPARAM;
    f.set(b->voice ? voice_rate(b->voice) : b->fmt.rate);
    return DS_OK;
}
uint32_t DSB_SetFrequency(uint32_t self, uint32_t f) {
    auto b = buf(self);
    if (!b || !b->voice) return DSERR_INVALIDCALL;
    voice_set_rate(b->voice, f ? f : b->fmt.rate);  // 0: the buffer's own rate
    return DS_OK;
}

DF_API("DSOUND.DLL", DirectSoundCreate);
#define DS_M(IFACE, NAME, FN) DF_API_AS("DSOUND.DLL", #IFACE "::" #NAME, FN)
DS_M(IDirectSound, QueryInterface, DS_QueryInterface);
DS_M(IDirectSound, AddRef, DS_AddRef);
DS_M(IDirectSound, Release, DS_Release);
DS_M(IDirectSound, SetCooperativeLevel, DS_SetCooperativeLevel);
DS_M(IDirectSound, Compact, DS_Compact);
DS_M(IDirectSound, GetSpeakerConfig, DS_GetSpeakerConfig);
DS_M(IDirectSound, SetSpeakerConfig, DS_SetSpeakerConfig);
DS_M(IDirectSound, GetCaps, DS_GetCaps);
DS_M(IDirectSound, CreateSoundBuffer, DS_CreateSoundBuffer);
DS_M(IDirectSound, DuplicateSoundBuffer, DS_DuplicateSoundBuffer);
DS_M(IDirectSoundBuffer, QueryInterface, DSB_QueryInterface);
DS_M(IDirectSoundBuffer, AddRef, DSB_AddRef);
DS_M(IDirectSoundBuffer, Release, DSB_Release);
DS_M(IDirectSoundBuffer, Restore, DSB_Restore);
DS_M(IDirectSoundBuffer, Initialize, DSB_Initialize);
DS_M(IDirectSoundBuffer, GetCaps, DSB_GetCaps);
DS_M(IDirectSoundBuffer, GetFormat, DSB_GetFormat);
DS_M(IDirectSoundBuffer, SetFormat, DSB_SetFormat);
DS_M(IDirectSoundBuffer, GetCurrentPosition, DSB_GetCurrentPosition);
DS_M(IDirectSoundBuffer, SetCurrentPosition, DSB_SetCurrentPosition);
DS_M(IDirectSoundBuffer, GetStatus, DSB_GetStatus);
DS_M(IDirectSoundBuffer, Play, DSB_Play);
DS_M(IDirectSoundBuffer, Stop, DSB_Stop);
DS_M(IDirectSoundBuffer, Lock, DSB_Lock);
DS_M(IDirectSoundBuffer, Unlock, DSB_Unlock);
DS_M(IDirectSoundBuffer, GetVolume, DSB_GetVolume);
DS_M(IDirectSoundBuffer, SetVolume, DSB_SetVolume);
DS_M(IDirectSoundBuffer, GetPan, DSB_GetPan);
DS_M(IDirectSoundBuffer, SetPan, DSB_SetPan);
DS_M(IDirectSoundBuffer, GetFrequency, DSB_GetFrequency);
DS_M(IDirectSoundBuffer, SetFrequency, DSB_SetFrequency);

}  // namespace df::win32
