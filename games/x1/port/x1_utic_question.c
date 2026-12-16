/* See x1_utic_question.h. */
#include "x1_utic_question.h"

#include <stddef.h>
#include <string.h>

#include "x1_options.h"

#define RETURN_VISIT 1059 /* ST1059.evt */

const char *x1_utic_question_ending(int event, const char *text, int length) {
    static const char question_end[] = "?\n"; /* of ST1059's texts, the question alone ends so */
    const size_t end = sizeof(question_end) - 1;
    size_t size;

    if (event != RETURN_VISIT || text == NULL || !x1_option(X1_OPTION_FIX_UTIC_CARD_QUESTION))
        return NULL;
    size = length < 0 ? strlen(text) : (size_t)length;
    if (size < end || memcmp(text + size - end, question_end, end) != 0)
        return NULL;
    return "/[waitkey(64)]/[close()]"; /* as ST1050 ends it */
}
