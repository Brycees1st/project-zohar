/* The debug overlay: the panels of the debug content registry, their menu bar by group, the
 * settings page, and the layout file that keeps where the panels are. */
#include "zohar/zdbg.h"
#include "zohar/zdbg_detectors.h"

#include "zdbg_problems_internal.h"
#include "zdbg_registry.h"
#include "zdbg_world_internal.h"
#include "zohar/zdbg_content.h"
#include "zohar/zdbg_pick.h"
#include "zohar/zdbg_world.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zstr.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

const float kBuiltInFontSize = 13.0f;

/* A single panel and the page. */
struct Panel {
    std::string name;
    void (*draw)(void *);
    void *user;
    bool open;
};

/* What the overlay keeps of a registered panel, by its id: whether it is open and its place in
 * the arrangement made by zdbg_overlay_open_panels. */
struct PanelState {
    bool open = false;
    int tile = -1;
    int tile_count = 0;
};

/* The panel open until a layout file says otherwise. */
const char *const kFirstPanelId = "base.performance";
const char *const kOverlayActions[] = {"base.panel", "base.overlay", "base.layout"};

} // namespace

struct ZdbgOverlay {
    ZpWindow *window = nullptr;
    ZrGpuDevice *gpu = nullptr;
    ImGuiContext *context = nullptr;
    bool visible = false;
    std::map<std::string, PanelState> states; /* by panel id, also for panels not registered yet */
    bool single = false;
    Panel single_panel = {};
    std::string open_words;    /* the request of zdbg_overlay_open_panels, applied to later panels too */
    size_t panels_matched = 0; /* the registered panels when open_words was last applied */
    void (*open_settings)(void *user) = nullptr; /* zdbg_overlay_set_settings */
    void *open_settings_user = nullptr;
    Panel page = {};
    bool has_page = false;
    bool page_open = false;
    bool page_focus = false; /* the page was just opened and takes the focus */
    bool font_pending = false;
    std::string font_path;
    float font_size = 0;
    std::string layout_path;    /* the layout file, empty for none */
    std::string layout_written; /* what the file holds, as last read or written */
    std::string open_signature; /* the ids of the open panels at the last frame */
    bool reset_places = false;  /* the next frame puts the open panels back in their first places */
    bool marks = true;          /* the problems' notice and mark may be drawn (zdbg_overlay_set_marks) */

    int picture[4] = {0, 0, 0, 0};     /* the game picture's rectangle in the window, width 0 for the whole */
    int picture_units = ZR_GAME_WIDTH; /* the picture's width in drawing units */
    bool pick_press = false;           /* the left button went down for the pick tool: its release is taken too */

    std::vector<std::string> notices; /* zdbg_overlay_set_notices */
    std::string status; /* zdbg_overlay_set_status, shown even with the panels hidden */
    ZdbgState status_state = ZDBG_STATE_PLAIN;

    std::vector<ZrGpuUiVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<ZrGpuUiCommand> commands;
    ZrGpuUiList list = {};

    bool passive_cached = false;
    std::string cached_status;
    ZdbgState cached_status_state = ZDBG_STATE_PLAIN;
    std::vector<std::string> cached_notices;
    int cached_win_w = 0, cached_win_h = 0;
    int cached_px_w = 0, cached_px_h = 0;
};

namespace {

void update_texture(ZdbgOverlay *o, ImTextureData *tex) {
    if (tex->Status == ImTextureStatus_WantCreate) {
        ZrGpuTexture *t = zr_gpu_texture_create(o->gpu, tex->Width, tex->Height, ZR_GPU_FORMAT_RGBA8,
                                                ZR_GPU_USAGE_SAMPLED | ZR_GPU_USAGE_COPY_DEST);
        zr_gpu_texture_write(o->gpu, t, 0, 0, tex->Width, tex->Height, tex->GetPixels());
        tex->SetTexID(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(t)));
        tex->SetStatus(ImTextureStatus_OK);
    } else if (tex->Status == ImTextureStatus_WantUpdates) {
        ZrGpuTexture *t = reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(tex->GetTexID()));
        std::vector<uint8_t> rows;
        for (const ImTextureRect &r : tex->Updates) {
            /* The rectangle's rows are not contiguous in the atlas, so they are gathered first. */
            rows.resize(static_cast<size_t>(r.w) * r.h * 4);
            for (int y = 0; y < r.h; y++)
                std::memcpy(&rows[static_cast<size_t>(y) * r.w * 4], tex->GetPixelsAt(r.x, r.y + y),
                            static_cast<size_t>(r.w) * 4);
            zr_gpu_texture_write(o->gpu, t, r.x, r.y, r.w, r.h, rows.data());
        }
        tex->SetStatus(ImTextureStatus_OK);
    } else if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames > 0) {
        ZrGpuTexture *t = reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(tex->GetTexID()));
        zr_gpu_texture_destroy(o->gpu, t);
        tex->SetTexID(ImTextureID_Invalid);
        tex->SetStatus(ImTextureStatus_Destroyed);
    }
}

/* The kinds of zmem scopes in words: how long what they hold lives. */
const char *scope_kind_text(int kind) {
    static const char *const kKinds[] = {"whole run", "game session", "scene", "screen", "overlay", "frame"};
    return kind >= 0 && kind < 6 ? kKinds[kind] : "?";
}

const char *const kScopeKindHelp =
    "How long the scope's memory lives: the whole run of the program, one game session, one scene (freed at each "
    "change of place), one screen of a menu, the time an overlay of the game is loaded, or one frame.";

/* The game memory: the range of addresses the game's records live in, the scopes that hold them
 * and the limits of the original game that the game reports as watch values. */
void draw_memory(void *) {
    static const double kMiB = 1048576.0;
    ZmemInfo info;
    zmem_info(&info);
    if (info.range_bytes == 0) {
        ImGui::TextUnformatted("The game's memory range is not reserved: no game runs in this process.");
        return;
    }
    ImGui::Text("Game memory in use: %.1f MiB in %u blocks, of %.0f MiB reserved",
                static_cast<double>(info.live_bytes) / kMiB, info.live_blocks,
                static_cast<double>(info.range_bytes) / kMiB);
    zdbg_tooltip("What the game's records take now. The reserved range is a span of addresses kept for them: only "
                 "the part in use takes memory of the machine.");
    ImGui::Text("Most in use so far: %.1f MiB. Taken from the system: %.1f MiB",
                static_cast<double>(info.high_water_bytes) / kMiB, static_cast<double>(info.committed_bytes) / kMiB);
    zdbg_tooltip("The highest use since the start (the high water mark), and the part of the range that the system "
                 "has given memory to (committed), which does not shrink when blocks are freed.");
    ZmemScopeInfo scopes[64];
    int count = std::min(zmem_scope_list(scopes, 64), 64);
    ImGui::Separator();
    ImGui::Text("%d scopes: each holds the blocks of one part of the game and is freed whole", count);
    float name_width = ImGui::CalcTextSize("scope").x;
    for (int i = 0; i < count; i++)
        name_width = std::max(name_width, ImGui::CalcTextSize(scopes[i].name ? scopes[i].name : "?").x);
    if (ImGui::BeginTable("scopes", 5,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("scope", ImGuiTableColumnFlags_WidthFixed, name_width);
        ImGui::TableSetupColumn("lives for");
        ImGui::TableSetupColumn("blocks");
        ImGui::TableSetupColumn("in use");
        ImGui::TableSetupColumn("most so far", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (int i = 0; i < count; i++) {
            const ZmemScopeInfo &scope = scopes[i];
            char value[64];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(scope.name ? scope.name : "?");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(scope_kind_text(scope.kind));
            zdbg_tooltip(kScopeKindHelp);
            ImGui::TableNextColumn();
            ImGui::Text("%u", scope.live_blocks);
            ImGui::TableNextColumn();
            zdbg_format_value(static_cast<double>(scope.live_bytes), ZDBG_UNIT_BYTES, value, sizeof(value));
            ImGui::TextUnformatted(value);
            ImGui::TableNextColumn();
            ImGui::PushID(i);
            if (scope.limit_bytes) {
                double fill = static_cast<double>(scope.high_water_bytes) / static_cast<double>(scope.limit_bytes);
                zdbg_meter(nullptr, static_cast<double>(scope.high_water_bytes), static_cast<double>(scope.limit_bytes),
                           ZDBG_UNIT_BYTES,
                           fill >= 1.0   ? ZDBG_STATE_ERROR
                           : fill >= 0.9 ? ZDBG_STATE_WARNING
                                         : ZDBG_STATE_GOOD);
                zdbg_tooltip("The most this scope held so far against the limit it was given: past the limit the "
                             "original game would have run out of room.");
            } else {
                zdbg_format_value(static_cast<double>(scope.high_water_bytes), ZDBG_UNIT_BYTES, value, sizeof(value));
                ImGui::Text("%s, no limit", value);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    /* The original's limits that the game watches: the watch values with a limit, as meters. */
    int shown = 0;
    for (int i = 0; i < zdbg_watch_count(); i++) {
        ZdbgWatchValue watch;
        if (!zdbg_watch_read(i, &watch) || watch.limit <= 0)
            continue;
        if (shown++ == 0) {
            ImGui::Separator();
            ImGui::TextUnformatted("Limits of the original game");
            zdbg_tooltip("Tables and areas of a fixed size in the original game. A red bar means the original would "
                         "have run out of room here.");
        }
        ImGui::PushID(1000 + i);
        zdbg_meter(zdbg_registry::text_of(watch.label_key), watch.value, watch.limit, watch.unit, watch.state);
        ImGui::PopID();
    }
}

} // namespace

namespace {

/* The English title of a panel, which --overlay-panels matches beside its id. */
std::string english_title(const zdbg_registry::Panel &p) {
    const char *english = zstr_english(p.title_key.c_str());
    return english ? english : p.title_key;
}

/* Whether the panel may be shown now: a panel that changes the game only while that is allowed. */
bool panel_allowed(const zdbg_registry::Panel &p) {
    return !(p.flags & ZDBG_CHANGES_GAME) || zdbg_game_changes_allowed();
}

/* Opens the panels that the words of zdbg_overlay_open_panels match, side by side. */
int apply_open_words(ZdbgOverlay *o) {
    std::vector<std::string> list;
    std::string word;
    for (const char *c = o->open_words.c_str();; c++) {
        if (*c == ',' || *c == 0) {
            if (!word.empty())
                list.push_back(word);
            word.clear();
            if (*c == 0)
                break;
        } else {
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
        }
    }
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    o->panels_matched = panels.size();
    std::vector<std::string> chosen;
    for (const zdbg_registry::Panel &panel : panels) {
        std::string names = panel.id + "\n" + english_title(panel);
        for (char &c : names)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const std::string &w : list) {
            if (names.find(w) != std::string::npos) {
                chosen.push_back(panel.id);
                break;
            }
        }
    }
    for (auto &entry : o->states)
        entry.second.open = false;
    for (size_t i = 0; i < chosen.size(); i++) {
        PanelState &state = o->states[chosen[i]];
        state.open = true;
        state.tile = static_cast<int>(i);
        state.tile_count = static_cast<int>(chosen.size());
    }
    return static_cast<int>(chosen.size());
}

/* The ids of the open panels, one per line: what the layout file lists. */
std::string open_signature(const ZdbgOverlay *o) {
    std::string text;
    for (const auto &entry : o->states) {
        if (entry.second.open)
            text += entry.first + "\n";
    }
    return text;
}

/* The list of open panels in the layout file, as an entry of the interface library's own file:
 * "[ZoharPanels][Open]" then one "open=ID" line per panel. */
void *layout_read_open(ImGuiContext *, ImGuiSettingsHandler *handler, const char *name) {
    ZdbgOverlay *o = static_cast<ZdbgOverlay *>(handler->UserData);
    if (std::strcmp(name, "Open") != 0)
        return nullptr;
    for (auto &entry : o->states)
        entry.second.open = false;
    return o;
}

void layout_read_line(ImGuiContext *, ImGuiSettingsHandler *, void *entry, const char *line) {
    ZdbgOverlay *o = static_cast<ZdbgOverlay *>(entry);
    if (std::strncmp(line, "open=", 5) == 0 && line[5])
        o->states[line + 5].open = true;
}

void layout_write_all(ImGuiContext *, ImGuiSettingsHandler *handler, ImGuiTextBuffer *out) {
    ZdbgOverlay *o = static_cast<ZdbgOverlay *>(handler->UserData);
    out->appendf("[%s][Open]\n", handler->TypeName);
    for (const auto &entry : o->states) {
        if (entry.second.open)
            out->appendf("open=%s\n", entry.first.c_str());
    }
    out->append("\n");
}

/* Opens the panels of a named layout and closes the others. */
bool open_layout(ZdbgOverlay *o, const std::string &id) {
    for (const zdbg_registry::Layout &layout : zdbg_registry::layouts()) {
        if (layout.id != id)
            continue;
        for (auto &entry : o->states)
            entry.second.open = false;
        for (const std::string &panel : layout.panels)
            o->states[panel].open = true;
        return true;
    }
    return false;
}

/* ---- The overlay's actions ---- */

ZdbgOverlay *g_action_overlay = nullptr; /* the overlay the actions below work on */

int panel_choices(void *, ZdbgChoice *out, int max) {
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    for (int i = 0; i < max && i < static_cast<int>(panels.size()); i++)
        out[i] = {i, panels[static_cast<size_t>(i)].id.c_str(),
                  zdbg_registry::text_of(panels[static_cast<size_t>(i)].title_key.c_str())};
    return static_cast<int>(panels.size());
}

int run_panel(void *, const int *values, const char *const *, char *result, size_t size) {
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    if (!g_action_overlay || values[0] < 0 || values[0] >= static_cast<int>(panels.size())) {
        std::snprintf(result, size, "no such panel");
        return Z_ERROR_NOT_FOUND;
    }
    const zdbg_registry::Panel &p = panels[static_cast<size_t>(values[0])];
    g_action_overlay->states[p.id].open = values[1] != 0;
    std::snprintf(result, size, "the panel %s is %s", p.id.c_str(), values[1] ? "open" : "closed");
    return Z_OK;
}

int run_overlay(void *, const int *values, const char *const *, char *result, size_t size) {
    if (!g_action_overlay)
        return Z_ERROR_NOT_FOUND;
    zdbg_overlay_set_visible(g_action_overlay, values[0] != 0);
    std::snprintf(result, size, "the debug panels are %s", values[0] ? "shown" : "hidden");
    return Z_OK;
}

int layout_choices(void *, ZdbgChoice *out, int max) {
    const std::vector<zdbg_registry::Layout> &layouts = zdbg_registry::layouts();
    for (int i = 0; i < max && i < static_cast<int>(layouts.size()); i++)
        out[i] = {i, layouts[static_cast<size_t>(i)].id.c_str(),
                  zdbg_registry::text_of(layouts[static_cast<size_t>(i)].title_key.c_str())};
    return static_cast<int>(layouts.size());
}

int run_layout(void *, const int *values, const char *const *, char *result, size_t size) {
    const std::vector<zdbg_registry::Layout> &layouts = zdbg_registry::layouts();
    if (!g_action_overlay || values[0] < 0 || values[0] >= static_cast<int>(layouts.size()))
        return Z_ERROR_NOT_FOUND;
    open_layout(g_action_overlay, layouts[static_cast<size_t>(values[0])].id);
    std::snprintf(result, size, "the layout %s is open", layouts[static_cast<size_t>(values[0])].id.c_str());
    return Z_OK;
}

void register_overlay_content(ZdbgOverlay *o) {
    g_action_overlay = o;
    ZdbgPanelDesc panel = {};
    o->states[kFirstPanelId].open = true; /* open until a layout file says otherwise */
    panel.id = "base.memory";
    panel.title_key = "Memory";
    panel.group = ZDBG_GROUP_PROGRAM;
    panel.audience = ZDBG_FOR_DEVELOPER;
    panel.help_key = "The game's memory by scope, and the limits of the original game that the game watches.";
    panel.draw = draw_memory;
    zdbg_add_panel(&panel);
    zdbg_console_register();
    zdbg_problems_register_panels();
    zdbg_world_register();
    /* The named layouts in their order; the program's and the game's parts add their panels. */
    zdbg_add_layout("tester", "overlay.layout.tester", "");
    zdbg_add_layout("performance", "overlay.layout.performance", "base.performance,base.watch");

    static const ZdbgParam kPanelParams[] = {
        {"panel", ZDBG_PARAM_CHOICE, 0, 0, -1, panel_choices},
        {"open", ZDBG_PARAM_BOOL, 0, 0, 1, nullptr},
    };
    ZdbgActionDesc action = {};
    action.id = kOverlayActions[0];
    action.label_key = "Open or close a debug panel";
    action.help_key = "Opens (open=1) or closes (open=0) the debug panel of this id. The debug panels show while "
                      "the overlay is shown (F1, or base.overlay).";
    action.audience = ZDBG_FOR_DEVELOPER;
    action.params = kPanelParams;
    action.param_count = 2;
    action.run = run_panel;
    zdbg_add_action(&action);
    static const ZdbgParam kOverlayParams[] = {{"visible", ZDBG_PARAM_BOOL, 0, 0, 1, nullptr}};
    action.id = kOverlayActions[1];
    action.label_key = "Show or hide the debug panels";
    action.help_key = "Shows (visible=1) or hides (visible=0) the debug panels and their menu bar, as F1 does.";
    action.params = kOverlayParams;
    action.param_count = 1;
    action.run = run_overlay;
    zdbg_add_action(&action);
    static const ZdbgParam kLayoutParams[] = {{"name", ZDBG_PARAM_CHOICE, 0, 0, -1, layout_choices}};
    action.id = kOverlayActions[2];
    action.label_key = "Open a named layout of panels";
    action.help_key = "Opens the panels of a layout of the Layout menu (tester, performance, scripts) and closes "
                      "the others.";
    action.params = kLayoutParams;
    action.run = run_layout;
    zdbg_add_action(&action);
}

} // namespace

ZdbgOverlay *zdbg_overlay_create(ZpWindow *window, ZrGpuDevice *gpu) {
    ZdbgOverlay *o = new ZdbgOverlay();
    o->window = window;
    o->gpu = gpu;
    IMGUI_CHECKVERSION();
    o->context = ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr; /* the layout file is read and written here (zdbg_overlay_set_layout_file) */
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    io.BackendRendererName = "zr_gpu";
    ImGui::StyleColorsDark();
    ImGui_ImplSDL3_InitForOther(static_cast<SDL_Window *>(zp_window_library_handle(window)));
    ImGuiSettingsHandler handler;
    handler.TypeName = "ZoharPanels";
    handler.TypeHash = ImHashStr("ZoharPanels");
    handler.ReadOpenFn = layout_read_open;
    handler.ReadLineFn = layout_read_line;
    handler.WriteAllFn = layout_write_all;
    handler.UserData = o;
    ImGui::AddSettingsHandler(&handler);
    register_overlay_content(o);
    return o;
}

void zdbg_overlay_destroy(ZdbgOverlay *o) {
    if (!o)
        return;
    zdbg_overlay_save_layout(o);
    if (g_action_overlay == o) {
        g_action_overlay = nullptr;
        for (const char *id : kOverlayActions)
            zdbg_registry::remove_action(id);
    }
    ImGui::SetCurrentContext(o->context);
    for (ImTextureData *tex : ImGui::GetPlatformIO().Textures) {
        if (tex->RefCount == 1 && tex->GetTexID() != ImTextureID_Invalid) {
            zr_gpu_texture_destroy(o->gpu, reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(tex->GetTexID())));
            tex->SetTexID(ImTextureID_Invalid);
            tex->SetStatus(ImTextureStatus_Destroyed);
        }
    }
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(o->context);
    delete o;
}

int zdbg_overlay_open_panels(ZdbgOverlay *o, const char *words) {
    o->open_words = words ? words : "";
    return apply_open_words(o);
}

int zdbg_overlay_set_layout_file(ZdbgOverlay *o, const char *path) {
    o->layout_path = path ? path : "";
    o->layout_written.clear();
    if (o->layout_path.empty())
        return Z_OK;
    std::FILE *f = std::fopen(o->layout_path.c_str(), "rb");
    if (!f)
        return Z_OK; /* no file yet: the default layout, written when it changes */
    std::string text;
    char buffer[4096];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0)
        text.append(buffer, n);
    bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed)
        return Z_ERROR_IO;
    ImGui::SetCurrentContext(o->context);
    ImGui::LoadIniSettingsFromMemory(text.data(), text.size());
    o->layout_written = text;
    o->open_signature = open_signature(o);
    return Z_OK;
}

void zdbg_overlay_save_layout(ZdbgOverlay *o) {
    if (o->layout_path.empty())
        return;
    ImGui::SetCurrentContext(o->context);
    size_t size = 0;
    const char *data = ImGui::SaveIniSettingsToMemory(&size);
    ImGui::GetIO().WantSaveIniSettings = false;
    std::string text(data, size);
    if (text == o->layout_written)
        return;
    /* A new file beside the old one, then put in its place, so that a crash leaves one whole. */
    std::string temporary = o->layout_path + ".new";
    std::FILE *f = std::fopen(temporary.c_str(), "wb");
    bool written = f && std::fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f)
        written = std::fclose(f) == 0 && written;
    if (written)
        std::remove(o->layout_path.c_str());
    if (!written || std::rename(temporary.c_str(), o->layout_path.c_str()) != 0) {
        zlog_write(zlog_channel("dbg"), ZLOG_WARN, "the layout of the debug panels cannot be written to '%s'",
                   o->layout_path.c_str());
        std::remove(temporary.c_str());
    }
    o->layout_written = text; /* not tried again until it changes */
}

void zdbg_overlay_set_single_panel(ZdbgOverlay *o, const char *title, void (*draw)(void *user), void *user) {
    o->single = true;
    o->single_panel = {title, draw, user, true};
    o->passive_cached = false;
}

namespace {

/* Clears held ImGui input and OS mouse capture once the overlay has no interactive window open, so
 * nothing stays stuck held or captured while NewFrame() is no longer running. */
void clear_hidden_input(ZdbgOverlay *o) {
    if (o->visible || o->page_open || o->single)
        return;
    o->pick_press = false;
    ImGui::SetCurrentContext(o->context);
    ImGuiIO &io = ImGui::GetIO();
    io.ClearEventsQueue();
    io.ClearInputKeys();
    io.ClearInputMouse();
    SDL_CaptureMouse(false);
}

} // namespace

void zdbg_overlay_set_visible(ZdbgOverlay *o, bool visible) {
    if (o->visible != visible)
        o->passive_cached = false;
    o->visible = visible;
    if (!visible)
        o->pick_press = false;
    clear_hidden_input(o);
}

bool zdbg_overlay_visible(const ZdbgOverlay *o) {
    return o->visible;
}

void zdbg_overlay_set_settings(ZdbgOverlay *o, void (*open)(void *user), void *user) {
    o->open_settings = open;
    o->open_settings_user = user;
}

void zdbg_overlay_set_page(ZdbgOverlay *o, const char *title, void (*draw)(void *user), void *user) {
    o->page = {title ? title : "", draw, user, false};
    o->has_page = draw != nullptr;
}

void zdbg_overlay_set_page_open(ZdbgOverlay *o, bool open) {
    open = open && o->has_page;
    if (o->page_open != open)
        o->passive_cached = false;
    o->page_focus = open && !o->page_open;
    o->page_open = open;
    clear_hidden_input(o);
}

bool zdbg_overlay_page_open(const ZdbgOverlay *o) {
    return o->page_open;
}

bool zdbg_overlay_active(const ZdbgOverlay *o) {
    return o->visible || o->page_open;
}

void zdbg_overlay_set_status(ZdbgOverlay *o, const char *text, ZdbgState state) {
    std::string next = text ? text : "";
    if (next != o->status || state != o->status_state) {
        o->status = std::move(next);
        o->status_state = state;
        o->passive_cached = false;
    }
}

void zdbg_overlay_set_notices(ZdbgOverlay *o, const char *const *texts, int count) {
    std::vector<std::string> next;
    next.reserve(count > 0 ? static_cast<size_t>(count) : 0);
    for (int i = 0; i < count; i++) {
        if (texts[i] && texts[i][0])
            next.emplace_back(texts[i]);
    }
    if (next != o->notices) {
        o->notices = std::move(next);
        o->passive_cached = false;
    }
}

void zdbg_overlay_set_marks(ZdbgOverlay *o, bool allowed) {
    if (o->marks != allowed) {
        o->marks = allowed;
        o->passive_cached = false;
    }
}

namespace {

/* The mark of problems not seen yet shows only while the tester tools are on. */
bool marks_wanted(const ZdbgOverlay *o) {
    return o->marks && !o->single && zdbg_problems_marks_wanted(zdbg_game_changes_allowed());
}

bool notices_wanted(const ZdbgOverlay *o) {
    return o->marks && !o->single && !o->notices.empty();
}

void overlay_window_sizes(const ZdbgOverlay *o, int *win_w, int *win_h, int *px_w, int *px_h) {
    *win_w = *win_h = *px_w = *px_h = 0;
    if (!o->window)
        return;
    SDL_Window *sdl_win = static_cast<SDL_Window *>(zp_window_library_handle(o->window));
    if (!sdl_win)
        return;
    SDL_GetWindowSize(sdl_win, win_w, win_h);
    SDL_GetWindowSizeInPixels(sdl_win, px_w, px_h);
}

bool overlay_is_passive(const ZdbgOverlay *o) {
    return !o->visible && !o->page_open && !o->single && !o->font_pending && !marks_wanted(o) && !zdbg_world_any_on();
}

bool overlay_has_pending_textures(const ZdbgOverlay *o) {
    ImGui::SetCurrentContext(o->context);
    for (const ImTextureData *tex : ImGui::GetPlatformIO().Textures) {
        if (tex->Status != ImTextureStatus_OK && tex->Status != ImTextureStatus_Destroyed)
            return true;
    }
    return false;
}

bool passive_cache_matches(const ZdbgOverlay *o, int win_w, int win_h, int px_w, int px_h) {
    if (!o->passive_cached || o->font_pending || overlay_has_pending_textures(o))
        return false;
    if (o->cached_status != o->status || o->cached_status_state != o->status_state)
        return false;
    if (o->cached_win_w != win_w || o->cached_win_h != win_h || o->cached_px_w != px_w || o->cached_px_h != px_h)
        return false;
    if (notices_wanted(o)) {
        if (o->cached_notices != o->notices)
            return false;
    } else if (!o->cached_notices.empty()) {
        return false;
    }
    return true;
}

} // namespace

bool zdbg_overlay_drawn(const ZdbgOverlay *o) {
    return zdbg_overlay_active(o) || !o->status.empty() || notices_wanted(o) || marks_wanted(o) ||
           (!o->single && zdbg_world_any_on());
}

bool zdbg_overlay_needs_build(const ZdbgOverlay *o) {
    if (!zdbg_overlay_drawn(o))
        return false;
    if (!overlay_is_passive(o))
        return true;
    int win_w = 0, win_h = 0, px_w = 0, px_h = 0;
    overlay_window_sizes(o, &win_w, &win_h, &px_w, &px_h);
    return !passive_cache_matches(o, win_w, win_h, px_w, px_h);
}

void zdbg_overlay_set_picture_rect(ZdbgOverlay *o, int x, int y, int width, int height) {
    o->picture[0] = x;
    o->picture[1] = y;
    o->picture[2] = width;
    o->picture[3] = height;
}

void zdbg_overlay_set_picture_width(ZdbgOverlay *o, int units) {
    o->picture_units = units > ZR_GAME_WIDTH ? units : ZR_GAME_WIDTH;
}

bool zdbg_overlay_takes_input(const ZdbgOverlay *o) {
    if (o->page_open || o->single)
        return true;
    if (!o->visible)
        return false;
    ImGui::SetCurrentContext(o->context);
    return ImGui::GetIO().WantTextInput;
}

int zdbg_overlay_set_font(ZdbgOverlay *o, const char *path, float size) {
    std::string file = path ? path : "";
    if (!file.empty()) {
        std::FILE *f = std::fopen(file.c_str(), "rb");
        if (!f)
            return Z_ERROR_NOT_FOUND;
        std::fclose(f);
    }
    o->font_path = file;
    o->font_size = size;
    o->font_pending = true;
    o->passive_cached = false;
    return Z_OK;
}

namespace {

/* The pixel of the game picture under the mouse (the overlay's context current), false when the
 * mouse is off the picture. */
bool mouse_on_picture(const ZdbgOverlay *o, float *x, float *y) {
    const ImGuiIO &io = ImGui::GetIO();
    const float sx = io.DisplayFramebufferScale.x > 0 ? io.DisplayFramebufferScale.x : 1.0f;
    const float sy = io.DisplayFramebufferScale.y > 0 ? io.DisplayFramebufferScale.y : 1.0f;
    const float mx = io.MousePos.x * sx, my = io.MousePos.y * sy;
    float px = static_cast<float>(o->picture[0]), py = static_cast<float>(o->picture[1]);
    float pw = static_cast<float>(o->picture[2]), ph = static_cast<float>(o->picture[3]);
    if (pw <= 0 || ph <= 0) {
        px = py = 0;
        pw = io.DisplaySize.x * sx;
        ph = io.DisplaySize.y * sy;
    }
    if (!(pw > 0 && ph > 0) || mx < px || my < py || mx >= px + pw || my >= py + ph)
        return false;
    *x = (mx - px) * static_cast<float>(o->picture_units) / pw;
    *y = (my - py) * ZR_GAME_HEIGHT / ph;
    return true;
}

/* The pick tool's share of the mouse (zdbg_pick.h): with the panels shown, a click on the picture
 * where no panel is picks when Ctrl is held or the tool is armed, and the overlay takes it (with
 * its release) so that the game does not see it. Pointer moves feed the preview and are not taken. */
bool pick_event(ZdbgOverlay *o, const ZpEvent *event) {
    if (o->single || o->page_open || !o->visible)
        return false;
    if (event->type == ZP_EVENT_FOCUS_LOST) {
        o->pick_press = false;
        return false;
    }
    const ImGuiIO &io = ImGui::GetIO();
    float x = 0, y = 0;
    if (event->type == ZP_EVENT_MOUSE_BUTTON && event->a == 1) {
        if (!event->b) {
            const bool taken = o->pick_press;
            o->pick_press = false;
            return taken;
        }
        if (io.WantCaptureMouse || !(io.KeyCtrl || zdbg_pick_armed()) || !mouse_on_picture(o, &x, &y))
            return false;
        o->pick_press = true;
        zdbg_pick_request(x, y);
        o->states["base.pick"].open = true;
        return true;
    }
    if (event->type == ZP_EVENT_MOUSE_MOVE && zdbg_pick_hover_wanted()) {
        if (!io.WantCaptureMouse && mouse_on_picture(o, &x, &y))
            zdbg_pick_hover(x, y);
        else
            zdbg_pick_hover(-1, -1);
    }
    return false;
}

} // namespace

bool zdbg_overlay_event(ZdbgOverlay *o, const ZpEvent *event) {
    /* The status line alone takes no input. */
    if (!event->native)
        return false;
    if (!(o->visible || o->page_open || o->single)) {
        /* Keep SDL backend state (MouseButtonsDown, gamepad list) and releases/focus in sync while
         * hidden. When nothing of the overlay is drawn, NewFrame() does not drain ImGui's input
         * event queue, so clear the queue afterwards to avoid a multi-frame trickle backlog on
         * reopen (held state was already cleared on hide). */
        if (event->type == ZP_EVENT_KEY_UP || (event->type == ZP_EVENT_MOUSE_BUTTON && !event->b) ||
            event->type == ZP_EVENT_FOCUS_LOST || event->type == ZP_EVENT_FOCUS_GAINED ||
            event->type == ZP_EVENT_GAMEPAD_ADDED || event->type == ZP_EVENT_GAMEPAD_REMOVED) {
            ImGui::SetCurrentContext(o->context);
            ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event *>(event->native));
            ImGui::GetIO().ClearEventsQueue();
        }
        if (event->type == ZP_EVENT_FOCUS_LOST || (event->type == ZP_EVENT_MOUSE_BUTTON && event->a == 1 && !event->b))
            o->pick_press = false;
        return false;
    }
    ImGui::SetCurrentContext(o->context);
    ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event *>(event->native));
    const ImGuiIO &io = ImGui::GetIO();
    if (pick_event(o, event))
        return true;
    switch (event->type) {
    case ZP_EVENT_KEY_DOWN:
    case ZP_EVENT_KEY_UP:
    case ZP_EVENT_TEXT: return (o->page_open || o->single) ? io.WantCaptureKeyboard : io.WantTextInput;
    case ZP_EVENT_MOUSE_MOVE:
    case ZP_EVENT_MOUSE_BUTTON:
    case ZP_EVENT_MOUSE_WHEEL: return io.WantCaptureMouse;
    case ZP_EVENT_GAMEPAD_BUTTON:
    case ZP_EVENT_GAMEPAD_AXIS: return (o->page_open || o->single) && io.NavActive;
    default: return false;
    }
}

namespace {

/* A font asked for by zdbg_overlay_set_font, loaded between frames. */
void apply_font(ZdbgOverlay *o) {
    o->font_pending = false;
    ImGuiIO &io = ImGui::GetIO();
    float size = o->font_size > 0 ? o->font_size : kBuiltInFontSize;
    /* The size of the text of either font. */
    ImGui::GetStyle().FontSizeBase = size;
    if (o->font_path.empty()) {
        io.FontDefault = nullptr; /* the first font of the atlas, the built-in one */
        return;
    }
    if (io.Fonts->Fonts.empty())
        io.Fonts->AddFontDefault(); /* first, so that going back to it finds it */
    ImFont *font = io.Fonts->AddFontFromFileTTF(o->font_path.c_str(), size);
    if (font)
        io.FontDefault = font;
    else
        zlog_write(zlog_channel("dbg"), ZLOG_WARN, "the font file '%s' cannot be read", o->font_path.c_str());
}

/* The page: a window at the centre that takes most of the picture. */
void draw_page(ZdbgOverlay *o) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImVec2 size(std::min(viewport->WorkSize.x, std::max(640.0f, viewport->WorkSize.x * 0.8f)),
                std::min(viewport->WorkSize.y, std::max(480.0f, viewport->WorkSize.y * 0.85f)));
    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.5f),
        ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Appearing);
    if (o->page_focus)
        ImGui::SetNextWindowFocus();
    o->page_focus = false;
    std::string title = std::string(zstr_get(o->page.name.c_str())) + "###zdbg_page";
    bool open = true;
    if (ImGui::Begin(title.c_str(), &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
        o->page.draw(o->page.user);
    ImGui::End();
    if (!open)
        o->page_open = false;
}

} // namespace

namespace {

/* The menu bar of the debug panels: one menu per group in the order of the groups, the layouts,
 * and the settings page. A developer panel carries a "dev" tag. */
void draw_menu_bar(ZdbgOverlay *o) {
    const std::vector<zdbg_registry::Panel> &panels = zdbg_registry::panels();
    std::vector<std::string> groups;
    for (const zdbg_registry::Panel &p : panels) {
        if (panel_allowed(p) && std::find(groups.begin(), groups.end(), p.group) == groups.end())
            groups.push_back(p.group);
    }
    std::stable_sort(groups.begin(), groups.end(), [](const std::string &a, const std::string &b) {
        return zdbg_registry::group_rank(a) < zdbg_registry::group_rank(b);
    });
    for (const std::string &group : groups) {
        std::string key = "overlay.group." + group;
        const char *title = zstr_known(key.c_str()) ? zstr_get(key.c_str()) : group.c_str();
        if (!ImGui::BeginMenu((std::string(title) + "###group." + group).c_str()))
            continue;
        for (const zdbg_registry::Panel &p : panels) {
            if (p.group != group || !panel_allowed(p))
                continue;
            PanelState &state = o->states[p.id];
            std::string label = std::string(zdbg_registry::text_of(p.title_key.c_str())) + "##" + p.id;
            ImGui::MenuItem(label.c_str(), p.audience == ZDBG_FOR_DEVELOPER ? zstr_get("overlay.menu.dev") : nullptr,
                            &state.open);
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu((std::string(zstr_get("overlay.menu.layout")) + "###layout").c_str())) {
        for (const zdbg_registry::Layout &layout : zdbg_registry::layouts()) {
            bool any = false;
            for (const zdbg_registry::Panel &p : panels)
                any = any || std::find(layout.panels.begin(), layout.panels.end(), p.id) != layout.panels.end();
            if (any && ImGui::MenuItem(
                           (std::string(zdbg_registry::text_of(layout.title_key.c_str())) + "##" + layout.id).c_str()))
                open_layout(o, layout.id);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(zstr_get("overlay.menu.close_all"))) {
            for (auto &entry : o->states)
                entry.second.open = false;
        }
        if (ImGui::MenuItem(zstr_get("overlay.menu.forget_places")))
            o->reset_places = true;
        ImGui::EndMenu();
    }
    if (o->open_settings && ImGui::BeginMenu((std::string(zstr_get("overlay.menu.settings")) + "###settings").c_str())) {
        if (ImGui::MenuItem(zstr_get("overlay.menu.settings_open")))
            o->open_settings(o->open_settings_user);
        ImGui::EndMenu();
    }
}

/* The status line at the top right, below the menu bar when it is shown, over every panel: a
 * dark box with a border and the text in the colour of its state. Returns the y of its lower edge. */
float draw_status(ZdbgOverlay *o) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImU32 colour;
    switch (o->status_state) {
    case ZDBG_STATE_GOOD: colour = IM_COL32(107, 204, 107, 255); break;
    case ZDBG_STATE_WARNING: colour = IM_COL32(235, 199, 77, 255); break;
    case ZDBG_STATE_ERROR: colour = IM_COL32(235, 97, 92, 255); break;
    default: colour = ImGui::GetColorU32(ImGuiCol_Text); break;
    }
    const ImVec2 padding(8.0f, 4.0f);
    const ImVec2 size = ImGui::CalcTextSize(o->status.c_str());
    const ImVec2 high(viewport->WorkPos.x + viewport->WorkSize.x - 8.0f,
                      viewport->WorkPos.y + 8.0f + size.y + 2 * padding.y);
    const ImVec2 low(high.x - size.x - 2 * padding.x, viewport->WorkPos.y + 8.0f);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(low, high, IM_COL32(20, 20, 24, 210), 4.0f);
    draw->AddRect(low, high, colour, 4.0f);
    draw->AddText(ImVec2(low.x + padding.x, low.y + padding.y), colour, o->status.c_str());
    return high.y;
}

/* The notices: boxes like the status line's, at the top right from top down, one under the other,
 * each wrapped to two fifths of the window's width. */
void draw_notices(ZdbgOverlay *o, float top) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const ImVec2 padding(8.0f, 4.0f);
    const float gap = 6.0f;
    const float wrap = viewport->WorkSize.x * 0.4f;
    const float right = viewport->WorkPos.x + viewport->WorkSize.x - 8.0f;
    const ImU32 colour = ImGui::GetColorU32(ImGuiCol_Text);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    for (const std::string &text : o->notices) {
        const ImVec2 size = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
        const ImVec2 low(right - size.x - 2 * padding.x, top);
        const ImVec2 high(right, top + size.y + 2 * padding.y);
        draw->AddRectFilled(low, high, IM_COL32(20, 20, 24, 210), 4.0f);
        draw->AddRect(low, high, colour, 4.0f);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(low.x + padding.x, low.y + padding.y), colour,
                      text.c_str(), nullptr, wrap);
        top = high.y + gap;
    }
}

/* The open panels, each in its window. A panel that cannot be used now says why instead. */
void draw_panels(ZdbgOverlay *o) {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    int placed = 0, index = -1;
    for (const zdbg_registry::Panel &panel : zdbg_registry::panels()) {
        index++;
        PanelState &state = o->states[panel.id];
        if (!state.open || !panel_allowed(panel))
            continue;
        if (o->reset_places) {
            float step = 24.0f * static_cast<float>(placed++);
            ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + 40.0f + step, viewport->WorkPos.y + 40.0f + step));
            ImGui::SetNextWindowSize(ImVec2(520, 300));
        } else if (state.tile >= 0) {
            int columns = state.tile_count <= 1 ? 1 : state.tile_count <= 4 ? 2 : 3;
            int rows = (state.tile_count + columns - 1) / columns;
            float width = viewport->WorkSize.x / static_cast<float>(columns);
            float height = viewport->WorkSize.y / static_cast<float>(rows);
            ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + width * static_cast<float>(state.tile % columns),
                                           viewport->WorkPos.y + height * static_cast<float>(state.tile / columns)),
                                    ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_FirstUseEver);
        } else {
            /* A panel's first place, a step down and right of the one before it in the list, so
             * that panels opened together do not hide each other. */
            float step = 24.0f * static_cast<float>(index % 12);
            ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + 40.0f + step, viewport->WorkPos.y + 40.0f + step),
                                    ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(520, 300), ImGuiCond_FirstUseEver);
        }
        /* The window is known by the panel's id, so that its place stays when the title is
         * translated. */
        std::string title = std::string(zdbg_registry::text_of(panel.title_key.c_str())) + "###" + panel.id;
        if (ImGui::Begin(title.c_str(), &state.open)) {
            if (!panel.help_key.empty()) {
                zdbg_help_mark(zdbg_registry::text_of(panel.help_key.c_str()));
                ImGui::Separator();
            }
            const char *why = panel.unavailable ? panel.unavailable(panel.user) : nullptr;
            if (why) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
                ImGui::TextWrapped("%s", zdbg_registry::text_of(why));
                ImGui::PopStyleColor();
            } else {
                panel.draw(panel.user);
            }
        }
        ImGui::End();
    }
    o->reset_places = false;
}

} // namespace

const ZrGpuUiList *zdbg_overlay_build(ZdbgOverlay *o) {
    if (!zdbg_overlay_drawn(o)) {
        o->passive_cached = false;
        return nullptr;
    }
    const bool passive = overlay_is_passive(o);
    int win_w = 0, win_h = 0, px_w = 0, px_h = 0;
    if (passive) {
        overlay_window_sizes(o, &win_w, &win_h, &px_w, &px_h);
        if (passive_cache_matches(o, win_w, win_h, px_w, px_h))
            return &o->list;
    } else {
        o->passive_cached = false;
    }
    ImGui::SetCurrentContext(o->context);
    if (o->font_pending)
        apply_font(o);
    /* Panels registered since zdbg_overlay_open_panels are matched against its words too. */
    if (!o->open_words.empty() && zdbg_registry::panels().size() != o->panels_matched)
        apply_open_words(o);
    /* The debug panels are worked with the mouse, so that the keyboard and the gamepad stay with
     * the game. Only the page and a single panel are moved through with them. */
    const ImGuiConfigFlags nav = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    if (o->page_open || o->single)
        ImGui::GetIO().ConfigFlags |= nav;
    else
        ImGui::GetIO().ConfigFlags &= ~nav;
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    /* The world layers, under every panel and over the game picture. */
    if (!o->single && zdbg_world_any_on()) {
        const ImGuiIO &io = ImGui::GetIO();
        const ImVec2 scale = io.DisplayFramebufferScale;
        float sx = scale.x > 0 ? scale.x : 1.0f, sy = scale.y > 0 ? scale.y : 1.0f;
        if (o->picture[2] > 0 && o->picture[3] > 0)
            zdbg_world_draw_overlay(ImGui::GetBackgroundDrawList(), o->picture[0] / sx, o->picture[1] / sy,
                                    o->picture[2] / sx, o->picture[3] / sy);
        else
            zdbg_world_draw_overlay(ImGui::GetBackgroundDrawList(), 0, 0, io.DisplaySize.x, io.DisplaySize.y);
    }

    if (o->single) {
        const ImGuiViewport *viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        if (ImGui::Begin(o->single_panel.name.c_str(), nullptr,
                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings))
            o->single_panel.draw(o->single_panel.user);
        ImGui::End();
    } else if (o->visible && ImGui::BeginMainMenuBar()) {
        draw_menu_bar(o);
        ImGui::EndMainMenuBar();
    }
    float menu_height = o->visible && !o->single ? ImGui::GetFrameHeight() : 0.0f;
    if (!o->single && o->page_open)
        draw_page(o);
    if (!o->single && o->visible)
        draw_panels(o);
    /* The problems' notice and mark, over the panels and also while they are hidden. */
    if (o->marks && !o->single)
        zdbg_problems_draw_marks(zdbg_game_changes_allowed(), menu_height);
    /* The notices stand under the status line, or in its place when there is none. */
    float notices_top = ImGui::GetMainViewport()->WorkPos.y + 8.0f;
    if (!o->single && !o->status.empty())
        notices_top = draw_status(o) + 6.0f;
    if (notices_wanted(o))
        draw_notices(o, notices_top);
    /* What the armed pick tool sees under the pointer, beside it. */
    if (!o->single && o->visible && zdbg_pick_hover_text()[0] && !ImGui::GetIO().WantCaptureMouse)
        ImGui::SetTooltip("%s", zdbg_pick_hover_text());
    /* A panel opened or closed changes the layout file as a moved window does: it is written a
     * few seconds later. */
    if (!o->layout_path.empty()) {
        std::string signature = open_signature(o);
        if (signature != o->open_signature) {
            o->open_signature = signature;
            ImGui::MarkIniSettingsDirty();
        }
        if (ImGui::GetIO().WantSaveIniSettings)
            zdbg_overlay_save_layout(o);
    }
    ImGui::Render();

    ImDrawData *data = ImGui::GetDrawData();
    if (data->Textures) {
        for (ImTextureData *tex : *data->Textures) {
            if (tex->Status != ImTextureStatus_OK)
                update_texture(o, tex);
        }
    }
    o->vertices.clear();
    o->indices.clear();
    o->commands.clear();
    const ImVec2 scale = data->FramebufferScale;
    const ImVec2 origin = data->DisplayPos;
    for (const ImDrawList *draw_list : data->CmdLists) {
        const uint32_t vertex_base = static_cast<uint32_t>(o->vertices.size());
        const uint32_t index_base = static_cast<uint32_t>(o->indices.size());
        for (const ImDrawVert &v : draw_list->VtxBuffer)
            o->vertices.push_back(
                {(v.pos.x - origin.x) * scale.x, (v.pos.y - origin.y) * scale.y, v.uv.x, v.uv.y, v.col});
        for (ImDrawIdx index : draw_list->IdxBuffer)
            o->indices.push_back(index);
        for (const ImDrawCmd &cmd : draw_list->CmdBuffer) {
            if (cmd.UserCallback)
                continue;
            ZrGpuUiCommand c = {};
            c.texture = reinterpret_cast<ZrGpuTexture *>(static_cast<uintptr_t>(cmd.GetTexID()));
            c.first_index = index_base + cmd.IdxOffset;
            c.index_count = cmd.ElemCount;
            c.base_vertex = static_cast<int32_t>(vertex_base + cmd.VtxOffset);
            c.clip_x = static_cast<int>((cmd.ClipRect.x - origin.x) * scale.x);
            c.clip_y = static_cast<int>((cmd.ClipRect.y - origin.y) * scale.y);
            c.clip_w = static_cast<int>((cmd.ClipRect.z - cmd.ClipRect.x) * scale.x);
            c.clip_h = static_cast<int>((cmd.ClipRect.w - cmd.ClipRect.y) * scale.y);
            o->commands.push_back(c);
        }
    }
    o->list.vertices = o->vertices.data();
    o->list.vertex_count = static_cast<uint32_t>(o->vertices.size());
    o->list.indices = o->indices.data();
    o->list.index_count = static_cast<uint32_t>(o->indices.size());
    o->list.commands = o->commands.data();
    o->list.command_count = static_cast<uint32_t>(o->commands.size());
    if (passive && !overlay_has_pending_textures(o)) {
        o->passive_cached = true;
        o->cached_status = o->status;
        o->cached_status_state = o->status_state;
        o->cached_notices = notices_wanted(o) ? o->notices : std::vector<std::string>{};
        o->cached_win_w = win_w;
        o->cached_win_h = win_h;
        o->cached_px_w = px_w;
        o->cached_px_h = px_h;
    } else {
        o->passive_cached = false;
    }
    return &o->list;
}
