#include "achievement_popup.h"

#include "zohar/za.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <deque>
#include <vector>

namespace {

const uint64_t kShownNs = 6000000000ull; /* how long a popup stays */
const float kFadeInNs = 250e6f, kFadeOutNs = 500e6f;
const size_t kAtOnce = 3;

struct Shown {
    AchievementPopup popup;
    bool sound_on = false;
    uint64_t since = 0; /* 0 while it waits for room */
};

std::deque<Shown> g_popups;
SDL_AudioStream *g_sound = nullptr;

void stop_sound(void) {
    if (g_sound)
        SDL_DestroyAudioStream(g_sound);
    g_sound = nullptr;
}

/* A sound of ui/sounds/ on a stream of its own, beside the game's: at the volume of the whole game. */
void play(int which) {
    const char *base = SDL_GetBasePath();
    if (!base || !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return;
    const std::string path = std::string(base) + "ui/sounds/achievement_unlock.wav";
    SDL_AudioSpec spec = {};
    Uint8 *data = nullptr;
    Uint32 size = 0;
    if (!SDL_LoadWAV(path.c_str(), &spec, &data, &size))
        return;
    stop_sound();
    g_sound = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (g_sound) {
        SDL_SetAudioStreamGain(g_sound, za_mix_master_level());
        SDL_PutAudioStreamData(g_sound, data, static_cast<int>(size));
        SDL_FlushAudioStream(g_sound);
        SDL_ResumeAudioStreamDevice(g_sound);
    }
    SDL_free(data);
}

} // namespace

void achievement_popup_add(const AchievementPopup &popup, bool sound_on) {
    g_popups.push_back({popup, sound_on, 0});
}

void achievement_popup_turn(ZdbgOverlay *overlay, uint64_t now_ns, int place,
                            const AchievementIndicators &indicators) {
    while (!g_popups.empty() && g_popups.front().since && now_ns - g_popups.front().since >= kShownNs)
        g_popups.pop_front();
    std::vector<ZdbgPopup> shown;
    for (size_t i = 0; i < g_popups.size() && i < kAtOnce; i++) {
        Shown &s = g_popups[i];
        if (!s.since) {
            s.since = now_ns;
            if (s.sound_on && s.popup.sound != ACHIEVEMENT_SILENT)
                play(s.popup.sound);
        }
        const float age = static_cast<float>(now_ns - s.since);
        const float left = static_cast<float>(kShownNs) - age;
        const float alpha = std::max(0.0f, std::min({1.0f, age / kFadeInNs, left / kFadeOutNs}));
        shown.push_back({s.popup.title.c_str(), s.popup.text.c_str(), alpha, s.popup.icon.c_str()});
    }
    if (overlay && (!shown.empty() || indicators.progress)) {
        /* The launcher's fonts, loaded when the first popup shows. */
        if (const char *base = SDL_GetBasePath())
            zdbg_overlay_set_popup_fonts(overlay, (std::string(base) + "ui/fonts/Orbitron-Bold.ttf").c_str(),
                                         (std::string(base) + "ui/fonts/SairaSemiCondensed-SemiBold.ttf").c_str());
    }
    if (overlay)
        zdbg_overlay_set_popups(overlay, shown.data(), static_cast<int>(shown.size()), place);
    if (overlay) {
        std::vector<const char *> icons;
        for (const std::string &icon : indicators.challenges)
            icons.push_back(icon.c_str());
        const ZdbgPopup progress = {indicators.progress_title.c_str(), indicators.progress_text.c_str(), 1.0f, nullptr};
        zdbg_overlay_set_indicators(overlay, icons.data(), static_cast<int>(icons.size()),
                                    indicators.progress ? &progress : nullptr, indicators.progress_icon.c_str(),
                                    indicators.indicator_place, indicators.progress_place);
    }
}

void achievement_popup_clear(void) {
    g_popups.clear();
    stop_sound();
}
