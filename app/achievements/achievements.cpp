#include "achievements.h"

#include "achievement_account.h"
#include "achievements_module.h"
#include "ui_strings.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <SDL3/SDL.h>

#include <cctype>
#include <algorithm>
#include <fstream>
#include <memory>
#include <sstream>
#include <rc_error.h>

#include <string>

struct AchievementsRun {
    const AchievementsModule *m = nullptr;
    const AchievementOptions *options = nullptr;
    const ZGameAchievements *game = nullptr;
    rc_client_t *client = nullptr;
    std::string hash, data_folder, dump_path, list_path;
    int log = 0;
    uint64_t frames = 0;
    bool loaded = false;
    std::vector<AchievementPopup> popups;
    std::vector<std::pair<uint32_t, std::string>> challenges; /* the running ones: id and icon file */
    AchievementIndicators progress;                           /* only its progress fields */
    std::string user, token;                                  /* who is signed in, for an unlock sent again */
    std::string game_id;                                      /* the game, for the same */
    bool offline = false;                                     /* the server cannot be reached right now */
    std::vector<uint32_t> session_unlocks;                    /* unlocks this run sent to the client, not yet confirmed */
};

namespace {

AchievementsRun *g_run = nullptr;

/* The server's note about a program it does not know, sent as an achievement that unlocks at once.
 * It says that hardcore unlocks cannot be earned, and this program offers casual mode only. */
constexpr uint32_t kUnknownProgramNote = 101000001;

uint32_t read_memory(uint32_t address, uint8_t *buffer, uint32_t size) {
    return g_run && g_run->game->read ? g_run->game->read(address, buffer, size) : 0;
}

void log_line(int level, const char *text) {
    if (g_run)
        zlog_write(g_run->log, level == 2 ? ZLOG_ERROR : level == 1 ? ZLOG_WARN : ZLOG_INFO, "%s", text);
}

void show(const std::string &title, const std::string &text, int sound, const std::string &icon = "") {
    if (g_run)
        g_run->popups.push_back({title, text, sound, icon});
}

/* A word about the achievements themselves. */
void tell(const std::string &text) {
    show(ui_text("settings.group.achievements"), text, ACHIEVEMENT_SILENT);
}

bool on(const ZcfgOption *o) {
    return o && zcfg_get_bool(o);
}

/* The file of an achievement's badge, fetched into the badges folder if it is not there yet; "" for
 * a run without one. */
/* A badge name from the server becomes a file name, so only plain letters, digits, '_' and '-' pass. */
bool safe_badge_name(const std::string &name) {
    if (name.empty() || name.size() > 64)
        return false;
    for (const char c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
            return false;
    return true;
}

std::string badge_file(const std::string &name, bool unlocked, const char *url) {
    if (!g_run || g_run->list_path.empty() || name.empty() || !safe_badge_name(name))
        return "";
    const std::string folder = g_run->list_path.substr(0, g_run->list_path.find_last_of("/\\") + 1) + "badges/";
    SDL_CreateDirectory(folder.c_str());
    const std::string file = folder + name + (unlocked ? ".png" : "_lock.png");
    if (url && *url && !SDL_GetPathInfo(file.c_str(), nullptr))
        g_run->m->zach_download(g_run->client, url, file.c_str(), nullptr, nullptr);
    return file;
}

/* The unlocks the server may not have yet, one line each: "user, game, achievement" between tabs, in
 * the folder of the lists. An unlock is written when it is earned and taken out once the server has it.
 * The next game that loads online sends the ones left again. */
struct Pending {
    std::string user, game;
    uint32_t achievement = 0;
};

std::string pending_file(void) {
    return g_run->list_path.substr(0, g_run->list_path.find_last_of("/\\") + 1) + "pending.txt";
}

void pending_add(uint32_t achievement) {
    SDL_CreateDirectory(g_run->list_path.substr(0, g_run->list_path.find_last_of("/\\") + 1).c_str());
    std::ofstream out(pending_file(), std::ios::app);
    out << g_run->user << '\t' << g_run->game_id << '\t' << achievement << '\n';
}

std::vector<Pending> pending_read(const std::string &file) {
    std::vector<Pending> all;
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream row(line);
        Pending p;
        if (std::getline(row, p.user, '\t') && std::getline(row, p.game, '\t') && (row >> p.achievement))
            all.push_back(p);
    }
    return all;
}

void pending_write(const std::string &file, const std::vector<Pending> &all) {
    std::ofstream out(file, std::ios::trunc);
    for (const Pending &p : all)
        out << p.user << '\t' << p.game << '\t' << p.achievement << '\n';
}

/* The answer to an unlock sent again: a sent one is taken out of the file, an unsent one stays. */
struct PendingSent {
    std::string file;
    Pending p;
};

void pending_sent(int result, void *data) {
    std::unique_ptr<PendingSent> sent(static_cast<PendingSent *>(data));
    if (result != 0)
        return;
    std::vector<Pending> keep;
    for (const Pending &p : pending_read(sent->file))
        if (p.user != sent->p.user || p.game != sent->p.game || p.achievement != sent->p.achievement)
            keep.push_back(p);
    pending_write(sent->file, keep);
}

/* Takes out the queued unlocks of this run's game that the client has now sent. */
void pending_done(const std::vector<uint32_t> &sent) {
    if (!g_run || sent.empty())
        return;
    const std::string file = pending_file();
    std::vector<Pending> keep;
    for (const Pending &p : pending_read(file)) {
        const bool ours = p.user == g_run->user && p.game == g_run->game_id;
        if (!ours || std::find(sent.begin(), sent.end(), p.achievement) == sent.end())
            keep.push_back(p);
    }
    pending_write(file, keep);
}

/* The list of the launcher's and the menu's Achievements screen, which shows without the network, in
 * the launcher's format (zach.h). The unlocked ones carry when they were, which only a run knows. */
void write_list(void) {
    if (!g_run || !g_run->loaded || g_run->list_path.empty())
        return;
    rc_client_achievement_list_t *list = g_run->m->rc_client_create_achievement_list(
        g_run->client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    if (!list)
        return;
    const auto field = [](const char *text) {
        std::string s = text ? text : "";
        for (char &c : s)
            if (c == '\t' || c == '\n' || c == '\r')
                c = ' ';
        return s;
    };
    std::string out;
    for (const bool unlocked : {false, true})
        for (uint32_t b = 0; b < list->num_buckets; b++)
            for (uint32_t i = 0; i < list->buckets[b].num_achievements; i++) {
                const rc_client_achievement_t *a = list->buckets[b].achievements[i];
                if (a->id == kUnknownProgramNote || (a->unlocked != 0) != unlocked)
                    continue;
                out += std::to_string(a->id) + '\t' + (unlocked ? "1" : "0") + '\t' + std::to_string(a->points) +
                       '\t' + std::to_string(a->rarity) + '\t' +
                       std::to_string(static_cast<long long>(unlocked ? a->unlock_time : 0)) + '\t' +
                       field(a->badge_name) + '\t' + field(a->title) + '\t' + field(a->description) + '\n';
                badge_file(field(a->badge_name), unlocked, unlocked ? a->badge_url : a->badge_locked_url);
            }
    g_run->m->rc_client_destroy_achievement_list(list);
    SDL_SaveFile(g_run->list_path.c_str(), out.data(), out.size());
}

void RC_CCONV event(const rc_client_event_t *e, rc_client_t *) {
    if (!g_run)
        return;
    const AchievementOptions &o = *g_run->options;
    switch (e->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
        if (e->achievement && e->achievement->id == kUnknownProgramNote)
            break;
        if (e->achievement) {
            pending_add(e->achievement->id);
            g_run->session_unlocks.push_back(e->achievement->id);
        }
        if (on(o.popups) && e->achievement && !g_run->offline) /* no popup while the server cannot be reached */
            show(ui_format("achievements.unlocked", {e->achievement->title ? e->achievement->title : "", std::to_string(e->achievement->points)}),
                 e->achievement->description ? e->achievement->description : "", ACHIEVEMENT_SOUND_UNLOCK,
                 badge_file(e->achievement->badge_name, true, e->achievement->badge_url));
        zlog_write(g_run->log, ZLOG_INFO, "unlocked %u", e->achievement ? e->achievement->id : 0u);
        write_list();
        break;
    case RC_CLIENT_EVENT_GAME_COMPLETED:
        if (on(o.popups))
            show(ui_text("settings.group.achievements"), ui_text("achievements.mastered"), ACHIEVEMENT_SOUND_UNLOCK);
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
        if (e->achievement)
            g_run->challenges.emplace_back(e->achievement->id,
                                           badge_file(e->achievement->badge_name, true, e->achievement->badge_url));
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE:
        if (e->achievement)
            for (size_t i = g_run->challenges.size(); i-- > 0;)
                if (g_run->challenges[i].first == e->achievement->id)
                    g_run->challenges.erase(g_run->challenges.begin() + static_cast<ptrdiff_t>(i));
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE:
        if (e->achievement)
            g_run->progress = {{},
                               true,
                               e->achievement->title ? e->achievement->title : "",
                               e->achievement->measured_progress,
                               badge_file(e->achievement->badge_name, true, e->achievement->badge_url)};
        break;
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE: g_run->progress = {}; break;
    case RC_CLIENT_EVENT_DISCONNECTED:
        /* Shown once at the start instead: nothing is shown in play while the server cannot be reached. */
        g_run->offline = true;
        break;
    case RC_CLIENT_EVENT_RECONNECTED:
        /* The client has sent every unlock it was holding, so the ones of this run are no longer queued. */
        pending_done(g_run->session_unlocks);
        g_run->session_unlocks.clear();
        g_run->offline = false;
        break;
    case RC_CLIENT_EVENT_SERVER_ERROR:
        zlog_write(g_run->log, ZLOG_WARN, "the server refused %s: %s",
                   e->server_error && e->server_error->api ? e->server_error->api : "a request",
                   e->server_error && e->server_error->error_message ? e->server_error->error_message : "");
        break;
    default: break;
    }
}

void RC_CCONV game_loaded(int result, const char *, rc_client_t *client, void *) {
    if (!g_run)
        return;
    if (result != RC_OK) {
        zlog_write(g_run->log, ZLOG_WARN, "the set could not be loaded (%d)", result);
        tell(ui_text(result == RC_NO_GAME_LOADED || result == RC_NOT_FOUND ? "achievements.unknown_disc"
                     : result == RC_NO_RESPONSE                            ? "achievements.offline"
                                                                           : "achievements.failed"));
        return;
    }
    g_run->loaded = true;
    write_list();
    rc_client_user_game_summary_t summary = {};
    g_run->m->rc_client_get_user_game_summary(client, &summary);
    zlog_write(g_run->log, ZLOG_INFO, "%u of %u unlocked, %u the port cannot check",
               summary.num_unlocked_achievements, summary.num_core_achievements, summary.num_unsupported_achievements);
    tell(ui_format("achievements.loaded", {std::to_string(summary.num_unlocked_achievements),
                                           std::to_string(summary.num_core_achievements)}));
    /* The unlocks the server did not have yet go to it again, now that it has answered. */
    const std::string file = pending_file();
    for (const Pending &p : pending_read(file)) {
        if (p.user != g_run->user || p.game != g_run->game_id)
            continue;
        g_run->m->zach_award(client, g_run->user.c_str(), g_run->token.c_str(), p.achievement, &pending_sent,
                             new PendingSent{file, p});
    }
}

void RC_CCONV signed_in(int result, const char *, rc_client_t *client, void *) {
    if (!g_run)
        return;
    if (result != RC_OK) {
        zlog_write(g_run->log, ZLOG_WARN, "the sign-in failed (%d)", result);
        tell(ui_text(result == RC_NO_RESPONSE                                          ? "achievements.offline"
                     : result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN ? "achievements.sign_in_again"
                                                                                      : "achievements.failed"));
        return;
    }
    g_run->m->rc_client_begin_load_game(client, g_run->hash.c_str(), &game_loaded, nullptr);
}

} // namespace

AchievementsRun *achievements_start(const AchievementsStart &start) {
    if (!start.options || !on(start.options->enabled) || !start.game || !start.game->achievements || g_run)
        return nullptr;
    AchievementsRun *a = new AchievementsRun;
    a->options = start.options;
    a->game = start.game->achievements;
    a->log = start.log;
    a->dump_path = start.dump_path;
    char data[1024] = "";
    if (zp_path(ZP_PATH_USER_DATA, data, sizeof(data)) == Z_OK)
        a->data_folder = data;
    /* The list of the achievements for the launcher is written from the run (write_list). The set as
     * the server sent it is written only when a developer asks for it (--achievements-dump). */
    a->game_id = start.game->id;
    if (!a->data_folder.empty())
        a->list_path = a->data_folder + "achievements/" + start.game->id + ".list";
    g_run = a;
    for (int i = 0; i < a->game->disc_count; i++)
        if (start.variant == a->game->discs[i].variant && start.disc == a->game->discs[i].disc)
            a->hash = a->game->discs[i].hash;
    if (a->hash.empty()) {
        zlog_write(a->log, ZLOG_INFO, "the data \"%s\" are of a disc without a set", start.variant.c_str());
        tell(ui_text("achievements.unknown_disc"));
        return a;
    }
    a->m = achievements_module(a->log);
    if (!a->m) {
        tell(ui_text("achievements.failed"));
        return a;
    }
    char user[128] = "", token[256] = "";
    if (a->m->zach_token_load(a->data_folder.c_str(), user, sizeof(user), token, sizeof(token)) != 0) {
        tell(ui_text("achievements.signed_out"));
        return a;
    }
    const std::string product = std::string("ProjectZohar/") + ZOHAR_VERSION;
    ZachSetup setup = {};
    setup.product = product.c_str();
    setup.data_folder = a->data_folder.c_str();
    setup.read_memory = &read_memory;
    setup.log = &log_line;
    setup.dump_path = a->dump_path.empty() ? nullptr : a->dump_path.c_str();
    a->client = a->m->zach_client_create(&setup);
    if (!a->client) {
        tell(ui_text("achievements.offline"));
        return a;
    }
    a->user = user;
    a->token = token;
    a->m->rc_client_set_event_handler(a->client, &event);
    a->m->rc_client_begin_login_with_token(a->client, user, token, &signed_in, nullptr);
    wipe_secret(token, sizeof(token));
    return a;
}

void achievements_stop(AchievementsRun *a) {
    if (!a)
        return;
    wipe_secret(a->token);
    if (a->client) {
        if (a->loaded)
            a->m->rc_client_unload_game(a->client);
        a->m->zach_client_destroy(a->client);
    }
    if (g_run == a)
        g_run = nullptr;
    delete a;
}

void achievements_turn(AchievementsRun *a, uint64_t logic_frames) {
    if (!a || !a->client)
        return;
    a->m->zach_pump(a->client);
    if (a->game->screen_frames)
        logic_frames += a->game->screen_frames();
    /* The set counts logic frames as the original counted its frames: one check for each turn that
     * ran some, whatever the picture rate. */
    if (logic_frames != a->frames && a->loaded)
        a->m->rc_client_do_frame(a->client);
    else
        a->m->rc_client_idle(a->client);
    a->frames = logic_frames;
}

AchievementIndicators achievements_indicators(const AchievementsRun *a) {
    AchievementIndicators out;
    if (!a)
        return out;
    if (on(a->options->progress))
        out = a->progress;
    if (on(a->options->indicators))
        for (const auto &challenge : a->challenges)
            out.challenges.push_back(challenge.second);
    return out;
}

std::vector<AchievementPopup> achievements_take_popups(AchievementsRun *a) {
    std::vector<AchievementPopup> out;
    if (a)
        out.swap(a->popups);
    return out;
}
