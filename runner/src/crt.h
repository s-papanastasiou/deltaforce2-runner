// SPDX-License-Identifier: GPL-2.0-or-later
// The CRT filter: DOSBox Staging's VGA monitor shaders (MIT, runner/shaders/)
// applied to the game image as it is drawn. Each look only at the size it
// was made for (user, 2026-12-12): on the screen it is named after, with
// the game's lines drawn as many screen rows high as DOSBox Staging's
// crt-auto gives it (2, 3, 4 rows per line):
//   screen 2160 rows high, 4 rows per game line  crt-hyllian, preset vga-4k
//   screen 1440 rows high, 3 rows per game line  crt-hyllian, preset vga-1440p
//   screen 1080 rows high, 2 rows per game line  vga-1080p
// Any other screen or scale: no filter (sharp pixels). So 640x480 on all
// three screens, 512x384 also on 1080p; 800x600 and up never (1024x768 at
// 2x would need a 1536-row screen).
// The caller scales the picture by whole numbers vertically while the filter
// is on, as the shaders expect. Needs SDL's GPU renderer with SPIR-V shaders
// (Vulkan); otherwise the filter is unavailable.
#pragma once
#include <SDL3/SDL.h>

#include <string>

namespace df {

class CrtFilter {
public:
    ~CrtFilter() { shutdown(); }
    // False (and logged) if the renderer cannot run the shaders.
    bool init(SDL_Renderer* ren);
    void shutdown();
    bool available() const { return state_hyllian_ != nullptr; }

    // The look for an image `src_h` lines high drawn `rows` screen rows high
    // on a screen `screen_h` rows high ("vga-1440p", ...), or nullptr if the
    // filter does not apply.
    static const char* preset_for(int src_h, int rows, int screen_h);
    // Whether a screen `screen_h` rows high has a look of its own.
    static bool screen_has_look(int screen_h);

    // Around drawing the game image (src_w x src_h) into `dst` (target
    // pixels) on a screen `screen_h` rows high: begin() returns false if the
    // image is to be drawn plainly.
    bool begin(SDL_Renderer* ren, int src_w, int src_h, const SDL_FRect& dst, int screen_h);
    void end(SDL_Renderer* ren);

    // For checks without a person: draws `tex` filtered as on an out_w x
    // out_h screen (integer vertical scale, centred) into an offscreen image
    // and writes it to `png`. With `fill`, the image fills the height
    // instead (any scale, 4:3), to compare.
    bool render_to_png(SDL_Renderer* ren, SDL_Texture* tex, int src_w, int src_h, int out_w, int out_h,
                       const std::string& png, bool fill = false);

private:
    SDL_GPUDevice* device_ = nullptr;
    SDL_GPUShader* shader_1080p_ = nullptr;
    SDL_GPUShader* shader_hyllian_ = nullptr;
    SDL_GPURenderState* state_1080p_ = nullptr;
    SDL_GPURenderState* state_hyllian_ = nullptr;
};

}  // namespace df
