#include "achievement_options.h"

namespace {

const char *const kPositions[ACHIEVEMENT_AT_COUNT] = {"top_left",    "top_center",    "top_right",
                                                      "bottom_left", "bottom_center", "bottom_right"};

} // namespace

void achievement_register_options(ZcfgRegistry *r, AchievementOptions *out) {
    ZcfgMeta now = {nullptr, ZCFG_APPLY_NOW};
    ZcfgMeta restart = {nullptr, ZCFG_APPLY_RESTART};
    out->enabled = zcfg_register_bool(r, "achievements.enabled", false, &restart);
    out->popups = zcfg_register_bool(r, "achievements.popups", true, &now);
    out->position = zcfg_register_enum(r, "achievements.popup_position", ACHIEVEMENT_AT_TOP_LEFT, kPositions,
                                       ACHIEVEMENT_AT_COUNT, &now);
    out->indicators = zcfg_register_bool(r, "achievements.indicators", true, &now);
    out->indicator_position = zcfg_register_enum(r, "achievements.indicator_position", ACHIEVEMENT_AT_BOTTOM_RIGHT,
                                                 kPositions, ACHIEVEMENT_AT_COUNT, &now);
    out->progress = zcfg_register_bool(r, "achievements.progress", true, &now);
    out->progress_position = zcfg_register_enum(r, "achievements.progress_position", ACHIEVEMENT_AT_BOTTOM_RIGHT,
                                                kPositions, ACHIEVEMENT_AT_COUNT, &now);
    out->sound = zcfg_register_bool(r, "achievements.sound", true, &now);
    out->user = zcfg_register_string(r, "achievements.user", "", &now);
}
