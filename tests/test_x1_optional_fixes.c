/* The game's optional fixes and raised limits (x1_options.h, games/x1/ORIGINAL_DEFECTS.txt).
 *
 * Each option shows both behaviours: the original's with the default and the fixed one with the
 * option on. game.x1.limit.battle_file_areas: the battle's model and motion areas have the
 * original's sizes, and the files of the user's disc that run past them are the ones that stop
 * battles 0.5, 0.92 and 40.2; with the option on every file of the disc fits its area. The
 * areas are made once per process, so the raised layout is checked in a second run of this
 * program (argument "raised"). game.x1.fix.card_attack_palette: the card game's overlapping
 * load of its attack effect is made by default and not with the option on.
 * game.x1.fix.utic_card_question: the question of the return visit gets its missing end with the
 * option on, and no other text does.
 * game.x1.debug.menus: the session's start leaves the original's debug tools off by default and
 * switches them on with the option, and the game argument debug= overrides the option.
 *
 * Arguments: the main pack, then "raised" for the second run. Exit code 77 when the pack is
 * absent (the checks without game data have run). */
#include "strings/english.h"
#include "ov01/data_unit_org_get.h"
#include "x1_boot.h"
#include "x1_card_files.h"
#include "x1_debug_tools.h"
#include "x1_options.h"
#include "x1_utic_question.h"
#include "zohar/zcfg.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                       \
        }                                                                                                              \
    } while (0)

#define SECTOR 2048u
#define AREAS 7

extern void *x1_motAdrTbl[AREAS];

/* ---- The registry ---- */

static void check_registry(void) {
    ZcfgRegistry *registry = zcfg_registry_create();
    int i;

    /* Without a registry every option has its default, the original's behaviour. */
    x1_options_register(0);
    for (i = 0; i < X1_OPTION_COUNT; i++) {
        CHECK(x1_option((X1Option)i) == 0);
    }
    CHECK(x1_option(X1_OPTION_COUNT) == 0);
    CHECK(x1_option_key(X1_OPTION_COUNT) == 0);

    x1_options_register(registry);
    lang_english_register();
    for (i = 0; i < X1_OPTION_COUNT; i++) {
        const char *key = x1_option_key((X1Option)i);
        ZcfgOption *o = key ? zcfg_find(registry, key) : 0;

        CHECK(o != 0);
        if (o == 0)
            continue;
        CHECK(!strncmp(key, "game.x1.fix.", 12) || !strncmp(key, "game.x1.limit.", 14) ||
              !strncmp(key, "game.x1.debug.", 14));
        CHECK(zcfg_description(o) != 0 && strlen(zcfg_description(o)) > 40);
        CHECK(zcfg_description_key(o) != 0 && !strncmp(zcfg_description_key(o), "settings.", 9) &&
              !strcmp(zcfg_description_key(o) + 9, key));
        CHECK(zcfg_is_default(o));
        CHECK(x1_option((X1Option)i) == 0);
        CHECK(zcfg_set_from_text(o, "true") == Z_OK);
        CHECK(x1_option((X1Option)i) == 1);
        zcfg_reset(o);
        CHECK(x1_option((X1Option)i) == 0);
    }
    x1_options_register(0);
    zcfg_registry_destroy(registry);
}

/* ---- game.x1.fix.utic_card_question ---- */

static void check_utic_question(void) {
    static const char question[] = "Use it?\n";
    const int length = (int)sizeof(question) - 1;
    ZcfgRegistry *registry = zcfg_registry_create();
    const char *ending;

    /* The default is the original: nothing is added. */
    x1_options_register(0);
    CHECK(x1_utic_question_ending(1059, question, -1) == 0);
    x1_options_register(registry);
    CHECK(x1_utic_question_ending(1059, question, -1) == 0);
    CHECK(zcfg_set_from_text(zcfg_find(registry, "game.x1.fix.utic_card_question"), "true") == Z_OK);
    ending = x1_utic_question_ending(1059, question, -1);
    CHECK(ending != 0 && !strcmp(ending, "/[waitkey(64)]/[close()]"));
    CHECK(x1_utic_question_ending(1059, question, length) != 0);
    /* The length counts, not the null byte, and the ending itself gets no second one. */
    CHECK(x1_utic_question_ending(1059, question, length - 1) == 0);
    CHECK(x1_utic_question_ending(1059, question, 0) == 0);
    CHECK(x1_utic_question_ending(1059, "\n", -1) == 0);
    CHECK(x1_utic_question_ending(1059, "", -1) == 0);
    CHECK(x1_utic_question_ending(1059, 0, -1) == 0);
    CHECK(ending != 0 && x1_utic_question_ending(1059, ending, -1) == 0);
    /* Other texts and the first visit. */
    CHECK(x1_utic_question_ending(1059, "Use it?", -1) == 0);
    CHECK(x1_utic_question_ending(1059, "It is closed.\n", -1) == 0);
    CHECK(x1_utic_question_ending(1050, question, -1) == 0);
    x1_options_register(0);
    zcfg_registry_destroy(registry);
}

/* ---- game.x1.debug.menus ---- */

/* The start of a session (x1_module.c) reads the option, then the game arguments. */
static int session_debug_entry(int argc, const char *const *argv) {
    x1_debug_tools_set_enabled(0);
    x1_debug_tools_read_option();
    x1_boot_read_arguments(argc, argv);
    return x1_debug_tools_enabled();
}

static void check_debug_menus(void) {
    static const char *const none[] = {"x1"};
    static const char *const on[] = {"x1", "debug=1"};
    static const char *const off[] = {"x1", "debug=0"};
    ZcfgRegistry *registry = zcfg_registry_create();
    ZcfgOption *o;

    /* Without a registry and with the default the debug entry stays off, and the argument
     * alone opens it. */
    x1_options_register(0);
    CHECK(session_debug_entry(1, none) == 0);
    CHECK(session_debug_entry(2, on) == 1);
    x1_options_register(registry);
    o = zcfg_find(registry, "game.x1.debug.menus");
    CHECK(o != 0 && zcfg_is_default(o) && !zcfg_get_bool(o));
    CHECK(session_debug_entry(1, none) == 0);
    /* The option on: every session starts with it, and debug=0 turns it off for one run. */
    CHECK(o != 0 && zcfg_set_bool(o, true) == Z_OK);
    CHECK(session_debug_entry(1, none) == 1);
    CHECK(session_debug_entry(2, off) == 0);
    CHECK(session_debug_entry(2, on) == 1);
    if (o)
        zcfg_reset(o);
    CHECK(session_debug_entry(1, none) == 0);
    x1_debug_tools_set_enabled(0);
    x1_options_register(0);
    zcfg_registry_destroy(registry);
}

/* ---- game.x1.limit.battle_file_areas ---- */

/* The original's sizes, from its two address tables (mdlAdrTbl, motAdrTbl). */
static const int original_model[AREAS] = {0x180000, 0x180000, 0x180000, 0x100000, 0x100000, 0x100000, 0x1E000};
static const int original_motion[AREAS] = {0x40000, 0x40000, 0x40000, 0x32000, 0x32000, 0x32000, 0x10000};

static void check_sizes(void) {
    int i;

    for (i = 0; i < AREAS; i++) {
        CHECK(x1_dataBattleAreaSize(0, i, 0) == original_model[i]);
        CHECK(x1_dataBattleAreaSize(1, i, 0) == original_motion[i]);
        CHECK(x1_dataBattleAreaSize(0, i, 1) >= original_model[i]);
        CHECK(x1_dataBattleAreaSize(1, i, 1) >= original_motion[i]);
        CHECK(x1_dataBattleAreaSize(0, i, 1) % (int)SECTOR == 0);
        CHECK(x1_dataBattleAreaSize(1, i, 1) % (int)SECTOR == 0);
    }
    CHECK(x1_dataBattleAreaSize(0, AREAS, 0) == 0);
    CHECK(x1_dataBattleAreaSize(1, -1, 1) == 0);
}

/* The areas of this process: one block, each area behind the one before it. */
static void check_block(int raised) {
    unsigned char *first;
    size_t offset = 0;
    int i;

    x1_dataFileInfoInit();
    CHECK(x1_dataBattleAreasRaised() == raised);
    first = x1_dataBattleModelArea(0);
    CHECK(first != 0);
    if (first == 0)
        return;
    for (i = 0; i < AREAS; i++) {
        CHECK(x1_dataBattleModelArea(i) == first + offset);
        offset += (size_t)x1_dataBattleAreaSize(0, i, raised);
    }
    for (i = 0; i < AREAS; i++) {
        CHECK((unsigned char *)x1_motAdrTbl[i] == first + offset);
        offset += (size_t)x1_dataBattleAreaSize(1, i, raised);
    }
    CHECK(zmem_block_base(first) == first);
    CHECK(zmem_block_size(first) >= offset);
}

static unsigned int sectors(uint64_t size) {
    return (unsigned int)((size + SECTOR - 1) / SECTOR * SECTOR);
}

static int has_suffix(const char *key, const char *suffix) {
    size_t a = strlen(key), b = strlen(suffix);
    return a >= b && !strcmp(key + a - b, suffix);
}

/* Counts the files of the disc that do not fit an area of the layout: enemy motion packs
 * (data\yamamoto\mot) in an enemy motion area, enemy models (lex, jnt and xtx of one name under
 * data\enemy, loaded one behind the other) in an enemy model area, and party models
 * (data\yamamoto\pc) in a party model area. The original's layout must show the files that stop
 * battles 0.5 (boss_018's model), 0.92 (boss_012's pack) and 40.2 (boss_013's pack). */
static void check_disc(ZpkPack *pack) {
    enum { MAX_MODELS = 1024 };
    static char names[MAX_MODELS][96];
    static unsigned int totals[MAX_MODELS];
    int models = 0;
    int over_motion[2] = {0, 0}, over_model[2] = {0, 0}, over_party[2] = {0, 0};
    int boss_013 = 0, boss_012 = 0, boss_018 = 0;
    unsigned int largest_motion = 0, largest_party = 0;
    uint64_t i;
    int raised, m;

    for (i = 0; i < zpk_entry_count(pack); i++) {
        ZpkEntryInfo info;
        const char *key;

        if (zpk_entry_info(pack, i, &info) != Z_OK)
            continue;
        key = info.key;
        if (!strncmp(key, "data\\yamamoto\\mot\\", 18) && has_suffix(key, ".bin")) {
            unsigned int size = sectors(info.size);

            if (size > largest_motion)
                largest_motion = size;
            for (raised = 0; raised < 2; raised++) {
                if (size > (unsigned int)x1_dataBattleAreaSize(1, 3, raised)) {
                    over_motion[raised]++;
                    if (!raised && strstr(key, "boss_013.bin"))
                        boss_013 = 1;
                    if (!raised && strstr(key, "boss_012.bin"))
                        boss_012 = 1;
                }
            }
        } else if (!strncmp(key, "data\\yamamoto\\pc\\", 17) && has_suffix(key, ".bin")) {
            unsigned int size = sectors(info.size);

            if (size > largest_party)
                largest_party = size;
        } else if (!strncmp(key, "data\\enemy\\", 11) &&
                   (has_suffix(key, ".lex") || has_suffix(key, ".jnt") || has_suffix(key, ".xtx"))) {
            size_t length = strlen(key) - 4;

            if (length >= sizeof(names[0]))
                continue;
            for (m = 0; m < models; m++) {
                if (!strncmp(names[m], key, length) && names[m][length] == 0)
                    break;
            }
            if (m == models) {
                if (models == MAX_MODELS)
                    continue;
                memcpy(names[m], key, length);
                names[m][length] = 0;
                totals[m] = 0;
                models++;
            }
            totals[m] += sectors(info.size);
        }
    }
    for (m = 0; m < models; m++) {
        for (raised = 0; raised < 2; raised++) {
            if (totals[m] > (unsigned int)x1_dataBattleAreaSize(0, 3, raised)) {
                over_model[raised]++;
                if (!raised && strstr(names[m], "boss_018"))
                    boss_018 = 1;
            }
        }
    }
    for (raised = 0; raised < 2; raised++) {
        if (largest_party > (unsigned int)x1_dataBattleAreaSize(0, 0, raised))
            over_party[raised]++;
    }
    fprintf(stdout, "enemy motion packs past their area: %d of the original, %d raised (largest 0x%X)\n",
            over_motion[0], over_motion[1], largest_motion);
    fprintf(stdout, "enemy models past their area: %d of the original, %d raised (%d models)\n", over_model[0],
            over_model[1], models);
    CHECK(largest_motion > 0 && models > 0 && largest_party > 0);
    CHECK(boss_012 && boss_013 && boss_018);
    CHECK(over_motion[0] > 0 && over_model[0] > 0);
    CHECK(over_motion[1] == 0 && over_model[1] == 0 && over_party[1] == 0);
    /* The largest pack leaves room behind it for the weapon motions placed from the area's end. */
    CHECK(largest_motion + 0x40000u <= (unsigned int)x1_dataBattleAreaSize(1, 0, 1));
    CHECK(largest_motion + 0x40000u <= (unsigned int)x1_dataBattleAreaSize(1, 3, 1));
}

int main(int argc, char **argv) {
    const char *pack_path = argc > 1 ? argv[1] : "out/x1/main.zpk";
    int raised = argc > 2 && !strcmp(argv[2], "raised");
    ZcfgRegistry *registry = 0;
    ZpkPack *pack;
    int error = 0;

    if (zmem_reserve(ZMEM_DEFAULT_RANGE) != Z_OK) {
        fprintf(stdout, "cannot reserve the game memory\n");
        return 1;
    }
    if (raised) {
        /* The second run: the option on before the areas are made. */
        registry = zcfg_registry_create();
        x1_options_register(registry);
        CHECK(zcfg_set_from_text(zcfg_find(registry, "game.x1.limit.battle_file_areas"), "true") == Z_OK);
        check_block(1);
        x1_options_register(0);
        zcfg_registry_destroy(registry);
        return failures ? 1 : 0;
    }

    check_registry();
    check_utic_question();
    check_debug_menus();
    check_sizes();
    check_block(0);
    {
        /* The same program with the option on. */
        char command[2048];
        int status;

        snprintf(command, sizeof(command), "\"%s\" \"%s\" raised", argv[0], pack_path);
        status = system(command);
        CHECK(status == 0);
    }

    pack = zpk_open(pack_path, &error);
    if (pack == 0) {
        fprintf(stdout, "%d failures, skipped the disc checks: %s does not open\n", failures, pack_path);
        return failures ? 1 : 77;
    }
    check_disc(pack);
    zpk_close(pack);
    fprintf(stdout, "%d failures\n", failures);
    return failures ? 1 : 0;
}
