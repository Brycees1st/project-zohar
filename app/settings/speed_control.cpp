/* The speed of the game that the player asks for (speed_control.h). */
#include "speed_control.h"

#include "zohar/za_dev.h"
#include "zohar/zlog.h"
#include "zohar/zp.h"
#include "zohar/zr.h"
#include "zohar/zrt.h"
#include "zohar/zstep.h"
#include "zohar/zstr.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

/* The choices of the factor, by name in the settings file. */
const char *const kFactorNames[] = {"1.5", "2", "3", "4"};
const int kFactorPercent[] = {150, 200, 300, 400};
const int kFactorCount = static_cast<int>(sizeof(kFactorNames) / sizeof(kFactorNames[0]));
const char *const kBattleNames[] = {"off", "1.5", "2", "3", "4"};
const char *const kModeNames[] = {"hold", "toggle"};

struct State {
    SpeedStart start;
    bool held = false;          /* the program control is down (hold mode) */
    bool latched = false;       /* switched on: by the toggle mode, or by the command */
    int debug_percent = 0;      /* the debug layer */
    bool in_battle = false;
    bool in_cutscene = false;
    double audio_speed = 1.0;
    bool sync_active = false;
    bool sync_converging = false;
    uint64_t sync_logic_start = 0;
    uint64_t sync_audio_start = 0;
    uint64_t sync_wall_prev = 0;
    uint64_t sync_logic_prev = 0;
    uint64_t sync_audio_prev = 0;
    uint64_t sync_logic_seen = 0;
    uint64_t sync_logic_wall = 0;
    double ema_logic_rate = 1.0;
    int sync_last_speed = ZRT_SPEED_NORMAL;
    ZrtClockMode sync_audio_clock_mode = ZRT_CLOCK_TIMER;
    int last_mode = SPEED_MODE_HOLD;
    SpeedSource source = SPEED_SOURCE_NONE;
    uint64_t present_interval = ~0ull; /* the present interval last set */
    bool started = false;
};
State g;

int option_int(const ZcfgOption *o, int fallback) {
    return o ? zcfg_get_int(o) : fallback;
}

bool fast_forward_on() {
    return g.start.player_layers && (g.held || g.latched);
}

void log_change(SpeedSource before, int percent_before, int percent) {
    if (before == g.source && percent_before == percent)
        return;
    static const char *const kNames[] = {"none", "the debug layer", "the fast forward", "the battle speed"};
    zlog_write(g.start.log, ZLOG_INFO, "game speed %d%% (was %d%%), set by %s, at logic frame %llu", percent,
               percent_before, kNames[g.source], static_cast<unsigned long long>(zrt_clock_frame_count()));
}

/* The present interval at the speed: faster than normal, the game makes more pictures than the
 * display shows. Those that come within three quarters of the period of the pictures at the
 * normal speed (at most of a field) after the last one shown are drawn but not shown, so that the
 * game does not wait for the display, and a display of 240 hertz at double speed still shows 240
 * pictures a second. */
void set_present_interval(int percent) {
    if (!g.start.render)
        return;
    uint64_t interval = 0;
    if (percent > ZRT_SPEED_NORMAL) {
        interval = zrt_clock_field_period_ns();
        if (zstep_active() && !zstep_measured() && zstep_picture_millihertz() > 0)
            interval = std::min<uint64_t>(interval, 1000000000000ull / zstep_picture_millihertz());
        interval = interval * 3 / 4;
    }
    if (interval == g.present_interval)
        return;
    g.present_interval = interval;
    zr_context_set_present_min_interval(g.start.render, interval);
}

void update_audio_speed(int current) {
    const ZrtClockMode clock_mode = zrt_clock_mode();
    const bool audio_clock = clock_mode == ZRT_CLOCK_AUDIO;
    const bool scale_audio = audio_clock || g.in_cutscene;
    const double target_speed = static_cast<double>(current) / static_cast<double>(ZRT_SPEED_NORMAL);
    const double clamped_target = std::clamp(target_speed, 0.25, 4.0);
    const uint64_t audio_now = za_dev_rendered_ns();

    double audio_speed = 1.0;
    if (audio_now == 0) {
        g.sync_active = false;
        g.sync_converging = false;
        g.sync_last_speed = current;
        audio_speed = (scale_audio && current != ZRT_SPEED_NORMAL) ? clamped_target : 1.0;
    } else if (!scale_audio) {
        g.sync_active = false;
        g.sync_converging = false;
        g.sync_last_speed = current;
        audio_speed = 1.0;
    } else if (audio_clock) {
        /* FMV (audio clock mode): audio is master. Normally run at target speed, throttling down
         * only if video falls more than 50 ms behind audio. */
        g.sync_converging = false;
        if (current == ZRT_SPEED_NORMAL) {
            g.sync_active = false;
            g.sync_last_speed = current;
            audio_speed = 1.0;
        } else {
            const uint64_t logic_now = zrt_clock_logic_ns();
            const uint64_t wall_now = zp_time_ns();
            const bool audio_paused_gap = g.sync_active && wall_now > g.sync_wall_prev &&
                                          wall_now - g.sync_wall_prev > 250000000ull &&
                                          audio_now >= g.sync_audio_prev &&
                                          audio_now - g.sync_audio_prev < 50000000ull;
            const bool not_started =
                g.sync_active && audio_now == g.sync_audio_start && logic_now == g.sync_logic_start;
            const bool reset_anchor = !g.sync_active || g.sync_audio_clock_mode != clock_mode || audio_paused_gap ||
                                      not_started || audio_now < g.sync_audio_start || logic_now < g.sync_logic_start;
            if (reset_anchor) {
                g.sync_active = true;
                g.sync_logic_start = logic_now;
                g.sync_audio_start = audio_now;
                g.sync_wall_prev = wall_now;
                g.sync_logic_prev = logic_now;
                g.sync_audio_prev = audio_now;
                g.sync_logic_seen = logic_now;
                g.sync_logic_wall = wall_now;
                g.ema_logic_rate = clamped_target;
                g.sync_last_speed = current;
                g.sync_audio_clock_mode = clock_mode;
                audio_speed = clamped_target;
            } else {
                const uint64_t wall_dt = wall_now > g.sync_wall_prev ? wall_now - g.sync_wall_prev : 0;
                if (wall_dt >= 50000000ull) {
                    const double inst_rate =
                        static_cast<double>(logic_now - g.sync_logic_prev) / static_cast<double>(wall_dt);
                    const double clamped_rate = std::clamp(inst_rate, 0.25, std::max(clamped_target, 1.0) * 1.2);
                    g.ema_logic_rate = 0.30 * clamped_rate + 0.70 * g.ema_logic_rate;
                    g.sync_wall_prev = wall_now;
                    g.sync_logic_prev = logic_now;
                    g.sync_audio_prev = audio_now;
                }
                g.sync_last_speed = current;
                const double dev_rate = za_dev_rate();
                const double expected_audio_ns = static_cast<double>(logic_now - g.sync_logic_start) * dev_rate;
                const double actual_audio_ns = static_cast<double>(audio_now - g.sync_audio_start);
                const double drift_s = (expected_audio_ns - actual_audio_ns) / 1e9;
                const double min_rate = current > ZRT_SPEED_NORMAL ? 0.5 : 0.25;
                audio_speed = drift_s < -0.05
                                  ? std::clamp(clamped_target + 2.5 * (drift_s + 0.05), min_rate, clamped_target)
                                  : clamped_target;
            }
        }
    } else {
        /* In-game cutscene (timer/display clock): logic is master. Maintain a single continuous
         * cutscene anchor across fast-forward toggles so residual drift never accumulates, and
         * evaluate drift/rate at logic tick boundaries to avoid 60/120+ FPS sub-frame jitter. */
        const uint64_t logic_now = zrt_clock_logic_ns();
        const uint64_t wall_now = zp_time_ns();
        const bool speed_changed = current != g.sync_last_speed;
        const bool clock_reset =
            !g.sync_active || g.sync_audio_clock_mode != clock_mode || audio_now < g.sync_audio_start ||
            logic_now < g.sync_logic_start || audio_now < g.sync_audio_prev;
        const bool audio_paused_gap = g.sync_active && wall_now > g.sync_wall_prev &&
                                      wall_now - g.sync_wall_prev > 250000000ull &&
                                      audio_now >= g.sync_audio_prev &&
                                      audio_now - g.sync_audio_prev < 50000000ull;
        if (clock_reset) {
            if (current != ZRT_SPEED_NORMAL) {
                g.sync_active = true;
                g.sync_converging = false;
                g.sync_logic_start = logic_now;
                g.sync_audio_start = audio_now;
                g.sync_wall_prev = wall_now;
                g.sync_logic_prev = logic_now;
                g.sync_audio_prev = audio_now;
                g.sync_logic_seen = logic_now;
                g.sync_logic_wall = wall_now;
                g.ema_logic_rate = clamped_target;
                g.sync_last_speed = current;
                g.sync_audio_clock_mode = clock_mode;
                audio_speed = clamped_target;
            } else {
                g.sync_active = false;
                g.sync_converging = false;
                g.sync_last_speed = current;
                audio_speed = 1.0;
            }
        } else {
            const bool logic_advanced = logic_now != g.sync_logic_seen;
            const bool logic_freeze = !logic_advanced && wall_now > g.sync_logic_wall &&
                                      wall_now - g.sync_logic_wall > 500000000ull;
            if (audio_paused_gap) {
                /* Both audio and logic pause together on focus loss; keep the cutscene anchor
                 * unless logic kept running while audio was frozen, and reset the EMA window. */
                if (logic_now > g.sync_logic_prev && logic_now - g.sync_logic_prev > 100000000ull) {
                    g.sync_logic_start = logic_now;
                    g.sync_audio_start = audio_now;
                }
                g.sync_wall_prev = wall_now;
                g.sync_logic_prev = logic_now;
                g.sync_audio_prev = audio_now;
                g.sync_logic_seen = logic_now;
                g.sync_logic_wall = wall_now;
                g.ema_logic_rate = clamped_target;
            } else if (logic_freeze) {
                /* Logic was frozen >500 ms while audio kept advancing (e.g. scene load): re-anchor
                 * cleanly so the next sequence starts synced without a spurious slowdown. */
                g.sync_logic_start = logic_now;
                g.sync_audio_start = audio_now;
                g.sync_wall_prev = wall_now;
                g.sync_logic_prev = logic_now;
                g.sync_audio_prev = audio_now;
                g.sync_logic_seen = logic_now;
                g.sync_logic_wall = wall_now;
                g.sync_converging = false;
                g.ema_logic_rate = clamped_target;
            }

            if (logic_advanced) {
                g.sync_logic_seen = logic_now;
                g.sync_logic_wall = wall_now;
            }
            const bool logic_stalled = !logic_advanced && wall_now > g.sync_logic_wall &&
                                       wall_now - g.sync_logic_wall > 80000000ull;

            if (speed_changed) {
                /* Reset the rate-measurement window on speed transitions so the previous speed's
                 * rate does not contaminate the first EMA sample at the new speed. */
                g.sync_wall_prev = wall_now;
                g.sync_logic_prev = logic_now;
                g.sync_audio_prev = audio_now;
                g.ema_logic_rate = clamped_target;
                g.sync_last_speed = current;
            } else if (logic_advanced || logic_stalled) {
                const uint64_t wall_dt = wall_now > g.sync_wall_prev ? wall_now - g.sync_wall_prev : 0;
                if (wall_dt >= 50000000ull) {
                    const double inst_rate =
                        static_cast<double>(logic_now - g.sync_logic_prev) / static_cast<double>(wall_dt);
                    const double min_ema = current > ZRT_SPEED_NORMAL ? 0.5 : 0.25;
                    const double clamped_rate = std::clamp(inst_rate, min_ema, std::max(clamped_target, 1.0) * 1.2);
                    g.ema_logic_rate = 0.30 * clamped_rate + 0.70 * g.ema_logic_rate;
                    g.sync_wall_prev = wall_now;
                    g.sync_logic_prev = logic_now;
                    g.sync_audio_prev = audio_now;
                }
            }

            if (!speed_changed && !logic_advanced && !logic_stalled) {
                audio_speed = g.audio_speed;
            } else if (current != ZRT_SPEED_NORMAL) {
                g.sync_converging = false;
                const double dev_rate = za_dev_rate();
                const double expected_audio_ns = static_cast<double>(logic_now - g.sync_logic_start) * dev_rate;
                const double actual_audio_ns = static_cast<double>(audio_now - g.sync_audio_start);
                const double drift_s = (expected_audio_ns - actual_audio_ns) / 1e9;
                const double base_rate = std::min(g.ema_logic_rate, clamped_target);
                const double min_rate = current > ZRT_SPEED_NORMAL ? 0.5 : 0.25;
                const double max_rate = std::min(4.0, std::max(clamped_target * 1.15, 1.25));
                audio_speed = std::clamp(base_rate + 2.5 * drift_s, min_rate, max_rate);
            } else {
                /* Returning to normal speed mid-cutscene: gently converge residual drift > 15 ms
                 * down to <= 8 ms, then hold 1.0 while keeping the cutscene anchor intact so
                 * subsequent fast-forward toggles never accumulate drift. */
                const double dev_rate = za_dev_rate();
                const double expected_audio_ns = static_cast<double>(logic_now - g.sync_logic_start) * dev_rate;
                const double actual_audio_ns = static_cast<double>(audio_now - g.sync_audio_start);
                const double drift_s = (expected_audio_ns - actual_audio_ns) / 1e9;
                const double threshold = g.sync_converging ? 0.008 : 0.015;
                if (std::fabs(drift_s) > threshold) {
                    g.sync_converging = true;
                    const double step = std::max(3.0 * std::fabs(drift_s), 0.08);
                    const double signed_step = drift_s >= 0.0 ? step : -step;
                    audio_speed = std::clamp(1.0 + signed_step, 0.70, 1.35);
                } else {
                    g.sync_converging = false;
                    audio_speed = 1.0;
                }
            }
        }
    }

    const bool snap = (audio_speed == 1.0 || audio_speed == clamped_target);
    if (audio_speed != g.audio_speed && (snap || std::fabs(audio_speed - g.audio_speed) >= 0.01)) {
        g.audio_speed = audio_speed;
        za_dev_set_speed_scale(audio_speed);
    }
}

void apply() {
    SpeedLayers layers;
    layers.debug_percent = g.debug_percent;
    if (g.start.player_layers) {
        layers.fast_forward = fast_forward_on();
        layers.fast_forward_percent = speed_factor_percent(option_int(g.start.options.factor, 1));
        layers.in_battle = g.in_battle;
        layers.battle_percent = speed_battle_percent(option_int(g.start.options.battle, 0));
    }
    SpeedSource source = SPEED_SOURCE_NONE;
    const int percent = speed_resolve(layers, &source);
    const int before = zrt_clock_speed();
    const SpeedSource source_before = g.source;
    g.source = source;
    if (before != percent)
        zrt_clock_set_speed(percent);
    const int current = zrt_clock_speed();
    set_present_interval(current);
    update_audio_speed(current);
    log_change(source_before, before, current);
}

} // namespace

int speed_factor_percent(int choice) {
    return kFactorPercent[std::clamp(choice, 0, kFactorCount - 1)];
}

int speed_battle_percent(int choice) {
    return choice <= 0 ? 0 : speed_factor_percent(choice - 1);
}

void speed_register_options(ZcfgRegistry *r, SpeedOptions *out) {
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    now.description_key = "settings.speed.fast_forward.factor";
    out->factor = zcfg_register_enum(r, "speed.fast_forward.factor", 1, kFactorNames, kFactorCount, &now);
    now.description_key = "settings.speed.fast_forward.mode";
    out->mode = zcfg_register_enum(r, "speed.fast_forward.mode", SPEED_MODE_HOLD, kModeNames, 2, &now);
    now.description_key = "settings.speed.fast_forward.indicator";
    out->indicator = zcfg_register_bool(r, "speed.fast_forward.indicator", true, &now);
    now.description_key = "settings.speed.battle";
    out->battle = zcfg_register_enum(r, "speed.battle", 0, kBattleNames, kFactorCount + 1, &now);
}

int speed_resolve(const SpeedLayers &l, SpeedSource *source) {
    int percent = ZRT_SPEED_NORMAL;
    SpeedSource by = SPEED_SOURCE_NONE;
    if (l.debug_percent != 0 && l.debug_percent != ZRT_SPEED_NORMAL) {
        percent = l.debug_percent;
        by = SPEED_SOURCE_DEBUG;
    } else {
        if (l.in_battle && l.battle_percent > percent) {
            percent = l.battle_percent;
            by = SPEED_SOURCE_BATTLE;
        }
        if (l.fast_forward && l.fast_forward_percent > percent) {
            percent = l.fast_forward_percent;
            by = SPEED_SOURCE_FAST_FORWARD;
        }
        /* Both ask for the same speed: the key is the one the player is using. */
        if (l.fast_forward && l.fast_forward_percent == percent)
            by = SPEED_SOURCE_FAST_FORWARD;
    }
    if (source)
        *source = by;
    return percent;
}

/* ---- The session's layer ---- */

void speed_start(const SpeedStart &start) {
    g = State();
    g.start = start;
    g.started = true;
    g.last_mode = option_int(start.options.mode, SPEED_MODE_HOLD);
}

void speed_stop() {
    if (!g.started)
        return;
    g.debug_percent = 0;
    g.latched = false;
    g.held = false;
    g.in_battle = false;
    g.in_cutscene = false;
    apply();
    g = State();
}

void speed_control_turn() {
    if (!g.started)
        return;
    /* A change of the mode ends what the old one had on. */
    const int mode = option_int(g.start.options.mode, SPEED_MODE_HOLD);
    if (mode != g.last_mode) {
        g.last_mode = mode;
        g.latched = false;
    }
    g.in_battle = g.start.player_layers && g.start.game && g.start.game->in_battle && g.start.game->in_battle();
    g.in_cutscene = g.start.game && g.start.game->in_cutscene && g.start.game->in_cutscene();
    apply();
}

void speed_fast_forward_control(bool down) {
    if (!g.started || !g.start.player_layers)
        return;
    if (option_int(g.start.options.mode, SPEED_MODE_HOLD) == SPEED_MODE_TOGGLE) {
        if (down)
            g.latched = !g.latched;
    } else {
        g.held = down;
    }
}

void speed_set_debug(int percent) {
    if (percent == ZRT_SPEED_NORMAL)
        percent = 0;
    g.debug_percent = percent == 0 ? 0 : std::clamp(percent, 10, 1000);
    if (g.started)
        apply();
}

bool speed_debug_set() {
    return g.debug_percent != 0;
}

void speed_fast_forward_command(int state) {
    g.latched = state < 0 ? !g.latched : state != 0;
    if (g.started)
        apply();
}

SpeedSource speed_source() {
    return g.source;
}

std::string speed_indicator_text() {
    if (g.source != SPEED_SOURCE_FAST_FORWARD && g.source != SPEED_SOURCE_BATTLE)
        return std::string();
    if (!g.start.options.indicator || !zcfg_get_bool(g.start.options.indicator))
        return std::string();
    if (zrt_clock_speed() == ZRT_SPEED_NORMAL)
        return std::string();
    char factor[32];
    std::snprintf(factor, sizeof(factor), "%g", zrt_clock_speed() / 100.0);
    const char *args[] = {factor};
    char text[128];
    zstr_format(text, sizeof(text), g.source == SPEED_SOURCE_BATTLE ? "speed.indicator.battle" : "speed.indicator.fast",
                args, 1);
    return text;
}
