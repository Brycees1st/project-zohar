#include "save_files.h"

#include "ui_strings.h"

#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>

namespace {

/* The date and time of a save in the computer's own time zone: the card's times run in the console's. A card can
 * hold a date beyond what the system's calendar has: it is left out. */
std::string time_text(uint64_t write_time) {
    const std::time_t seconds = static_cast<std::time_t>(write_time);
    std::tm local = {};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) != 0)
        return "—";
#else
    if (!localtime_r(&seconds, &local))
        return "—";
#endif
    char when[32];
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M", &local);
    return when;
}

std::string state_text(const ZsvSlotInfo &info) {
    switch (info.state) {
    case ZSV_SLOT_CORRUPT: return ui_text("launcher.saves.state_damaged");
    case ZSV_SLOT_OTHER_DATA_SET: return ui_text("launcher.saves.state_other");
    default:
        return info.from_backup ? ui_format("launcher.saves.backup", {time_text(info.write_time)})
                                : time_text(info.write_time);
    }
}

ZsvStore *open_store(const ZsvTransfer *t, const std::string &program) {
    return t->store_open(program.empty() ? nullptr : program.c_str());
}

bool ends_with(const std::string &text, const char *tail) {
    const size_t n = std::strlen(tail);
    return text.size() >= n && text.compare(text.size() - n, n, tail) == 0;
}

/* The name with the extension. The system's dialog asked about the name as it was typed, so a file that has the
 * longer name is kept and a number is added. */
std::string free_name(const std::string &name, const char *extension) {
    std::string path = name + extension;
    std::error_code ec;
    for (int n = 2; std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())), ec); n++)
        path = name + " (" + std::to_string(n) + ")" + extension;
    return path;
}

} // namespace

bool save_files_list(const ZsvTransfer *t, const std::string &program, std::vector<SaveFilesSlot> *out) {
    out->clear();
    ZsvStore *store = open_store(t, program);
    if (!store)
        return false;
    ZsvSlotInfo info = {};
    if (zsv_slot_info(store, ZSV_SLOT_AUTOSAVE, &info) == Z_OK && info.state != ZSV_SLOT_ABSENT)
        out->push_back({ZSV_SLOT_AUTOSAVE, ui_text("launcher.saves.autosave_name"), state_text(info), false});
    for (int slot = t->slot_first; slot < t->slot_first + t->slot_count; slot++) {
        info = {};
        if (zsv_slot_info(store, slot, &info) == Z_OK && info.state != ZSV_SLOT_ABSENT)
            out->push_back({slot, ui_format("launcher.saves.slot_name", {std::to_string(slot - t->slot_first + 1)}),
                            state_text(info), info.state == ZSV_SLOT_VALID});
    }
    zsv_store_close(store);
    return true;
}

SaveFilesResult save_files_import(const ZsvTransfer *t, const std::string &program, const std::string &source,
                                  bool replace) {
    SaveFilesResult r;
    ZsvStore *store = open_store(t, program);
    if (!store) {
        r.message = ui_text("launcher.saves.no_folder");
        return r;
    }
    const std::unique_ptr<ZsvTransferReport> report(new ZsvTransferReport());
    const int result = zsv_transfer_import(t, store, source.c_str(), replace ? 1 : 0, report.get());
    zsv_store_close(store);
    if (result != Z_OK) {
        r.message = ui_format("launcher.saves.import_unreadable", {report->message});
    } else {
        int damaged = 0;
        for (int i = 0; i < report->entry_count; i++) {
            r.in_use += report->entries[i].result == Z_ERROR_BUSY;
            damaged += report->entries[i].result != Z_OK && report->entries[i].result != Z_ERROR_BUSY;
        }
        if (report->entry_count == 0) {
            r.message = ui_text("launcher.saves.import_none");
        } else {
            r.message = ui_format("launcher.saves.imported",
                                  {std::to_string(report->imported), std::to_string(report->entry_count)});
            if (r.in_use)
                r.message += " " + ui_format("launcher.saves.import_busy", {std::to_string(r.in_use)});
            if (damaged)
                r.message += " " + ui_format("launcher.saves.import_damaged", {std::to_string(damaged)});
            r.good = r.in_use == 0 && damaged == 0;
        }
    }
    if (result == Z_OK && report->checksum < 0)
        r.message += std::string(" ") + ui_text("launcher.saves.checksum_mismatch");
    return r;
}

SaveFilesResult save_files_export(const ZsvTransfer *t, const std::string &program, int slot, std::string target,
                                  bool card_image, const std::string &main_pack) {
    SaveFilesResult r;
    ZsvStore *store = open_store(t, program);
    if (!store) {
        r.message = ui_text("launcher.saves.no_folder");
        return r;
    }
    /* The kind of file from its name, else from the kind chosen in the dialog. */
    std::string lower = target;
    for (char &c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool psu_name = ends_with(lower, ".psu");
    const bool image_name =
        ends_with(lower, ".ps2") || ends_with(lower, ".mcd") || ends_with(lower, ".mc2") || ends_with(lower, ".bin");
    const bool image = image_name || card_image;
    if (image && psu_name) /* the dialog's first name, which some systems keep when the card image is chosen */
        target = free_name(target.substr(0, target.size() - 4), ".ps2");
    else if (!image && !psu_name)
        target = free_name(target, ".psu");
    const int result = zsv_transfer_export(t, store, slot, target.c_str(),
                                           image ? ZSV_TRANSFER_IMAGE : ZSV_TRANSFER_PSU, main_pack.c_str());
    zsv_store_close(store);
    r.good = result == Z_OK;
    r.message = result == Z_OK                ? ui_format("launcher.saves.exported", {target})
                : result == Z_ERROR_NOT_FOUND ? ui_text("launcher.saves.no_icons")
                : result == Z_ERROR_RANGE     ? ui_text("launcher.saves.card_full")
                : result == Z_ERROR_FORMAT    ? ui_text("launcher.saves.not_a_card")
                : result == Z_ERROR_CORRUPT   ? ui_text("launcher.saves.damaged")
                                              : ui_text("launcher.saves.not_written");
    return r;
}
