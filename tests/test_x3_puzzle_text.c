/* Episode III: the glyph records of a text of the puzzle game, also with characters its glyph set does not have. */
#include "ov04/hud.h"
#include "ov04/placed_record.h"
#include "ztest.h"

#include <string.h>

enum { RECORD_COUNT = 16, KIND_UNUSED = -2, GLYPH_WIDTH = 16 };

static PlacedRecord records[RECORD_COUNT];

static void show(const char *source) {
    char text[RECORD_COUNT];
    int i;

    strcpy(text, source);
    for (i = 0; i < RECORD_COUNT; i++) {
        records[i].kind = KIND_UNUSED;
    }
    x3_recordTextShow(text, 0, 100, 50, GLYPH_WIDTH, 1.0f, 0, -1);
}

int main(void) {
    x3_gPlacedRecordTable = records;

    /* A space takes no record and one width. */
    show("A B");
    ZTEST_CHECK_EQ(records[0].kind, 'A' - 55);
    ZTEST_CHECK_EQ(records[1].kind, 'B' - 55);
    ZTEST_CHECK_EQ((int)records[1].targetX, 100 + 2 * GLYPH_WIDTH);
    ZTEST_CHECK_EQ(records[2].kind, KIND_UNUSED);

    /* A letter with an accent and a small letter have no glyph: the text goes on behind them. */
    show("A\xC9z1");
    ZTEST_CHECK_EQ(records[0].kind, 'A' - 55);
    ZTEST_CHECK_EQ(records[1].kind, 36 + 1);
    ZTEST_CHECK_EQ((int)records[1].targetX, 100 + 3 * GLYPH_WIDTH);
    ZTEST_CHECK_EQ(records[2].kind, KIND_UNUSED);

    ZTEST_END();
}
