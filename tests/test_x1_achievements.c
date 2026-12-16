/* Episode I: the place that the achievement set sees over a scene change. The console set the event of a jump at once
 * and the map number many frames later, when the new scene had loaded; sets test the new event on the old map. */
#include "x1_achievements.h"
#include "main/game_loop_state.h"
#include "ztest.h"

#include <stdint.h>

enum { EVENT = 0x00338698, MAP = 0x003386D0, ENTRANCE = 0x003386D2 };

static int value(uint32_t address) {
    uint8_t bytes[2] = {0};

    ZTEST_CHECK_EQ(x1_achievements.read(address, bytes, 2), 2);
    return bytes[0] | bytes[1] << 8;
}

static void place(int event, int map, int entrance) {
    x1_GameLoopState.current_event_id = event;
    x1_GameLoopState.map_number = (short)map;
    x1_GameLoopState.entrance = (short)entrance;
}

int main(void) {
    /* Before the first check the values are the game's. */
    place(260, 41, 3);
    ZTEST_CHECK_EQ(value(MAP), 41);
    x1_achievements.new_frame();
    ZTEST_CHECK_EQ(value(MAP), 41);

    /* An event that keeps the map. */
    place(0x10000000 | 1032, 41, 3);
    x1_achievements.new_frame();
    ZTEST_CHECK_EQ(value(EVENT), 1032);
    ZTEST_CHECK_EQ(value(MAP), 41);
    x1_achievements.new_frame();

    /* The jump and the load within one frame: one check sees the new event on the old map. */
    place(1040, 16, 5);
    x1_achievements.new_frame();
    ZTEST_CHECK_EQ(value(EVENT), 1040);
    ZTEST_CHECK_EQ(value(MAP), 41);
    ZTEST_CHECK_EQ(value(ENTRANCE), 5);
    x1_achievements.new_frame();
    ZTEST_CHECK_EQ(value(MAP), 16);

    /* A map that changes without a new event shows at once. */
    place(1040, 17, 5);
    x1_achievements.new_frame();
    ZTEST_CHECK_EQ(value(MAP), 17);

    ZTEST_END();
}
