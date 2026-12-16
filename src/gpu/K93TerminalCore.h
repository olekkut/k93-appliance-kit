/*
 * K93TerminalCore.h
 * K93ApplianceKit - Pure C99 VT220/xterm-256color/24-bit truecolor terminal
 * state machine over libvterm with bounded scrollback and dirty-row tracking.
 */

#ifndef K93_TERMINAL_CORE_H
#define K93_TERMINAL_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K93_TERM_DEFAULT_COLS       128
#define K93_TERM_DEFAULT_ROWS       49
#define K93_TERM_DEFAULT_SCROLLBACK 2000
#define K93_TERM_MAX_ROWS           256
#define K93_TERM_MAX_COLS           512

/* Cell attribute bitmask */
#define K93_TERM_ATTR_BOLD          (1u << 0)
#define K93_TERM_ATTR_UNDERLINE     (1u << 1)
#define K93_TERM_ATTR_ITALIC        (1u << 2)
#define K93_TERM_ATTR_REVERSE       (1u << 3)
#define K93_TERM_ATTR_BLINK         (1u << 4)
#define K93_TERM_ATTR_STRIKE        (1u << 5)
#define K93_TERM_ATTR_WIDE          (1u << 6)
#define K93_TERM_ATTR_CONTINUATION  (1u << 7)

/* Input key modifier bitmask */
#define K93_TERM_MOD_NONE           0u
#define K93_TERM_MOD_SHIFT          (1u << 0)
#define K93_TERM_MOD_ALT            (1u << 1)
#define K93_TERM_MOD_CTRL           (1u << 2)

typedef enum K93TerminalCursorShape {
    K93_TERM_CURSOR_BLOCK = 0,
    K93_TERM_CURSOR_UNDERLINE = 1,
    K93_TERM_CURSOR_BAR = 2
} K93TerminalCursorShape;

typedef enum K93TerminalKey {
    K93_TERM_KEY_NONE = 0,
    K93_TERM_KEY_ENTER,
    K93_TERM_KEY_TAB,
    K93_TERM_KEY_BACKSPACE,
    K93_TERM_KEY_ESCAPE,
    K93_TERM_KEY_UP,
    K93_TERM_KEY_DOWN,
    K93_TERM_KEY_LEFT,
    K93_TERM_KEY_RIGHT,
    K93_TERM_KEY_HOME,
    K93_TERM_KEY_END,
    K93_TERM_KEY_PAGE_UP,
    K93_TERM_KEY_PAGE_DOWN,
    K93_TERM_KEY_INSERT,
    K93_TERM_KEY_DELETE,
    K93_TERM_KEY_F1,
    K93_TERM_KEY_F2,
    K93_TERM_KEY_F3,
    K93_TERM_KEY_F4,
    K93_TERM_KEY_F5,
    K93_TERM_KEY_F6,
    K93_TERM_KEY_F7,
    K93_TERM_KEY_F8,
    K93_TERM_KEY_F9,
    K93_TERM_KEY_F10,
    K93_TERM_KEY_F11,
    K93_TERM_KEY_F12
} K93TerminalKey;

typedef enum K93TerminalMouseAction {
    K93_TERM_MOUSE_PRESS = 0,
    K93_TERM_MOUSE_RELEASE = 1,
    K93_TERM_MOUSE_MOVE = 2,
    K93_TERM_MOUSE_WHEEL_UP = 3,
    K93_TERM_MOUSE_WHEEL_DOWN = 4
} K93TerminalMouseAction;

typedef struct K93TerminalCell {
    uint32_t codepoint; /* Unicode scalar value (0x20 or 0 if blank) */
    uint32_t fg_rgba;   /* 0xRRGGBBAA */
    uint32_t bg_rgba;   /* 0xRRGGBBAA */
    uint8_t  attrs;     /* K93_TERM_ATTR_* bitmask */
    uint8_t  width;     /* Cell width: 1 or 2 */
    uint16_t reserved;
} K93TerminalCell;

typedef struct K93TerminalCursor {
    int row;
    int col;
    int visible;
    int blink;
    K93TerminalCursorShape shape;
} K93TerminalCursor;

typedef void (*K93TerminalOutputFn)(const uint8_t *bytes, size_t len, void *ctx);
typedef void (*K93TerminalBellFn)(void *ctx);

typedef struct K93TerminalCore K93TerminalCore;

/* Lifecycle (pass <= 0 for defaults: 49 rows, 128 cols, 2000 scrollback) */
K93TerminalCore *k93_terminal_create(int rows, int cols, int scrollback_lines);
void k93_terminal_destroy(K93TerminalCore *term);
void k93_terminal_reset(K93TerminalCore *term, int hard);
int  k93_terminal_resize(K93TerminalCore *term, int rows, int cols);

/* Callbacks and palette */
void k93_terminal_set_output_callback(K93TerminalCore *term,
                                      K93TerminalOutputFn fn,
                                      void *ctx);
void k93_terminal_set_bell_callback(K93TerminalCore *term,
                                    K93TerminalBellFn fn,
                                    void *ctx);
void k93_terminal_set_default_colors(K93TerminalCore *term,
                                     uint32_t fg_rgba,
                                     uint32_t bg_rgba);
void k93_terminal_set_palette_color(K93TerminalCore *term,
                                    int index,
                                    uint32_t rgba);

/* Feed raw VT/UTF-8 byte stream from PTY/SSH/serial */
size_t k93_terminal_feed(K93TerminalCore *term, const uint8_t *bytes, size_t len);

/* Geometry & scrollback state */
int  k93_terminal_rows(const K93TerminalCore *term);
int  k93_terminal_cols(const K93TerminalCore *term);
int  k93_terminal_scrollback_count(const K93TerminalCore *term);
int  k93_terminal_scrollback_capacity(const K93TerminalCore *term);
void k93_terminal_set_scroll_offset(K93TerminalCore *term, int lines_up);
int  k93_terminal_scroll_offset(const K93TerminalCore *term);
int  k93_terminal_alt_screen_active(const K93TerminalCore *term);
const char *k93_terminal_title(const K93TerminalCore *term);

/* Cell & cursor queries (k93_terminal_get_cell respects scroll_offset) */
int  k93_terminal_get_cell(const K93TerminalCore *term,
                           int row,
                           int col,
                           K93TerminalCell *out_cell);
int  k93_terminal_get_scrollback_cell(const K93TerminalCore *term,
                                      int lines_above_top,
                                      int col,
                                      K93TerminalCell *out_cell);
void k93_terminal_get_cursor(const K93TerminalCore *term,
                             K93TerminalCursor *out_cursor);

/* Dirty-row bitmap damage tracking */
int  k93_terminal_has_dirty_rows(const K93TerminalCore *term);
int  k93_terminal_is_row_dirty(const K93TerminalCore *term, int row);
void k93_terminal_mark_all_dirty(K93TerminalCore *term);
void k93_terminal_clear_dirty(K93TerminalCore *term);

/* Input encoding helpers (returns bytes written into out; 0 on error) */
size_t k93_terminal_encode_utf8(K93TerminalCore *term,
                                uint32_t codepoint,
                                uint8_t mods,
                                uint8_t *out,
                                size_t out_cap);
size_t k93_terminal_encode_key(K93TerminalCore *term,
                               K93TerminalKey key,
                               uint8_t mods,
                               uint8_t *out,
                               size_t out_cap);
size_t k93_terminal_encode_ctrl_char(char ch, uint8_t *out, size_t out_cap);
size_t k93_terminal_encode_mouse(const K93TerminalCore *term,
                                 int row,
                                 int col,
                                 int button,
                                 K93TerminalMouseAction action,
                                 uint8_t mods,
                                 uint8_t *out,
                                 size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* K93_TERMINAL_CORE_H */
