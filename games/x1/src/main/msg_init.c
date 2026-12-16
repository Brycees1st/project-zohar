#include "common.h"
#include "main/xgl_font.h"
#include "main/msg_init.h"
#include "msg_init.h"
#include "main/twsys_init.h"
#include "main/js_init.h"
#include "main/game_loop_state.h"
#include "x1_utic_question.h"

#define MIF2_FONT_ESCAPE_BYTE 0x19u
#define MIF2_FONT_BEGIN_BYTE 0x01u
#define MIF2_FONT_END_BYTE 0x00u
#define MIF2_COLOR_BYTE 0x0cu
#define MIF2_LABEL_BYTE 0x85u
#define MIF2_CLEAR_BYTE 0x81u
#define MIF2_CLOSE_BYTE 0x84u
#define MIF2_WAITKEY_BYTE 0x80u
#define MIF2_WAIT_BYTE 0x83u
#define MIF2_SIGNAL_BYTE 0x82u
/* Control opcodes (< 0x20): a callback record (three bytes that name the callback
 * and a 4-byte parameter) and a ruby-text on/off switch. */
#define MIF2_CALLBACK_BYTE 0x17u
#define MIF2_RUBY_BYTE 0x18u

/* Message byte classes (EUC-JP text with /[...] tags). */
#define MSG_TAG_BYTE_MIN 0x80     /* first byte of a tag code inside /[ ] */
#define MSG_LEAD_BYTE_MIN 0x8e    /* first lead byte of a two-byte character */
#define MSG_KANJI_BYTE_MIN 0xa0   /* below this a byte is converted from ASCII */
#define MSG_GAIJI_LEAD_BYTE (-83) /* 0xad: custom glyph lead byte */
#define MSG_GAIJI_BASE 160
#define MSG_GLYPH_WIDTH_WIDE 20  /* advance of a two-byte glyph */
#define MSG_GLYPH_WIDTH_NARROW 8 /* advance of an ASCII glyph */
#define MSG_TEXT_MAX 0x400       /* converted message buffer */
#define MIF2_ARGUMENT_MAX 8

/* Mif2Argument.type */
enum Mif2ArgumentType { MIF2_ARG_NUMBER = 0, MIF2_ARG_TEXT = 1 };

/* rubyFont command: phase in the top nibble. */
#define RUBY_PHASE_SHIFT 28
#define RUBY_PHASE_MASK (0xfu << RUBY_PHASE_SHIFT)
#define RUBY_PHASE_BEGIN 0
#define RUBY_PHASE_BODY (1u << RUBY_PHASE_SHIFT)
#define RUBY_PHASE_END (2u << RUBY_PHASE_SHIFT)
#define RUBY_Y_OFFSET 4 /* ruby text is drawn this far above the base text */
#define MSG_QUEUE_RESET_CONTROL_CODE_FLAG 0x100u
#define MSG_QUEUE_RESET_MODE_MASK 0xffu
#define MSG_QUEUE_RESET_CLEAR_ALL 0u
#define MSG_QUEUE_RESET_CLEAR_COUNT_AND_WIDTH 10u
#define MSG_CONTROL_CODE_FLAG_ENABLED 1u

typedef struct Mif2Argument {
    int type;
    union {
        int number;
        const char *text;
        const unsigned char *bytes;
    } value;
} Mif2Argument;

/*
 * One row of the mfunc[] control-code table, which a NULL name terminates.
 * MSG_convert calls the matched row's handler as
 * handler(out, argc, args), including the placeholder MIF2_dummy row. That
 * handler ignores args and returns out unchanged.
 */
typedef struct MsgFuncEntry {
    char *(*handler)(char *out, int argc, const struct Mif2Argument *args);
    const char *name;
} MsgFuncEntry;

extern const char x1_tokenDelimiters[];
extern char x1_msgWidthProbeControl[];

static void _copyCTRLCode(unsigned char **destination, unsigned char **source);
char *x1_MIF2_clear(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_waitkey(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_wait(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_color(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_close(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_ruby(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_font(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_label(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_dummy(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_gaiji(char *out, int argc, const Mif2Argument *args);
char *x1_MIF2_code(char *out, int argc, const Mif2Argument *args);

static void _skipCTRLCode(unsigned char **source);

static int ctrlCodeFlags = 0;

const char x1_clearTagName[8] = "clear";

const char x1_waitkeyTagName[8] = "waitkey";

const char x1_signalTagName[8] = "signal";

const char x1_waitTagName[8] = "wait";

const char x1_colorTagName[8] = "color";

const char x1_closeTagName[8] = "close";

const char x1_tipsTagName[8] = "tips";

const char x1_rubyTagName[8] = "ruby";

const char x1_fontTagName[8] = "font";

const char x1_labelTagName[8] = "label";

const char x1_gaijiTagName[8] = "gaiji";

const char x1_codeTagName[8] = "code";

static MsgFuncEntry mfunc[] = {
    {x1_MIF2_clear, x1_clearTagName},
    {x1_MIF2_waitkey, x1_waitkeyTagName},
    {x1_MIF2_dummy, x1_signalTagName},
    {x1_MIF2_wait, x1_waitTagName},
    {x1_MIF2_color, x1_colorTagName},
    {x1_MIF2_close, x1_closeTagName},
    {x1_MIF2_dummy, x1_tipsTagName},
    {x1_MIF2_ruby, x1_rubyTagName},
    {x1_MIF2_font, x1_fontTagName},
    {x1_MIF2_label, x1_labelTagName},
    {x1_MIF2_gaiji, x1_gaijiTagName},
    {x1_MIF2_code, x1_codeTagName},
    {0, 0},
};

const char x1_tokenDelimiters[8] = ",();";

/* Digit and radix tables of the number formatting in main/twsys_init.c. No function in
 * this file reads them. */
char x1_digits[16] = "0123456789abcdef";

char x1_radixTenTenths[100] =
    "0000000000111111111122222222223333333333444444444455555555556666666666777777777788888888889999999999";

char x1_radixTenUnits[100] =
    "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789";

char x1_msgWidthProbeControl[8] = {25, 3, 0, 0, 0, 0, 0, 0};

static int cnvCW;

static unsigned int cnvCH;

/*
 * Each message buffer has a header (16 bytes in the original) followed by its
 * 0x800-byte workspace. MBUF_create2 sets the active flag and capacity, and points the
 * cursor at the workspace. MBUF_create also uses the header's table pointer
 * for the per-entry pointers stored inside that workspace.
 */
MsgBuffer x1_msg_buffer[MSG_BUFFER_COUNT];

static int rubyX1;

static int rubyX2;

static int rubyY;

void x1_MSG_init(void) {
    ctrlCodeFlags = 0;
}

/*
 * Converts text into the window's message queue. Render mode 4 prefixes the
 * converted text with the font begin escape.
 */
void x1_MSG_print2(TComponent *window, const char *text, int length) {
    unsigned char message[MSG_TEXT_MAX];
    const char *ending;

    /* The whole halfword is compared: the scene kind, group 0 and slot 0. */
    if (window->kindAndGroup == TCOMP_KIND_TEXT_SCENE) {
        message[0] = MIF2_FONT_ESCAPE_BYTE;
        message[1] = MIF2_FONT_BEGIN_BYTE;
        x1_MSG_convert(&message[2], MSG_TEXT_MAX - 2, text, length);
    } else {
        x1_MSG_convert(message, MSG_TEXT_MAX, text, length);
    }
    x1_MSG_queuePush(&window->queue, message, MSG_TEXT_MAX, -1);
    /* PORT: an optional fix (ORIGINAL_DEFECTS.txt, C2). */
    ending = x1_utic_question_ending(x1_GameLoopState.current_event_id, text, length);
    if (ending != 0) {
        x1_MSG_print2(window, ending, -1);
    }
}

void x1_MSG_send(void) {}

/*
 * Returns the length of a NUL-terminated message, skipping tag operands.
 *
 * A compact tag ("/[" and a byte of 0x80 or more) is measured as MSG_queuePush copies it:
 * the tag byte, its argument byte or its text, and the closing bracket. The original
 * scanned such a tag like the bracket of a ruby text, where bytes below 0x20 are font
 * codes with operands. That gives the same length unless the argument of a waitkey or
 * wait tag is the number of a font code with operands (1 to 6, 8, 12 to 15, 23 to 25):
 * then the scan took the closing bracket and the terminator for operands and ran on
 * through whatever followed the text in memory.
 */
int x1_MSG_getSize(const unsigned char *message) {
    int code;
    const unsigned char *x1_cursor = message;

    for (;;) {
        code = *x1_cursor++;
        if (code == '/' && *x1_cursor == '[' && x1_cursor[1] >= MSG_TAG_BYTE_MIN) {
            x1_cursor++;
            code = *x1_cursor++;
            switch (code) {
            case MIF2_LABEL_BYTE:
                while (*x1_cursor++ != 0) {
                }
                break;
            case MIF2_WAITKEY_BYTE:
            case MIF2_SIGNAL_BYTE:
            case MIF2_WAIT_BYTE: x1_cursor++; break;
            default: break;
            }
            x1_cursor++;
            continue;
        }
        if (code == '/' && *x1_cursor == '[') {
            const unsigned char *bracketCursor = x1_cursor;
            int bracketCode;

            do {
                bracketCode = *bracketCursor++;
                if (bracketCode < 0x20) {
                    switch (bracketCode) {
                    case 0x01:
                    case 0x02:
                    case 0x03:
                    case 0x04:
                    case 0x05:
                    case 0x0d:
                    case MIF2_RUBY_BYTE:
                    case MIF2_FONT_ESCAPE_BYTE: bracketCursor++; break;
                    case 0x07:
                    case 0x09:
                    case 0x0a:
                    case 0x0b:
                    case 0x10:
                    case 0x11:
                    case 0x12:
                    case 0x13:
                    case 0x14:
                    case 0x15:
                    case 0x16: break;
                    case 0x08:
                        bracketCode = *bracketCursor++;
                        if (bracketCode & 1) {
                            bracketCursor += 2;
                        }
                        if (bracketCode & 2) {
                            bracketCursor += 2;
                        }
                        if (!(bracketCode & 4)) {
                            break;
                        }
                        /* The optional color has the same three-byte extent. */
                    case 0x06:
                    case MIF2_COLOR_BYTE:
                    case 0x0f: bracketCursor += 3; break;
                    case 0x0e: bracketCursor += 5; break;
                    case MIF2_CALLBACK_BYTE: bracketCursor += 7; break;
                    default: break;
                    }
                } else if (bracketCode > 0x8d) {
                    bracketCursor++;
                } else if (bracketCode == ']') {
                    break;
                }
            } while (1);
            x1_cursor = bracketCursor;
            continue;
        }

        if (code == 0x0a) {
            continue;
        }
        if (code == 0) {
            break;
        }
        if (code < 0x20) {
            switch (code) {
            case 0x01:
            case 0x02:
            case 0x03:
            case 0x04:
            case 0x05:
            case 0x0d:
            case MIF2_RUBY_BYTE:
            case MIF2_FONT_ESCAPE_BYTE: x1_cursor++; break;
            case 0x07:
            case 0x09:
            case 0x0b:
            case 0x10:
            case 0x11:
            case 0x12:
            case 0x13:
            case 0x14:
            case 0x15:
            case 0x16: break;
            case 0x08:
                code = *x1_cursor++;
                if (code & 1) {
                    x1_cursor += 2;
                }
                if (code & 2) {
                    x1_cursor += 2;
                }
                if (!(code & 4)) {
                    break;
                }
                /* The optional color has the same three-byte extent. */
            case 0x06:
            case MIF2_COLOR_BYTE:
            case 0x0f: x1_cursor += 3; break;
            case 0x0e: x1_cursor += 5; break;
            case MIF2_CALLBACK_BYTE: x1_cursor += 7; break;
            default: break;
            }
        } else if (code >= MSG_LEAD_BYTE_MIN) {
            x1_cursor++;
        }
    }
    return x1_cursor - message - 1;
}

/*
 * Converts each 16-byte row of data into printable characters ('.' for bytes
 * below 0x20). The printable row is built in a local buffer and nothing is written out.
 */
void x1_MSG_dump(const unsigned char *data, int size) {
    char line[16];
    int ch;
    int row;
    int col;

    for (row = 0; row < size / 16; row++) {
        for (col = 0; col < 16; col++) {
            ch = data[col];
            if (ch < 32) {
                line[col] = '.';
            } else {
                line[col] = ch;
            }
        }
        data += 16;
    }
}

/*
 * Sets or clears the control-code flag from flags, then clears the queue
 * fields selected by the low byte of flags.
 */
void x1_MSG_queueReset(MsgQueue *queue, unsigned int flags) {
    if (flags & MSG_QUEUE_RESET_CONTROL_CODE_FLAG) {
        ctrlCodeFlags |= MSG_CONTROL_CODE_FLAG_ENABLED;
    } else {
        ctrlCodeFlags = 0;
    }
    flags &= MSG_QUEUE_RESET_MODE_MASK;
    if (flags == MSG_QUEUE_RESET_CLEAR_ALL) {
        queue->head = 0;
        queue->tail = 0;
        queue->count = 0;
        queue->width = 0;
    } else if (flags == MSG_QUEUE_RESET_CLEAR_COUNT_AND_WIDTH) {
        queue->count = 0;
        queue->width = 0;
    }
}

/*
 * Measures the queued text: the widest line in pixels, the most characters
 * on one line and the number of lines, stored in info.
 */
void x1_MSG_queueGetInfo(MsgQueue *queue, MsgQueueInfo *info, unsigned char *x1_cursor) {
    int width = 0;
    int max_width = 0;
    int max_count = 0;
    int lines = 0;
    int count = 0;
    unsigned char *end;

    x1_cursor = queue->buffer + queue->head;
    end = queue->buffer + queue->tail;
    while (x1_cursor < end) {
        int code = *x1_cursor++;

        if (code == '/' && *x1_cursor == '[') {
            x1_cursor++;
            code = *x1_cursor++;
            if (code >= MSG_TAG_BYTE_MIN) {
                switch (code) {
                case ']':
                case MIF2_CLEAR_BYTE:
                case MIF2_CLOSE_BYTE: break;
                case MIF2_LABEL_BYTE:
                    while (*x1_cursor++ != 0) {
                    }
                    break;
                case MIF2_WAITKEY_BYTE:
                case MIF2_SIGNAL_BYTE:
                case MIF2_WAIT_BYTE: x1_cursor++; break;
                }
                x1_cursor++;
                break;
            }
            x1_cursor--;
            for (;;) {
                code = *x1_cursor++;
                if (code < 0x20) {
                    x1_cursor--;
                    _skipCTRLCode(&x1_cursor);
                } else if (code == ']') {
                    break;
                } else if (code >= MSG_LEAD_BYTE_MIN) {
                    x1_cursor++;
                }
            }
        } else if (code == '\n') {
            max_width = max_width < width ? width : max_width;
            width = 0;
            max_count = max_count < count ? count : max_count;
            count = 0;
            lines++;
        } else if (code < 0x20) {
            x1_cursor--;
            _skipCTRLCode(&x1_cursor);
        } else {
            count++;
            if (code >= MSG_KANJI_BYTE_MIN) {
                int glyph = x1_xglFontCheckProportional(code, *x1_cursor);

                if (!(ctrlCodeFlags & 1) || glyph < 0) {
                    width = width + MSG_GLYPH_WIDTH_WIDE;
                    x1_cursor++;
                } else {
                    unsigned int bounds;

                    x1_cursor++;
                    bounds = x1_xglFontGetProportionalSize(glyph);
                    width += ((bounds >> 8) & 0xff) - (bounds & 0xff) + 1;
                }
            } else {
                width += MSG_GLYPH_WIDTH_NARROW;
            }
        }
    }
    if (max_width < width) {
        max_width = width;
    }
    if (max_count < count) {
        max_count = count;
    }
    if (0 < width) {
        lines = lines + 1;
    }
    info->width = max_width;
    info->count = max_count;
    info->lines = lines;
}

/*
 * Pops queued text into destination, up to a newline, limit characters or the
 * end of the queue. A line that reaches the queue width ends with a newline.
 * Returns the number of bytes written.
 */
int x1_MSG_queuePop(MsgQueue *queue, unsigned char *destination, int limit) {
    unsigned char *output;
    /* The control decoder advances bytes and the font decoder advances signed chars.
     * Convert the active pointer member explicitly at that API boundary. */
    union {
        unsigned char *bytes;
        signed char *font;
    } input;
    unsigned char *x1_start;
    unsigned char *end;
    int active;
    int count = 0;

    if (limit < 0)
        limit = 1024;
    active = limit > count;
    x1_start = queue->buffer + queue->head;
    end = queue->buffer + queue->tail;
    input.bytes = x1_start;
    *end = 0;
    output = destination;
    x1_xglFontGetStringWidth(x1_msgWidthProbeControl);
    queue->last = 0;

    while (active && input.bytes < end) {
        int code = input.bytes[0];

        input.bytes++;
        if ('/' == code && '[' == *input.bytes) {
            input.bytes++;
            code = *input.bytes++;
            if (MSG_TAG_BYTE_MIN <= code) {
                queue->last = code;
                switch (code) {
                case ']':
                case MIF2_CLEAR_BYTE:
                case MIF2_CLOSE_BYTE: break;
                case MIF2_LABEL_BYTE:
                    queue->label.text = input.bytes;
                    while (0 != *input.bytes++)
                        ;
                    break;
                case MIF2_WAITKEY_BYTE:
                case MIF2_SIGNAL_BYTE:
                case MIF2_WAIT_BYTE: queue->label.value = *input.bytes++; break;
                }
                input.bytes++;
                break;
            }
            input.bytes--;
            for (;;) {
                code = *input.bytes++;
                if (code < 32) {
                    input.bytes--;
                    _copyCTRLCode(&output, &input.bytes);
                } else if (code == ']') {
                    break;
                } else {
                    *output++ = code;
                    if (code >= MSG_LEAD_BYTE_MIN)
                        *output++ = *input.bytes++;
                }
            }
            continue;
        }
        if ('\n' == code) {
            *output++ = code;
            queue->last = code;
            break;
        }
        if (32 > code) {
            input.bytes--;
            _copyCTRLCode(&output, &input.bytes);
            continue;
        }
        if (' ' == code) {
            if (queue->head && !queue->width && input.bytes[1] != ' ')
                continue;
            if (queue->width + x1_xglFontGetStringWidth2((const char *)input.bytes, 2) >= queue->limit) {
                *output++ = '\n';
                queue->last = '\n';
                break;
            }
        }
        {
            unsigned int low = *input.bytes;
            int proportional = 0;
            if (code < MSG_KANJI_BYTE_MIN) {
                unsigned int encoded;
                input.bytes--;
                input.font = (signed char *)input.bytes;
                encoded = x1_xglFontAscii2Euc((signed char)code, &input.font);
                input.bytes = (unsigned char *)input.font;
                code = (unsigned short)(encoded >> 8);
                low = encoded;
                low &= 0xFF;
                input.bytes++;
                proportional = 1;
            } else {
                input.bytes++;
                proportional = ctrlCodeFlags & 1;
            }
            count++;
            *output++ = code;
            if (code > 159) {
                int glyph;

                glyph = x1_xglFontCheckProportional((unsigned char)code, (unsigned char)low);
                *output++ = (unsigned char)low;
                if (!proportional || glyph < 0) {
                    active = limit > count;
                    queue->width += MSG_GLYPH_WIDTH_WIDE;
                } else {
                    unsigned int bounds = x1_xglFontGetProportionalSize(glyph);

                    active = limit > count;
                    queue->width += ((bounds >> 8) & 0xFF) - (bounds & 0xFF) + 1;
                }
            } else {
                active = limit > count;
                queue->width += MSG_GLYPH_WIDTH_NARROW;
            }
        }
    }
    *output = 0;
    queue->head = queue->head + (input.bytes - x1_start);
    queue->count = queue->count + count;
    return output - destination;
}

/*
 * Copies one line of message text from *source to *destination and returns
 * its width. *source is set to NULL at the end of the text.
 */
int x1_MSG_copyln(char **destination, const char **source, int flags) {
    unsigned char *output;
    unsigned char *input;
    unsigned int width;

    output = (unsigned char *)*destination;
    input = (unsigned char *)*source;
    width = 0;
    if (output == 0) {
        return 0;
    }
    for (;;) {
        int code = input[0];

        input++;

        if (code == 0) {
            input = (unsigned char *)0;
            break;
        }
        if (code == '\n') {
            if (2 & flags) {
                *output++ = code;
            }
            if (*input == 0) {
                input = (unsigned char *)0;
            }
            break;
        }
        if ('/' == code && '[' == *input) {
            if ((flags & 1) != 0) {
                *output++ = code;
                *output++ = *input++;
            } else {
                input++;
            }
            code = *input++;
            if (code > 0x7f) {
                if (0 != flags) {
                    *output++ = code;
                    switch (code) {
                    case ']':
                    case MIF2_CLEAR_BYTE:
                    case MIF2_CLOSE_BYTE: break;
                    case MIF2_LABEL_BYTE:
                        while ((*output++ = *input++) != 0) {
                        }
                        break;
                    case MIF2_WAITKEY_BYTE:
                    case MIF2_SIGNAL_BYTE:
                    case MIF2_WAIT_BYTE: *output++ = *input++; break;
                    }
                    *output++ = *input++;
                }
            } else {
                input--;
                for (;;) {
                    code = input[0];
                    input++;
                    if (0x20 > code) {
                        input = input - 1;
                        _copyCTRLCode(&output, &input);
                    } else if (']' == code) {
                        if ((flags & 1) != 0) {
                            *output++ = code;
                        }
                        break;
                    } else {
                        *output++ = code;
                        if (0x8d < code) {
                            *output++ = *input++;
                        }
                    }
                }
            }
            continue;
        }
        if (code < 0x20) {
            input = input - 1;
            _copyCTRLCode(&output, &input);
        } else {
            int isAscii = (code < MSG_KANJI_BYTE_MIN);
            unsigned char low = *input;
            int proportional;

            if (isAscii) {
                unsigned int encoded;

                input--;
                encoded = x1_xglFontAscii2Euc((signed char)code, (signed char **)&input);
                code = (unsigned short)(encoded >> 8);
                low = encoded & 0xff;
                input++;
                proportional = 1;
            } else {
                proportional = ctrlCodeFlags & 1;
                input += 1;
            }
            *output++ = code;
            if (code > 159) {
                int glyph = x1_xglFontCheckProportional(code & 0xFF, low & 0xFF);

                *output++ = low;
                if (proportional && glyph >= 0) {
                    unsigned int bounds = x1_xglFontGetProportionalSize(glyph);

                    width += ((bounds >> 8) & 0xff) - (bounds & 0xff) + 1;
                } else {
                    width += MSG_GLYPH_WIDTH_WIDE;
                }
            } else {
                width = width + MSG_GLYPH_WIDTH_NARROW;
            }
        }
    }
    *output = 0;
    *source = (const char *)input;
    *destination = (char *)output;
    return width;
}

/*
 * Appends length bytes of message text to the queue (the text length when
 * length is negative). Returns the new tail, or -1 when the text does not fit.
 */
int x1_MSG_queuePush(MsgQueue *queue, const unsigned char *text, int capacity, int length) {
    int newTail;
    int tail;
    unsigned char *currentOutput;
    unsigned char *output;
    unsigned char *input;
    unsigned char *end;

    if (length < 0) {
        length = x1_MSG_getSize(text);
    }
    tail = queue->tail;
    newTail = tail + length;
    output = queue->buffer + tail;
    input = (unsigned char *)text;
    end = output + length;
    if (newTail >= queue->size) {
        return -1;
    }
    queue->tail = newTail;
    currentOutput = output;
    if (currentOutput < end) {
        do {
            int code;

            code = *input;
            input++;
            if (code == '/') {
                int bracketCode;

                *currentOutput = '/';
                output++;
                bracketCode = *input;
                if (bracketCode == '[') {
                    *output++ = bracketCode;
                    input++;
                    bracketCode = *input++;
                    if (bracketCode >= MSG_TAG_BYTE_MIN) {
                        *output++ = bracketCode;
                        switch (bracketCode) {
                        case ']':
                        case MIF2_CLEAR_BYTE:
                        case MIF2_CLOSE_BYTE: break;
                        case MIF2_LABEL_BYTE: {
                            int payloadCode;

                            do {
                                *output = *input;
                                currentOutput = output + 1;
                                payloadCode = *output;
                                output = currentOutput;
                                input++;
                            } while (payloadCode != 0);
                            break;
                        }
                        case MIF2_WAITKEY_BYTE:
                        case MIF2_SIGNAL_BYTE:
                        case MIF2_WAIT_BYTE: *output++ = *input++; break;
                        default: break;
                        }
                        *output++ = *input++;
                    } else {
                        input--;
                        for (;;) {
                            bracketCode = *input++;
                            if (bracketCode < 0x20) {
                                input--;
                                _copyCTRLCode(&output, &input);
                            } else if (bracketCode == ']') {
                                currentOutput = output + 1;
                                *output = ']';
                                output = currentOutput;
                                break;
                            } else {
                                *output++ = bracketCode;
                                if (bracketCode >= MSG_LEAD_BYTE_MIN) {
                                    *output++ = *input++;
                                }
                            }
                        }
                    }
                }
            } else if (code == '\n') {
                *currentOutput++ = '\n';
                output = currentOutput;
            } else if (code < 0x20) {
                input--;
                _copyCTRLCode(&output, &input);
            } else {
                *currentOutput++ = code;
                output = currentOutput;
                if (code >= MSG_KANJI_BYTE_MIN) {
                    *currentOutput++ = *input++;
                    output = currentOutput;
                }
            }
            {
                unsigned char *completedOutput = output;

                currentOutput = completedOutput;
                if (completedOutput >= end) {
                    break;
                }
            }
        } while (1);
    }
    return newTail;
}

char *x1_matchBracket(const unsigned char *x1_cursor) {
    unsigned char open = *x1_cursor++;
    unsigned char close;
    unsigned char ch;
    int depth = 1;

    switch (open) {
    case '[': close = ']'; break;
    case '(': close = ')'; break;
    case '{': close = '}'; break;
    default: return 0;
    }
    while ((ch = *x1_cursor++) != 0) {
        if (ch == open) {
            depth++;
        } else if (ch == close) {
            depth--;
            if (depth <= 0) {
                break;
            }
        }
    }
    x1_cursor--;
    return *x1_cursor == close ? (char *)x1_cursor : 0;
}

/*
 * Placeholder entry of the `mfunc` control-code table (listed twice there).
 * MSG_convert calls every entry as handler(out, argc, args) and continues
 * writing at the returned pointer. The other MIF2_* handlers emit their
 * control bytes at `out` and return the end. This one emits nothing: it only
 * walks the argument count and hands `out` back unchanged.
 */
char *x1_MIF2_dummy(char *out, int argc, const Mif2Argument *args) {
    int i;

    for (i = 0; i < argc; i++) {
    }
    return out;
}

void x1_MSG_setArgs(Mif2Argument *args, int argc, const char **strs) {
    const unsigned char *str;
    unsigned char ch;
    unsigned char c1;
    int i;

    for (i = 0; i < argc; i++) {
        str = (const unsigned char *)strs[i];
        ch = str[0];
        c1 = str[1];
        if (ch == '$') {
            continue;
        }
        if ((unsigned)(ch - '0') < 10 || (ch == '-' && (unsigned)(c1 - '0') < 10)) {
            args[i].type = MIF2_ARG_NUMBER;
            if (ch == '0' && c1 == 'x') {
                args[i].value.number = x1_PARSE_int((const char *)str + 2, -1, 16);
            } else {
                args[i].value.number = x1_PARSE_int((const char *)str, -1, 10);
            }
        } else {
            args[i].value.text = (const char *)str;
            args[i].type = MIF2_ARG_TEXT;
        }
    }
}

/*
 * Ruby callback, driven by the phase in command: BEGIN saves the start
 * position, BODY moves the position for the ruby reading, and END returns to
 * the saved end x and undoes the vertical offset. The font module calls it
 * with its draw cursor when it meets the callback code in a text.
 */
static void rubyFont(FontDrawCursor *context, unsigned int command) {
    unsigned int mode = command & RUBY_PHASE_MASK;

    context->flags |= 0x40;
    switch (mode) {
    case RUBY_PHASE_BEGIN:
        rubyX1 = context->x;
        rubyY = context->y;
        return;
    case RUBY_PHASE_BODY: {
        int x = context->x;
        int delta = x - rubyX1;

        rubyX2 = x;
        context->y -= RUBY_Y_OFFSET;
        context->x -= (short)(delta / 2 + (short)((command & 0xff) << 2));
        return;
    }
    case RUBY_PHASE_END:
        context->x = (short)rubyX2;
        context->y += RUBY_Y_OFFSET;
        break;
    default: return;
    }
    return;
}

/*
 * Writes 'base/reading' text as a ruby control sequence: rubyFont callbacks
 * around the base text and the reading. Returns the end of the output.
 */
char *x1_MIF2_ruby(char *out, int argc, const Mif2Argument *args) {
    const char *text = args[0].value.text;
    /* The three bytes behind the callback code name the callback. The original wrote the
     * function's address there. The port writes the index the font module gives it. */
    int callback = x1_xglFontRegisterExtFunc(rubyFont);
    int ch;
    int width;

    *out++ = MIF2_CALLBACK_BYTE;
    *out++ = callback >> 16;
    *out++ = callback >> 8;
    *out++ = callback;
    *out++ = 0;
    *out++ = 0;
    *out++ = 0;
    *out++ = 0;
    while ((ch = (unsigned char)*text++) != '/' && ch != 0) {
        *out++ = ch;
    }
    *out++ = '/';
    if (ch == 0) {
        text--;
    }
    *out++ = '[';
    /* Measure the reading to size the body callback. */
    {
        int ruby_width;
        const char *x1_cursor;
        const unsigned char character_map[96] = {
            0x00, 0x07, 0x11, 0x08, 0x12, 0x09, 0x13, 0x0a, 0x14, 0x0b, 0x15, 0x16, 0x56, 0x17, 0x57, 0x18,
            0x58, 0x19, 0x59, 0x1a, 0x5a, 0x1b, 0x5b, 0x1c, 0x5c, 0x1d, 0x5d, 0x1e, 0x5e, 0x1f, 0x5f, 0x20,
            0x60, 0x21, 0x61, 0x0f, 0x22, 0x62, 0x23, 0x63, 0x24, 0x64, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a,
            0x6a, 0xea, 0x2b, 0x6b, 0xeb, 0x2c, 0x6c, 0xec, 0x2d, 0x6d, 0xed, 0x2e, 0x6e, 0xee, 0x2f, 0x30,
            0x31, 0x32, 0x33, 0x0c, 0x34, 0x0d, 0x35, 0x0e, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x3b, 0x00, 0x3c,
            0x00, 0x00, 0x06, 0x3d, 0x53, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        for (ruby_width = 0, x1_cursor = text; (ch = (unsigned char)*x1_cursor++) != 0;) {
            ruby_width++;
            if (ch >= 0xa0) {
                ch = (unsigned char)*x1_cursor++;
                if (ch >= 0xa3 && ch <= 0xa5) {
                    if (character_map[ch - 0xa0] & 0x40) {
                        ruby_width++;
                    }
                }
            }
        }
        width = ruby_width + RUBY_PHASE_BODY;
    }
    /* Body callback carrying the measured width. */
    *out++ = MIF2_CALLBACK_BYTE;
    *out++ = callback >> 16;
    *out++ = callback >> 8;
    *out++ = callback;
    *out++ = width >> 24;
    *out++ = width >> 16;
    *out++ = width >> 8;
    *out++ = width;
    /* Switch ruby text on, then copy the reading. */
    *out++ = MIF2_RUBY_BYTE;
    *out++ = 1;
    while ((ch = (unsigned char)*text++) != '/' && ch != 0) {
        *out++ = ch;
    }
    *out++ = MIF2_RUBY_BYTE;
    *out++ = 0;
    *out++ = MIF2_CALLBACK_BYTE;
    *out++ = callback >> 16;
    *out++ = callback >> 8;
    *out++ = callback;
    *out++ = 0x20;
    *out++ = 0;
    *out++ = 0;
    *out++ = 0;
    *out++ = ']';
    *out = 0;
    return out;
}

char *x1_MIF2_font(char *out, int argc, const Mif2Argument *args) {
    const unsigned char *text = args[0].value.bytes;
    unsigned char ch;

    *out++ = (unsigned char)MIF2_FONT_ESCAPE_BYTE;
    *out++ = (unsigned char)MIF2_FONT_BEGIN_BYTE;
    while ((ch = *text++) != '/' && ch != 0) {
        *out++ = ch;
    }
    *out++ = (unsigned char)MIF2_FONT_ESCAPE_BYTE;
    *out++ = (unsigned char)MIF2_FONT_END_BYTE;
    *out = 0;
    return out;
}

char *x1_MIF2_color(char *out, int argc, const Mif2Argument *args) {
    char *end;
    unsigned int rgb = args[0].value.number;

    out[0] = (unsigned char)MIF2_COLOR_BYTE;
    out[1] = rgb >> 16;
    out[2] = rgb >> 8;
    out[3] = rgb;
    end = &out[4];
    *end = '\0';
    return end;
}

char *x1_MIF2_label(char *out, int argc, const Mif2Argument *args) {
    const unsigned char *text = args[0].value.bytes;
    unsigned char ch;

    *out++ = '/';
    *out++ = '[';
    *out++ = (char)(unsigned char)MIF2_LABEL_BYTE;
    while ((ch = (*out++ = *text++)) != 0) {
    }
    *out++ = ']';
    *out = 0;
    return out;
}

char *x1_MIF2_clear(char *out, int argc, const Mif2Argument *args) {
    char *end;

    out[0] = '/';
    out[1] = '[';
    out[2] = (char)(unsigned char)MIF2_CLEAR_BYTE;
    out[3] = ']';
    end = &out[4];
    *end = '\0';
    return end;
}

char *x1_MIF2_close(char *out, int argc, const Mif2Argument *args) {
    char *end;

    out[0] = '/';
    out[1] = '[';
    out[2] = (char)(unsigned char)MIF2_CLOSE_BYTE;
    out[3] = ']';
    end = &out[4];
    *end = '\0';
    return end;
}

char *x1_MIF2_waitkey(char *out, int argc, const Mif2Argument *args) {
    char *end;
    int key = args[0].value.number;

    out[0] = '/';
    out[1] = '[';
    out[2] = (char)(unsigned char)MIF2_WAITKEY_BYTE;
    out[3] = key;
    out[4] = ']';
    end = &out[5];
    *end = '\0';
    return end;
}

char *x1_MIF2_wait(char *out, int argc, const Mif2Argument *args) {
    char *end;
    int frames = args[0].value.number;

    out[0] = '/';
    out[1] = '[';
    out[2] = (char)(unsigned char)MIF2_WAIT_BYTE;
    out[3] = frames;
    out[4] = ']';
    end = &out[5];
    *end = '\0';
    return end;
}

char *x1_MIF2_gaiji(char *out, int argc, const Mif2Argument *args) {
    int glyph = args[0].value.number + MSG_GAIJI_BASE;
    char *end = &out[2];

    out[0] = MSG_GAIJI_LEAD_BYTE;
    out[1] = glyph;
    *end = '\0';
    return end;
}

char *x1_MIF2_code(char *out, int argc, const Mif2Argument *args) {
    char *end = &out[1];
    unsigned char code = args[0].value.number;

    out[0] = code;
    end[0] = '\0';
    return end;
}

/*
 * Looks up name in the mfunc[] control-code table and returns the matching
 * row, or NULL if the table is empty or no row's name matches.
 */
static MsgFuncEntry *findMsgFunc(const char *name) {
    MsgFuncEntry *entry = mfunc;

    if (entry->name != 0) {
        do {
            if (strcmp(name, entry->name) == 0) {
                return entry;
            }
            entry++;
        } while (entry->name != 0);
    }
    return 0;
}

/*
 * Converts message text into destination. Each /[ ] tag runs the handler of
 * its mfunc[] row. A tag with no matching row is copied as text. Returns cnvCH.
 */
unsigned int x1_MSG_convert(unsigned char *destination, int capacity, const char *text, int length) {
    char bracket[256];
    const char *tokens[MIF2_ARGUMENT_MAX];
    Mif2Argument args[MIF2_ARGUMENT_MAX];
    unsigned char *output;
    unsigned char *input;
    unsigned char *end;
    int width = 0;

    cnvCH = 0;
    cnvCW = 0;
    input = (unsigned char *)text;
    if (length < 0)
        length = strlen(text);
    end = input + length;
    output = destination;
    while (input < end) {
        int code = *input++;
        if (code == '/') {
            if (*input == '[') {
                char *closing = x1_matchBracket(input);
                if (closing) {
                    char *token;
                    int span;
                    input++;
                    span = (unsigned char *)closing - input;
                    strncpy(bracket, (const char *)input, span);
                    input = (unsigned char *)closing + 1;
                    bracket[span] = 0;
                    token = x1_STR_tokenGetNext(bracket, x1_tokenDelimiters);
                    while (token) {
                        int argc = 0;
                        MsgFuncEntry *entry = findMsgFunc(token);
                        if (entry) {
                            int type;
                            token = x1_STR_tokenGetNext(0, x1_tokenDelimiters);
                            type = x1_STR_tokenGetType();
                            if (token) {
                                tokens[argc++] = token;
                                if (type != ')') {
                                    do {
                                        token = x1_STR_tokenGetNext(0, x1_tokenDelimiters);
                                        type = x1_STR_tokenGetType();
                                        if (!token)
                                            break;
                                        tokens[argc++] = token;
                                    } while (type != ')');
                                }
                            }
                            x1_MSG_setArgs(args, argc, tokens);
                            {
                                /* The original checked that the handler's address lay in
                                 * the program's code before the call. */
                                char *(*handler)(char *, int, const Mif2Argument *) = entry->handler;
                                if (handler != 0)
                                    output = (unsigned char *)handler((char *)output, argc, args);
                            }
                            if (!token)
                                break;
                        } else {
                            do {
                                *output = *token++;
                            } while (*output++);
                            output--;
                        }
                        token = x1_STR_tokenGetNext(0, x1_tokenDelimiters);
                    }
                }
            } else {
                *output++ = code;
            }
        } else if (code == '\n') {
            if (cnvCW < width)
                cnvCW = width;
            *output++ = code;
        } else if (code < 32) {
            input--;
            _copyCTRLCode(&output, &input);
        } else {
            *output++ = code;
            if (code >= MSG_LEAD_BYTE_MIN)
                *output++ = *input++;
            width++;
        }
    }
    *output = 0;
    return cnvCH;
}

void x1_MBUF_init(void) {
    int slot;

    slot = MSG_BUFFER_COUNT - 1;
    do {
        x1_msg_buffer[slot].active = 0;
        slot--;
    } while (slot >= 0);
}

/* Claims the first inactive message buffer with a plain workspace cursor. Returns 0 when none is free. */
MsgBuffer *x1_MBUF_create2(void) {
    int slot = -1;
    int i;
    MsgBuffer *buffer;

    for (i = 0; i < MSG_BUFFER_COUNT; i++) {
        buffer = &x1_msg_buffer[i];
        if (!(buffer->active & 1)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return 0;
    }
    buffer = &x1_msg_buffer[slot];
    buffer->active = 1;
    buffer->capacity = MSG_BUFFER_WORKSPACE_SIZE;
    buffer->x1_cursor = buffer->workspace;
    return buffer;
}

/*
 * Claims the first inactive message buffer and lays out entry_count entry
 * pointers at the start of its workspace, each entry_size bytes (rounded up
 * to a multiple of 4). Returns 0 when none is free.
 */
MsgBuffer *x1_MBUF_create(int entry_size, int entry_count) {
    int slot = -1;
    int i;
    MsgBuffer *buffer;
    unsigned char *workspace;

    for (i = 0; i < MSG_BUFFER_COUNT; i++) {
        buffer = &x1_msg_buffer[i];
        if (!(buffer->active & 1)) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return 0;
    }
    buffer = &x1_msg_buffer[slot];
    entry_size = ((entry_size + 3) / 4) * 4;
    workspace = buffer->workspace;
    buffer->active = 1;
    buffer->capacity = 0;
    buffer->entry_table = (unsigned char **)workspace;
    buffer->x1_cursor = workspace + entry_count * sizeof(buffer->entry_table[0]);
    for (i = 0; i < entry_count; i++) {
        *buffer->x1_cursor = 0;
        buffer->entry_table[i] = buffer->x1_cursor;
        buffer->x1_cursor += entry_size;
    }
    return buffer;
}

void x1_MBUF_dispose(MsgBuffer *buffer) {
    buffer->active = 0;
}

static void _copyCTRLCode(unsigned char **destination, unsigned char **source) {
    unsigned char *input = *source;
    unsigned char *output = *destination;
    int code = *input++;

    *output++ = code;
    switch (code) {
    case 6:
    case MIF2_COLOR_BYTE:
    case 15:
        *output++ = *input++;
        /* fall through */
    case 18:
        *output++ = *input++;
        /* fall through */
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 13:
    case MIF2_RUBY_BYTE: *output++ = *input++; break;
    case 8:
        code = *input++;
        if (code & 1) {
            *output++ = *input++;
            *output++ = *input++;
        }
        if (code & 2) {
            *output++ = *input++;
            *output++ = *input++;
        }
        if (code & 4) {
            *output++ = *input++;
            *output++ = *input++;
            *output++ = *input++;
        }
        break;
    case 14:
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        break;
    case MIF2_CALLBACK_BYTE:
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        *output++ = *input++;
        break;
    case MIF2_FONT_ESCAPE_BYTE:
        if (*input) {
            ctrlCodeFlags |= 1;
        } else {
            ctrlCodeFlags &= ~1;
        }
        *output++ = *input++;
        break;
    }
    *destination = output;
    *source = input;
}

static void _skipCTRLCode(unsigned char **source) {
    unsigned char *x1_cursor = *source;
    unsigned char code = *x1_cursor++;

    switch (code) {
    case 8:
        code = *x1_cursor++;
        if (code & 1) {
            x1_cursor += 2;
        }
        if (code & 2) {
            x1_cursor += 2;
        }
        if (!(code & 4)) {
            break;
        }
        /* fall through */
    case 6:
    case MIF2_COLOR_BYTE:
    case 15: x1_cursor += 3; break;
    case 14: x1_cursor += 5; break;
    case 18: x1_cursor += 2; break;
    case MIF2_CALLBACK_BYTE: x1_cursor += 9; break;
    case MIF2_FONT_ESCAPE_BYTE:
        if (*x1_cursor) {
            ctrlCodeFlags |= 1;
        } else {
            ctrlCodeFlags &= ~1;
        }
        /* fall through */
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 13:
    case MIF2_RUBY_BYTE: x1_cursor++; break;
    }
    *source = x1_cursor;
}
