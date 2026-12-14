/* Optional field quick-heal for Episode II (x2_quick_heal.h). */
#include "x2_quick_heal.h"

#include "x2_module.h"
#include "main/menu_scene.h"
#include "main/menu_selection.h"
#include "main/pt_member.h"
#include "main/se_bank_load.h"
#include "ov01/calc.h"
#include "ov01/data_box.h"
#include "ov01/data_record_get.h"

#include "zohar/zlog.h"

/* Selection flags of x2_selectionFlagTable (main/menu_selection.c). */
enum {
    X2_SEL_RESTORE_HP = 0x001,
    X2_SEL_RESTORE_EP = 0x002,
    X2_SEL_WHOLE_PARTY = 0x004,
    X2_SEL_RESTRICTED = 0x008,
    X2_SEL_DISABLED = 0x010,
    X2_SEL_SPLIT_ONLY = 0x020,
    X2_SEL_ANY_MODE = 0x040,
    X2_SEL_CLASS_POINTS = 0x080,
    X2_SEL_SKILL_POINTS = 0x100,
};

#define X2_USABLE_ITEM_COUNT 40
#define X2_RESTRICTED_STATE_FIRST 7u
#define X2_RESTRICTED_STATE_COUNT 2u
#define X2_ES_ZEBULUN_ID 12
#define X2_MOMO_ID 6
#define X2_SE_CONFIRM 0x01000002
#define X2_SE_REFUSE 0x01000003

/* ov01/calc.c */
BattleUnit *x2_calcTotalParaMenuSub(int key, int contextIndex);

static int x2_qh_read_party(void *ctx, ZgsQuickHealMember *out, int capacity) {
    int split = x2_ptState.splitMode != 0;
    int start = split ? PARTY_FRONT_SLOTS : 0;
    int slot_count = split ? PARTY_BACK_SLOTS : PARTY_FRONT_SLOTS;
    int active_limit = split ? 2 : 3;
    int written = 0;
    int i;
    (void)ctx;

    for (i = 0; i < slot_count && written < capacity; i++) {
        const PartyMember *member = x2_ptState.slots[start + i];
        StatBlock *total;

        if (!member || member->id <= 0)
            continue;
        total = x2_calcTotalParaMenu(member->id);
        if (!total)
            continue;
        out[written].id = member->id;
        out[written].hp = total->hp;
        out[written].max_hp = total->maxHp;
        out[written].ep = total->ep;
        out[written].reserve = i >= active_limit;
        written++;
    }
    return written;
}

static int x2_qh_list_items(void *ctx, ZgsQuickHealItem *out, int capacity) {
    int split = x2_ptState.splitMode != 0;
    int written = 0;
    int id;
    (void)ctx;

    if (x2_selectionFlagTable[0] == 0)
        x2_selectionFlagTableInit();

    for (id = 1; id <= X2_USABLE_ITEM_COUNT && written < capacity; id++) {
        int count = x2_dataBoxChkCategory1(id);
        u16 flags;
        UsableItemRecord *item;
        TecRecord *tec;
        unsigned char eff;
        int all_party;
        int tier;

        if (count <= 0)
            continue;
        flags = x2_selectionFlagTable[id];
        if ((flags & X2_SEL_DISABLED) != 0)
            continue;
        if ((flags & X2_SEL_RESTRICTED) != 0 &&
            (unsigned int)(x2_ptState.nearbySearchType - X2_RESTRICTED_STATE_FIRST) >= X2_RESTRICTED_STATE_COUNT) {
            continue;
        }
        if ((flags & X2_SEL_ANY_MODE) == 0) {
            if (split) {
                if ((flags & X2_SEL_SPLIT_ONLY) == 0)
                    continue;
            } else if ((flags & X2_SEL_SPLIT_ONLY) != 0) {
                continue;
            }
        }
        if ((flags & (X2_SEL_SKILL_POINTS | X2_SEL_CLASS_POINTS)) != 0)
            continue;

        item = x2_usableItemRecordGet(id);
        if (!item || item->entry <= 0)
            continue;
        tec = x2_tecRecordGet(item->entry);
        if (!tec)
            continue;
        eff = tec->kindBits.effectFlags;
        if ((eff & (0x10u | 0x20u)) != 0)
            continue;

        if ((flags & X2_SEL_RESTORE_HP) != 0 && (eff & 0x01u) != 0 && item->amount > 0) {
            all_party = ((flags & X2_SEL_WHOLE_PARTY) != 0) || ((tec->flags & TEC_TARGET_ALL) != 0);
            tier = ((flags & X2_SEL_RESTORE_EP) != 0 || (eff & 0x02u) != 0) ? 1 : 0;
        } else if ((eff & 0x40u) != 0 && item->amount == 1) {
            /* Full-party restore item (x2_battleSlotsRestoreAll). */
            all_party = 1;
            tier = 1;
        } else {
            continue;
        }

        out[written].id = id;
        out[written].count = count;
        out[written].all_party = all_party;
        out[written].tier = tier;
        written++;
    }
    return written;
}

static int x2_qh_predict_item_heal(void *ctx, int item_id, int target_id) {
    UsableItemRecord *item = x2_usableItemRecordGet(item_id);
    TecRecord *tec;
    BattleUnit *unit;
    int amount;
    int bonus;
    (void)ctx;

    if (!item || item->entry <= 0)
        return 0;
    tec = x2_tecRecordGet(item->entry);
    unit = x2_calcTotalParaMenuSub(target_id, 0);
    if (!tec || !unit || !unit->stats)
        return 0;
    if ((tec->kindBits.effectFlags & 0x40u) != 0 && item->amount == 1)
        return unit->stats->maxHp;
    if ((tec->kindBits.effectFlags & 0x01u) == 0 || item->amount <= 0)
        return 0;
    /* Mirrors x2_calcDmgItem (ov01/calc.c). */
    amount = (unit->stats->maxHp * item->amount) / 4;
    bonus = x2_calcSkill(unit, 0x800, 0x8000);
    if (bonus > 0)
        amount += (unit->stats->maxHp * bonus) / 100;
    if (amount > unit->stats->maxHp)
        amount = unit->stats->maxHp;
    return amount > 0 ? amount : 0;
}

static int x2_qh_use_item(void *ctx, int item_id, int target_id) {
    (void)ctx;
    if (x2_dataBoxChkCategory1(item_id) <= 0)
        return 0;
    return x2_calcUseItemMenu(target_id, item_id) != 0;
}

static int x2_qh_list_skills(void *ctx, const ZgsQuickHealMember *members, int member_count, ZgsQuickHealSkill *out,
                             int capacity) {
    int split = x2_ptState.splitMode != 0;
    int written = 0;
    int i, ether_id;
    (void)ctx;

    for (i = 0; i < member_count && written < capacity; i++) {
        int caster_id = members[i].id;
        int learn_owner = caster_id;

        /* In E.S. mode, only E.S. Zebulun (12) can cast field healing ethers, using MOMO's (6) learned list. */
        if (split) {
            if (caster_id != X2_ES_ZEBULUN_ID)
                continue;
            learn_owner = X2_MOMO_ID;
        }
        for (ether_id = 1; ether_id <= 3 && written < capacity; ether_id++) {
            EtherRecord *eth;
            TecRecord *tec;
            int cost;

            if (x2_dataSkillLearnGet(learn_owner, ether_id) == 0)
                continue;
            eth = x2_etherRecordGet(ether_id);
            if (!eth || eth->tecIndex <= 0)
                continue;
            tec = x2_tecRecordGet(eth->tecIndex);
            if (!tec || (tec->kindBits.kind != 2 && tec->kindBits.kind != 3))
                continue;
            if (tec->kindBits.kind == 2 && (tec->hitFlags & 0x20u) != 0)
                continue;
            cost = x2_calcTakeEpGetMenu(caster_id, ether_id);
            if (cost < 0 || members[i].ep < cost)
                continue;
            out[written].caster_index = i;
            out[written].caster_id = caster_id;
            out[written].skill_id = ether_id;
            out[written].ep_cost = cost;
            out[written].all_party = (ether_id == 3) || ((tec->flags & TEC_TARGET_ALL) != 0);
            out[written].self_only = 0;
            written++;
        }
    }
    return written;
}

static int x2_qh_predict_skill_heal(void *ctx, int caster_id, int skill_id, int target_id) {
    EtherRecord *eth = x2_etherRecordGet(skill_id);
    TecRecord *tec;
    BattleUnit *caster;
    BattleUnit *target;
    int amount;
    int damage;
    int factor;
    (void)ctx;

    if (!eth || eth->tecIndex <= 0)
        return 0;
    tec = x2_tecRecordGet(eth->tecIndex);
    caster = x2_calcTotalParaMenuSub(caster_id, 0);
    target = x2_calcTotalParaMenuSub(target_id, 1);
    if (!tec || !caster || !caster->stats || !target || !target->stats)
        return 0;
    if (tec->kindBits.kind != 2 && tec->kindBits.kind != 3)
        return 0;
    if (tec->kindBits.kind == 2 && (tec->hitFlags & 0x20u) != 0)
        return 0;
    /* Mirrors x2_calcUseEtherMenu -> x2_calcHitDmg -> x2_calcDmg (ov01/calc.c). */
    if ((tec->hitFlags & 0x400u) != 0)
        amount = (target->stats->maxHp * (int)tec->power) / 20;
    else
        amount = (int)caster->stats->magAttack * (int)tec->power;
    damage = 0;
    factor = x2_calcSkill(target, 0x800, 0x8000);
    if (factor > 0)
        damage += (amount * factor) / 100;
    if (tec->type == 1 && x2_actStepCounterValue() == 4)
        damage += amount / 2;
    damage += amount;
    return damage > 0 ? damage : 0;
}

static int x2_qh_use_skill(void *ctx, int caster_id, int skill_id, int target_id) {
    (void)ctx;
    return x2_calcUseEtherMenu(caster_id, target_id, skill_id) != 0;
}

int x2_quick_heal_on(void) {
    const ZGameRunArgs *session = x2_session();

    return session && session->quick_heal_on && session->quick_heal_on(session->service_user);
}

int x2_quick_heal_priority(void) {
    const ZGameRunArgs *session = x2_session();

    if (session && session->quick_heal_priority)
        return session->quick_heal_priority(session->service_user);
    return ZGAME_QUICK_HEAL_ITEMS_FIRST;
}

int x2_quick_heal_run(int priority, ZgsQuickHealResult *out) {
    static const ZgsQuickHealOps ops = {
        x2_qh_read_party,  x2_qh_list_items,         x2_qh_predict_item_heal, x2_qh_use_item,
        x2_qh_list_skills, x2_qh_predict_skill_heal, x2_qh_use_skill,
    };
    return zgs_quick_heal_run(&ops, 0, priority, out);
}

void x2_quick_heal_trigger(void) {
    const ZGameRunArgs *session = x2_session();
    int priority = x2_quick_heal_priority();
    ZgsQuickHealResult result;
    int outcome = x2_quick_heal_run(priority, &result);

    zlog_write(zlog_channel("x2"), ZLOG_INFO, "quick heal (%s, %s): outcome=%d items=%d skills=%d ep=%d hp=%d",
               priority == ZGAME_QUICK_HEAL_SKILLS_FIRST ? "skills" : "items",
               x2_ptState.splitMode != 0 ? "es" : "foot", outcome, result.items_used, result.skills_used,
               result.ep_spent, result.hp_restored);
    if (outcome == ZGAME_QUICK_HEAL_FULL || outcome == ZGAME_QUICK_HEAL_PARTIAL)
        x2_seVoiceStartDefault(X2_SE_CONFIRM);
    else if (outcome == ZGAME_QUICK_HEAL_UNAVAILABLE)
        x2_seVoiceStartDefault(X2_SE_REFUSE);
    if (session && session->quick_heal_notice)
        session->quick_heal_notice(session->service_user, outcome, result.items_used, result.ep_spent);
}
