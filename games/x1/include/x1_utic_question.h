/* The question of the U-TIC Card on a return visit to the U-TIC battleship (entry C2 of ORIGINAL_DEFECTS.txt).
 *
 * The script of the first visit, ST1050, ends the question with a wait for a button and a close. The script of the
 * return visit, ST1059, leaves both out: the window never closes, its Yes and No never open, and the player can do
 * nothing more. */
#ifndef X1_UTIC_QUESTION_H
#define X1_UTIC_QUESTION_H

/* The tags that the text printed to a message window lacks, or null: for that question, with
 * game.x1.fix.utic_card_question on. event is the number of the scene's event script. length is the number of bytes
 * of text, or negative for a text that ends with its null byte. */
const char *x1_utic_question_ending(int event, const char *text, int length);

#endif
