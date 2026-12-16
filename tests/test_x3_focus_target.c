/* Episode III: the point that the player character looks at, also with a person nearby whose place has no model for it. */
#include "common.h"
#include "shared.h"
#include "main/rg_dispmodel.h"
#include "main/xenoActor.h"
#include "zohar/zlog.h"
#include "ztest.h"

void x3_playerFocusTargetUpdate(RgDispModel *actor);

static RgDispModel player, person;
static XenoActor player_actor, person_actor;
static Matrix4 matrices[2];
static int focus_count;
static Vector4 focus;

/* The unit list, the facing and the model's own functions, replaced: one person, in front of the player. */
RgDispModel *x3_RgDispModelNextByKind(s32 kinds, RgDispModel *previous) {
    (void)kinds;
    return previous == 0 ? &person : 0;
}

f32 x3_actorFacingError(XenoActor *actor, const Vector4 *point) {
    (void)actor;
    (void)point;
    return 0.0f;
}

s32 x3_xrgObjectHasHumanSkeleton(XenoActor *self) {
    (void)self;
    return 0;
}

void x3_XenoActorSetFocusTarget(XenoActor *actor, Vector4 *focusPoint) {
    ZTEST_CHECK(actor == &player_actor);
    focus = *focusPoint;
    focus_count++;
}

int main(void) {
    player.modelFlags = 0x400000;
    player.actor = &player_actor;
    person.modelFlags = 0x80;
    person.position.x = 1.0f;

    /* A person without an actor, then one whose actor has no model: nothing to look at. */
    x3_playerFocusTargetUpdate(&player);
    person.actor = &person_actor;
    x3_playerFocusTargetUpdate(&player);
    ZTEST_CHECK_EQ(focus_count, 0);
    ZTEST_CHECK_EQ((int)zdbg_assert_count(ZDBG_KIND_ORIGINAL_BUG), 1); /* B58 */

    /* With a model: the translation of matrix 1, y times 1.7, at the actor's position. */
    person_actor.pGlobalMat = (void *)matrices;
    ((float *)&matrices[1])[12] = 2.0f;
    ((float *)&matrices[1])[13] = 10.0f;
    person_actor.position.x = 1.0f;
    x3_playerFocusTargetUpdate(&player);
    ZTEST_CHECK_EQ(focus_count, 1);
    ZTEST_CHECK_EQ((int)focus.x, 3);
    ZTEST_CHECK_EQ((int)(focus.y + 0.5f), 17);

    ZTEST_END();
}
