/*
 * K93TerminalCore.c
 * K93ApplianceKit - Pure C99 VT220/xterm-256color/24-bit truecolor terminal
 * state machine over libvterm with bounded scrollback and dirty-row tracking.
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "gpu/K93TerminalCore.h"
#include "vterm.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define K93_TERM_MAX_SCROLLBACK 10000
#define K93_TERM_DIRTY_WORDS    ((K93_TERM_MAX_ROWS + 63) / 64)
#define K93_TERM_TITLE_MAX      256

typedef struct K93ScrollbackRow {
    K93TerminalCell *cells;
    int              cols;
} K93ScrollbackRow;

struct K93TerminalCore {
    VTerm       *vt;
    VTermState  *state;
    VTermScreen *screen;

    int rows;
    int cols;

    uint32_t default_fg_rgba;
    uint32_t default_bg_rgba;

    K93ScrollbackRow *sb_rows;
    int               sb_cap;
    int               sb_head;  /* Next write slot in [0, sb_cap) */
    int               sb_count; /* Stored lines in [0, sb_cap] */
    int               scroll_offset;

    uint64_t dirty_bits[K93_TERM_DIRTY_WORDS];

    K93TerminalCursor cursor;
    int               alt_screen;
    int               mouse_mode;
    char              title[K93_TERM_TITLE_MAX];
    size_t            title_len;

    K93TerminalOutputFn output_fn;
    void               *output_ctx;
    K93TerminalBellFn   bell_fn;
    void               *bell_ctx;

    /* Internal temporary capture buffer for encode_utf8/encode_key */
    int      capturing;
    uint8_t *capture_buf;
    size_t   capture_cap;
    size_t   capture_len;
};

static uint32_t k93_pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((uint32_t)r << 24) |
           ((uint32_t)g << 16) |
           ((uint32_t)b << 8)  |
           (uint32_t)a;
}

static void k93_unpack_vterm_rgb(uint32_t rgba, VTermColor *out) {
    vterm_color_rgb(out,
                    (uint8_t)((rgba >> 24) & 0xFFu),
                    (uint8_t)((rgba >> 16) & 0xFFu),
                    (uint8_t)((rgba >> 8)  & 0xFFu));
}

static void k93_mark_row_dirty_internal(K93TerminalCore *term, int row) {
    if (!term || row < 0 || row >= term->rows || row >= K93_TERM_MAX_ROWS) {
        return;
    }
    term->dirty_bits[row / 64] |= (UINT64_C(1) << (row % 64));
}

static void k93_mark_rect_dirty(K93TerminalCore *term, VTermRect rect) {
    int r;
    int start = rect.start_row < 0 ? 0 : rect.start_row;
    int end = rect.end_row > term->rows ? term->rows : rect.end_row;
    for (r = start; r < end; ++r) {
        k93_mark_row_dirty_internal(term, r);
    }
}

static void k93_convert_vterm_cell(const K93TerminalCore *term,
                                   const VTermScreenCell *src,
                                   K93TerminalCell *dst) {
    VTermColor fg = src->fg;
    VTermColor bg = src->bg;
    uint32_t fg_rgba;
    uint32_t bg_rgba;
    uint8_t attrs = 0;

    if (VTERM_COLOR_IS_DEFAULT_FG(&fg)) {
        fg_rgba = term->default_fg_rgba;
    } else {
        vterm_screen_convert_color_to_rgb(term->screen, &fg);
        fg_rgba = k93_pack_rgba(fg.rgb.red, fg.rgb.green, fg.rgb.blue, 0xFFu);
    }

    if (VTERM_COLOR_IS_DEFAULT_BG(&bg)) {
        bg_rgba = term->default_bg_rgba;
    } else {
        vterm_screen_convert_color_to_rgb(term->screen, &bg);
        bg_rgba = k93_pack_rgba(bg.rgb.red, bg.rgb.green, bg.rgb.blue, 0xFFu);
    }

    if (src->attrs.bold) {
        attrs |= K93_TERM_ATTR_BOLD;
    }
    if (src->attrs.underline) {
        attrs |= K93_TERM_ATTR_UNDERLINE;
    }
    if (src->attrs.italic) {
        attrs |= K93_TERM_ATTR_ITALIC;
    }
    if (src->attrs.blink) {
        attrs |= K93_TERM_ATTR_BLINK;
    }
    if (src->attrs.strike) {
        attrs |= K93_TERM_ATTR_STRIKE;
    }
    if (src->attrs.reverse) {
        uint32_t tmp = fg_rgba;
        fg_rgba = bg_rgba;
        bg_rgba = tmp;
        attrs |= K93_TERM_ATTR_REVERSE;
    }
    if (src->width == 2) {
        attrs |= K93_TERM_ATTR_WIDE;
    } else if (src->width == 0) {
        attrs |= K93_TERM_ATTR_CONTINUATION;
    }

    dst->codepoint = src->chars[0];
    if (dst->codepoint == 0) {
        dst->codepoint = (uint32_t)' ';
    }
    dst->fg_rgba = fg_rgba;
    dst->bg_rgba = bg_rgba;
    dst->attrs = attrs;
    dst->width = (src->width > 0 && src->width <= 2) ? (uint8_t)src->width : (uint8_t)1;
    dst->reserved = 0;
}

static void k93_clear_scrollback_internal(K93TerminalCore *term) {
    int i;
    if (!term || !term->sb_rows) {
        return;
    }
    for (i = 0; i < term->sb_cap; ++i) {
        free(term->sb_rows[i].cells);
        term->sb_rows[i].cells = NULL;
        term->sb_rows[i].cols = 0;
    }
    term->sb_head = 0;
    term->sb_count = 0;
    term->scroll_offset = 0;
}

/* libvterm output callback */
static void k93_on_vterm_output(const char *s, size_t len, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    if (!term || !s || len == 0) {
        return;
    }
    if (term->capturing) {
        if (term->capture_buf && term->capture_len < term->capture_cap) {
            size_t avail = term->capture_cap - term->capture_len;
            size_t copy_len = len < avail ? len : avail;
            memcpy(term->capture_buf + term->capture_len, s, copy_len);
            term->capture_len += copy_len;
        }
        return;
    }
    if (term->output_fn) {
        term->output_fn((const uint8_t *)s, len, term->output_ctx);
    }
}

/* libvterm screen callbacks */
static int k93_cb_damage(VTermRect rect, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    if (term) {
        k93_mark_rect_dirty(term, rect);
    }
    return 1;
}

static int k93_cb_moverect(VTermRect dest, VTermRect src, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    if (term) {
        k93_mark_rect_dirty(term, dest);
        k93_mark_rect_dirty(term, src);
    }
    return 0; /* Let libvterm also emit damage notifications cleanly */
}

static int k93_cb_movecursor(VTermPos pos, VTermPos oldpos, int visible, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    if (!term) {
        return 1;
    }
    k93_mark_row_dirty_internal(term, oldpos.row);
    k93_mark_row_dirty_internal(term, pos.row);
    term->cursor.row = pos.row;
    term->cursor.col = pos.col;
    term->cursor.visible = visible ? 1 : 0;
    return 1;
}

static int k93_cb_settermprop(VTermProp prop, VTermValue *val, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    if (!term || !val) {
        return 1;
    }
    switch (prop) {
        case VTERM_PROP_CURSORVISIBLE:
            term->cursor.visible = val->boolean ? 1 : 0;
            k93_mark_row_dirty_internal(term, term->cursor.row);
            break;
        case VTERM_PROP_CURSORBLINK:
            term->cursor.blink = val->boolean ? 1 : 0;
            break;
        case VTERM_PROP_CURSORSHAPE:
            if (val->number == VTERM_PROP_CURSORSHAPE_UNDERLINE) {
                term->cursor.shape = K93_TERM_CURSOR_UNDERLINE;
            } else if (val->number == VTERM_PROP_CURSORSHAPE_BAR_LEFT) {
                term->cursor.shape = K93_TERM_CURSOR_BAR;
            } else {
                term->cursor.shape = K93_TERM_CURSOR_BLOCK;
            }
            k93_mark_row_dirty_internal(term, term->cursor.row);
            break;
        case VTERM_PROP_ALTSCREEN:
            term->alt_screen = val->boolean ? 1 : 0;
            if (term->alt_screen) {
                term->scroll_offset = 0;
            }
            k93_terminal_mark_all_dirty(term);
            break;
        case VTERM_PROP_MOUSE:
            term->mouse_mode = val->number;
            break;
        case VTERM_PROP_TITLE: {
            if (val->string.initial) {
                term->title_len = 0;
                term->title[0] = '\0';
            }
            if (val->string.str && val->string.len > 0) {
                size_t avail = (sizeof(term->title) - 1u) - term->title_len;
                size_t copy_len = val->string.len < avail ? val->string.len : avail;
                if (copy_len > 0) {
                    memcpy(term->title + term->title_len, val->string.str, copy_len);
                    term->title_len += copy_len;
                    term->title[term->title_len] = '\0';
                }
            }
            break;
        }
        default:
            break;
    }
    return 1;
}

static int k93_cb_bell(void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    if (term && term->bell_fn) {
        term->bell_fn(term->bell_ctx);
    }
    return 1;
}

static int k93_cb_resize(int rows, int cols, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    if (term) {
        term->rows = rows;
        term->cols = cols;
        k93_terminal_mark_all_dirty(term);
    }
    return 1;
}

static int k93_cb_sb_pushline(int cols, const VTermScreenCell *cells, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    K93ScrollbackRow *slot;
    int c;

    if (!term || !term->sb_rows || term->sb_cap <= 0 || cols <= 0 || !cells) {
        return 0;
    }
    if ((size_t)cols > SIZE_MAX / sizeof(K93TerminalCell)) {
        return 0;
    }

    slot = &term->sb_rows[term->sb_head];
    if (slot->cols != cols || !slot->cells) {
        K93TerminalCell *grown = (K93TerminalCell *)realloc(
            slot->cells, (size_t)cols * sizeof(K93TerminalCell));
        if (!grown) {
            return 0;
        }
        slot->cells = grown;
        slot->cols = cols;
    }

    for (c = 0; c < cols; ++c) {
        k93_convert_vterm_cell(term, &cells[c], &slot->cells[c]);
    }

    term->sb_head = (term->sb_head + 1) % term->sb_cap;
    if (term->sb_count < term->sb_cap) {
        term->sb_count++;
    }
    if (term->scroll_offset > 0) {
        if (term->scroll_offset < term->sb_count) {
            term->scroll_offset++;
        }
        k93_terminal_mark_all_dirty(term);
    }
    return 1;
}

static int k93_cb_sb_popline(int cols, VTermScreenCell *cells, void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    K93ScrollbackRow *slot;
    int idx;
    int c;

    if (!term || !term->sb_rows || term->sb_count <= 0 || cols <= 0 || !cells) {
        return 0;
    }

    idx = (term->sb_head + term->sb_cap - 1) % term->sb_cap;
    slot = &term->sb_rows[idx];

    for (c = 0; c < cols; ++c) {
        memset(&cells[c], 0, sizeof(cells[c]));
        if (slot->cells && c < slot->cols) {
            const K93TerminalCell *src = &slot->cells[c];
            uint32_t fg = src->fg_rgba;
            uint32_t bg = src->bg_rgba;

            cells[c].chars[0] = (src->codepoint == (uint32_t)' ') ? 0 : src->codepoint;
            cells[c].width = (src->attrs & K93_TERM_ATTR_CONTINUATION)
                ? 0
                : (char)(src->width > 0 ? src->width : 1);
            if (src->attrs & K93_TERM_ATTR_BOLD)      cells[c].attrs.bold = 1;
            if (src->attrs & K93_TERM_ATTR_UNDERLINE) cells[c].attrs.underline = 1;
            if (src->attrs & K93_TERM_ATTR_ITALIC)    cells[c].attrs.italic = 1;
            if (src->attrs & K93_TERM_ATTR_BLINK)     cells[c].attrs.blink = 1;
            if (src->attrs & K93_TERM_ATTR_STRIKE)    cells[c].attrs.strike = 1;
            if (src->attrs & K93_TERM_ATTR_REVERSE) {
                uint32_t tmp = fg;
                fg = bg;
                bg = tmp;
                cells[c].attrs.reverse = 1;
            }
            k93_unpack_vterm_rgb(fg, &cells[c].fg);
            k93_unpack_vterm_rgb(bg, &cells[c].bg);
        } else {
            cells[c].width = 1;
            k93_unpack_vterm_rgb(term->default_fg_rgba, &cells[c].fg);
            k93_unpack_vterm_rgb(term->default_bg_rgba, &cells[c].bg);
        }
    }

    term->sb_head = idx;
    term->sb_count--;
    if (term->scroll_offset > term->sb_count) {
        term->scroll_offset = term->sb_count;
    }
    return 1;
}

static int k93_cb_sb_clear(void *user) {
    K93TerminalCore *term = (K93TerminalCore *)user;
    k93_clear_scrollback_internal(term);
    k93_terminal_mark_all_dirty(term);
    return 1;
}

static const VTermScreenCallbacks k93_screen_callbacks = {
    k93_cb_damage,
    k93_cb_moverect,
    k93_cb_movecursor,
    k93_cb_settermprop,
    k93_cb_bell,
    k93_cb_resize,
    k93_cb_sb_pushline,
    k93_cb_sb_popline,
    k93_cb_sb_clear
};

K93TerminalCore *k93_terminal_create(int rows, int cols, int scrollback_lines) {
    K93TerminalCore *term;
    VTermColor fg_col;
    VTermColor bg_col;

    if (rows <= 0) {
        rows = K93_TERM_DEFAULT_ROWS;
    } else if (rows > K93_TERM_MAX_ROWS) {
        rows = K93_TERM_MAX_ROWS;
    }

    if (cols <= 0) {
        cols = K93_TERM_DEFAULT_COLS;
    } else if (cols > K93_TERM_MAX_COLS) {
        cols = K93_TERM_MAX_COLS;
    }

    if (scrollback_lines < 0) {
        scrollback_lines = K93_TERM_DEFAULT_SCROLLBACK;
    } else if (scrollback_lines == 0) {
        scrollback_lines = K93_TERM_DEFAULT_SCROLLBACK;
    } else if (scrollback_lines > K93_TERM_MAX_SCROLLBACK) {
        scrollback_lines = K93_TERM_MAX_SCROLLBACK;
    }

    term = (K93TerminalCore *)calloc(1, sizeof(K93TerminalCore));
    if (!term) {
        return NULL;
    }

    term->rows = rows;
    term->cols = cols;
    term->sb_cap = scrollback_lines;
    term->default_fg_rgba = 0xE6EDF3FFu;
    term->default_bg_rgba = 0x0D1117FFu;
    term->cursor.visible = 1;
    term->cursor.blink = 1;
    term->cursor.shape = K93_TERM_CURSOR_BLOCK;

    term->sb_rows = (K93ScrollbackRow *)calloc((size_t)scrollback_lines,
                                               sizeof(K93ScrollbackRow));
    if (!term->sb_rows) {
        free(term);
        return NULL;
    }

    term->vt = vterm_new(rows, cols);
    if (!term->vt) {
        free(term->sb_rows);
        free(term);
        return NULL;
    }

    vterm_set_utf8(term->vt, 1);
    vterm_output_set_callback(term->vt, k93_on_vterm_output, term);

    term->state = vterm_obtain_state(term->vt);
    term->screen = vterm_obtain_screen(term->vt);

    vterm_screen_enable_altscreen(term->screen, 1);
    vterm_screen_set_damage_merge(term->screen, VTERM_DAMAGE_ROW);
    vterm_screen_set_callbacks(term->screen, &k93_screen_callbacks, term);

    k93_unpack_vterm_rgb(term->default_fg_rgba, &fg_col);
    k93_unpack_vterm_rgb(term->default_bg_rgba, &bg_col);
    vterm_screen_set_default_colors(term->screen, &fg_col, &bg_col);
    vterm_screen_reset(term->screen, 1);
    vterm_screen_flush_damage(term->screen);
    k93_terminal_mark_all_dirty(term);

    return term;
}

void k93_terminal_destroy(K93TerminalCore *term) {
    if (!term) {
        return;
    }
    k93_clear_scrollback_internal(term);
    free(term->sb_rows);
    if (term->vt) {
        vterm_free(term->vt);
    }
    free(term);
}

void k93_terminal_reset(K93TerminalCore *term, int hard) {
    if (!term || !term->screen) {
        return;
    }
    if (hard) {
        k93_clear_scrollback_internal(term);
    }
    vterm_screen_reset(term->screen, hard ? 1 : 0);
    vterm_screen_flush_damage(term->screen);
    term->scroll_offset = 0;
    k93_terminal_mark_all_dirty(term);
}

int k93_terminal_resize(K93TerminalCore *term, int rows, int cols) {
    if (!term || !term->vt || rows <= 0 || cols <= 0) {
        return -1;
    }
    if (rows > K93_TERM_MAX_ROWS) {
        rows = K93_TERM_MAX_ROWS;
    }
    if (cols > K93_TERM_MAX_COLS) {
        cols = K93_TERM_MAX_COLS;
    }
    if (rows == term->rows && cols == term->cols) {
        return 0;
    }
    vterm_set_size(term->vt, rows, cols);
    term->rows = rows;
    term->cols = cols;
    vterm_screen_flush_damage(term->screen);
    k93_terminal_mark_all_dirty(term);
    return 0;
}

void k93_terminal_set_output_callback(K93TerminalCore *term,
                                      K93TerminalOutputFn fn,
                                      void *ctx) {
    if (!term) {
        return;
    }
    term->output_fn = fn;
    term->output_ctx = ctx;
}

void k93_terminal_set_bell_callback(K93TerminalCore *term,
                                    K93TerminalBellFn fn,
                                    void *ctx) {
    if (!term) {
        return;
    }
    term->bell_fn = fn;
    term->bell_ctx = ctx;
}

void k93_terminal_set_default_colors(K93TerminalCore *term,
                                     uint32_t fg_rgba,
                                     uint32_t bg_rgba) {
    VTermColor fg_col;
    VTermColor bg_col;
    if (!term || !term->screen) {
        return;
    }
    term->default_fg_rgba = fg_rgba;
    term->default_bg_rgba = bg_rgba;
    k93_unpack_vterm_rgb(fg_rgba, &fg_col);
    k93_unpack_vterm_rgb(bg_rgba, &bg_col);
    vterm_screen_set_default_colors(term->screen, &fg_col, &bg_col);
    k93_terminal_mark_all_dirty(term);
}

void k93_terminal_set_palette_color(K93TerminalCore *term,
                                    int index,
                                    uint32_t rgba) {
    VTermColor col;
    if (!term || !term->state || index < 0 || index > 255) {
        return;
    }
    k93_unpack_vterm_rgb(rgba, &col);
    vterm_state_set_palette_color(term->state, index, &col);
    k93_terminal_mark_all_dirty(term);
}

size_t k93_terminal_feed(K93TerminalCore *term, const uint8_t *bytes, size_t len) {
    size_t consumed;
    if (!term || !term->vt || !bytes || len == 0) {
        return 0;
    }
    consumed = vterm_input_write(term->vt, (const char *)bytes, len);
    vterm_screen_flush_damage(term->screen);
    return consumed;
}

int k93_terminal_rows(const K93TerminalCore *term) {
    return term ? term->rows : 0;
}

int k93_terminal_cols(const K93TerminalCore *term) {
    return term ? term->cols : 0;
}

int k93_terminal_scrollback_count(const K93TerminalCore *term) {
    return term ? term->sb_count : 0;
}

int k93_terminal_scrollback_capacity(const K93TerminalCore *term) {
    return term ? term->sb_cap : 0;
}

void k93_terminal_set_scroll_offset(K93TerminalCore *term, int lines_up) {
    int clamped;
    if (!term) {
        return;
    }
    if (term->alt_screen || lines_up <= 0) {
        clamped = 0;
    } else if (lines_up > term->sb_count) {
        clamped = term->sb_count;
    } else {
        clamped = lines_up;
    }
    if (clamped != term->scroll_offset) {
        term->scroll_offset = clamped;
        k93_terminal_mark_all_dirty(term);
    }
}

int k93_terminal_scroll_offset(const K93TerminalCore *term) {
    return term ? term->scroll_offset : 0;
}

int k93_terminal_alt_screen_active(const K93TerminalCore *term) {
    return term ? term->alt_screen : 0;
}

const char *k93_terminal_title(const K93TerminalCore *term) {
    return term ? term->title : "";
}

int k93_terminal_get_scrollback_cell(const K93TerminalCore *term,
                                     int lines_above_top,
                                     int col,
                                     K93TerminalCell *out_cell) {
    int idx;
    const K93ScrollbackRow *slot;

    if (!term || !out_cell || col < 0 || col >= term->cols) {
        return -1;
    }
    if (lines_above_top < 1 || lines_above_top > term->sb_count || term->sb_cap <= 0) {
        return -1;
    }

    idx = (term->sb_head + term->sb_cap - lines_above_top) % term->sb_cap;
    slot = &term->sb_rows[idx];
    if (slot->cells && col < slot->cols) {
        *out_cell = slot->cells[col];
    } else {
        out_cell->codepoint = (uint32_t)' ';
        out_cell->fg_rgba = term->default_fg_rgba;
        out_cell->bg_rgba = term->default_bg_rgba;
        out_cell->attrs = 0;
        out_cell->width = 1;
        out_cell->reserved = 0;
    }
    return 0;
}

int k93_terminal_get_cell(const K93TerminalCore *term,
                          int row,
                          int col,
                          K93TerminalCell *out_cell) {
    VTermScreenCell vcell;
    VTermPos pos;

    if (!term || !term->screen || !out_cell) {
        return -1;
    }
    if (row < 0 || row >= term->rows || col < 0 || col >= term->cols) {
        return -1;
    }

    if (term->scroll_offset > 0 && !term->alt_screen) {
        if (row < term->scroll_offset) {
            int lines_above = term->scroll_offset - row;
            return k93_terminal_get_scrollback_cell(term, lines_above, col, out_cell);
        }
        row -= term->scroll_offset;
    }

    pos.row = row;
    pos.col = col;
    memset(&vcell, 0, sizeof(vcell));
    vterm_screen_get_cell(term->screen, pos, &vcell);
    k93_convert_vterm_cell(term, &vcell, out_cell);
    return 0;
}

void k93_terminal_get_cursor(const K93TerminalCore *term,
                             K93TerminalCursor *out_cursor) {
    if (!out_cursor) {
        return;
    }
    if (!term) {
        memset(out_cursor, 0, sizeof(*out_cursor));
        return;
    }
    *out_cursor = term->cursor;
    if (term->scroll_offset > 0) {
        int shifted_row = term->cursor.row + term->scroll_offset;
        if (shifted_row >= term->rows) {
            out_cursor->visible = 0;
        } else {
            out_cursor->row = shifted_row;
        }
    }
}

int k93_terminal_has_dirty_rows(const K93TerminalCore *term) {
    size_t i;
    if (!term) {
        return 0;
    }
    for (i = 0; i < K93_TERM_DIRTY_WORDS; ++i) {
        if (term->dirty_bits[i] != 0) {
            return 1;
        }
    }
    return 0;
}

int k93_terminal_is_row_dirty(const K93TerminalCore *term, int row) {
    if (!term || row < 0 || row >= term->rows || row >= K93_TERM_MAX_ROWS) {
        return 0;
    }
    return (term->dirty_bits[row / 64] & (UINT64_C(1) << (row % 64))) != 0 ? 1 : 0;
}

void k93_terminal_mark_all_dirty(K93TerminalCore *term) {
    int r;
    if (!term) {
        return;
    }
    for (r = 0; r < term->rows && r < K93_TERM_MAX_ROWS; ++r) {
        k93_mark_row_dirty_internal(term, r);
    }
}

void k93_terminal_clear_dirty(K93TerminalCore *term) {
    if (!term) {
        return;
    }
    memset(term->dirty_bits, 0, sizeof(term->dirty_bits));
}

static VTermModifier k93_map_mods(uint8_t mods) {
    VTermModifier vm = VTERM_MOD_NONE;
    if (mods & K93_TERM_MOD_SHIFT) vm = (VTermModifier)(vm | VTERM_MOD_SHIFT);
    if (mods & K93_TERM_MOD_ALT)   vm = (VTermModifier)(vm | VTERM_MOD_ALT);
    if (mods & K93_TERM_MOD_CTRL)  vm = (VTermModifier)(vm | VTERM_MOD_CTRL);
    return vm;
}

static VTermKey k93_map_key(K93TerminalKey key) {
    switch (key) {
        case K93_TERM_KEY_ENTER:     return VTERM_KEY_ENTER;
        case K93_TERM_KEY_TAB:       return VTERM_KEY_TAB;
        case K93_TERM_KEY_BACKSPACE: return VTERM_KEY_BACKSPACE;
        case K93_TERM_KEY_ESCAPE:    return VTERM_KEY_ESCAPE;
        case K93_TERM_KEY_UP:        return VTERM_KEY_UP;
        case K93_TERM_KEY_DOWN:      return VTERM_KEY_DOWN;
        case K93_TERM_KEY_LEFT:      return VTERM_KEY_LEFT;
        case K93_TERM_KEY_RIGHT:     return VTERM_KEY_RIGHT;
        case K93_TERM_KEY_HOME:      return VTERM_KEY_HOME;
        case K93_TERM_KEY_END:       return VTERM_KEY_END;
        case K93_TERM_KEY_PAGE_UP:   return VTERM_KEY_PAGEUP;
        case K93_TERM_KEY_PAGE_DOWN: return VTERM_KEY_PAGEDOWN;
        case K93_TERM_KEY_INSERT:    return VTERM_KEY_INS;
        case K93_TERM_KEY_DELETE:    return VTERM_KEY_DEL;
        case K93_TERM_KEY_F1:        return (VTermKey)VTERM_KEY_FUNCTION(1);
        case K93_TERM_KEY_F2:        return (VTermKey)VTERM_KEY_FUNCTION(2);
        case K93_TERM_KEY_F3:        return (VTermKey)VTERM_KEY_FUNCTION(3);
        case K93_TERM_KEY_F4:        return (VTermKey)VTERM_KEY_FUNCTION(4);
        case K93_TERM_KEY_F5:        return (VTermKey)VTERM_KEY_FUNCTION(5);
        case K93_TERM_KEY_F6:        return (VTermKey)VTERM_KEY_FUNCTION(6);
        case K93_TERM_KEY_F7:        return (VTermKey)VTERM_KEY_FUNCTION(7);
        case K93_TERM_KEY_F8:        return (VTermKey)VTERM_KEY_FUNCTION(8);
        case K93_TERM_KEY_F9:        return (VTermKey)VTERM_KEY_FUNCTION(9);
        case K93_TERM_KEY_F10:       return (VTermKey)VTERM_KEY_FUNCTION(10);
        case K93_TERM_KEY_F11:       return (VTermKey)VTERM_KEY_FUNCTION(11);
        case K93_TERM_KEY_F12:       return (VTermKey)VTERM_KEY_FUNCTION(12);
        default:                     return VTERM_KEY_NONE;
    }
}

size_t k93_terminal_encode_ctrl_char(char ch, uint8_t *out, size_t out_cap) {
    uint8_t byte;
    if (!out || out_cap < 1u) {
        return 0;
    }
    if (ch >= 'a' && ch <= 'z') {
        byte = (uint8_t)(ch - 'a' + 1);
    } else if (ch >= '@' && ch <= '_') {
        byte = (uint8_t)(ch - '@');
    } else if (ch == ' ') {
        byte = 0x00u;
    } else if (ch == '?') {
        byte = 0x7Fu;
    } else {
        return 0;
    }
    out[0] = byte;
    return 1u;
}

size_t k93_terminal_encode_utf8(K93TerminalCore *term,
                                uint32_t codepoint,
                                uint8_t mods,
                                uint8_t *out,
                                size_t out_cap) {
    if (!out || out_cap == 0) {
        return 0;
    }
    if (term && term->vt) {
        size_t written;
        term->capturing = 1;
        term->capture_buf = out;
        term->capture_cap = out_cap;
        term->capture_len = 0;
        vterm_keyboard_unichar(term->vt, codepoint, k93_map_mods(mods));
        written = term->capture_len;
        term->capturing = 0;
        term->capture_buf = NULL;
        term->capture_cap = 0;
        term->capture_len = 0;
        return written;
    }

    /* Standalone UTF-8 fallback when term == NULL */
    if (codepoint >= 0xD800u && codepoint <= 0xDFFFu) {
        return 0;
    }
    size_t pos = 0;
    if ((mods & K93_TERM_MOD_ALT) && pos < out_cap) {
        out[pos++] = 0x1Bu;
    }
    if ((mods & K93_TERM_MOD_CTRL) && codepoint < 128u) {
        size_t n = k93_terminal_encode_ctrl_char((char)codepoint,
                                                 out + pos,
                                                 out_cap - pos);
        if (n == 0u) return 0u;
        return pos + n;
    }
    if (codepoint <= 0x7Fu) {
        if (pos + 1u > out_cap) return 0;
        out[pos++] = (uint8_t)codepoint;
    } else if (codepoint <= 0x7FFu) {
        if (pos + 2u > out_cap) return 0;
        out[pos++] = (uint8_t)(0xC0u | (codepoint >> 6));
        out[pos++] = (uint8_t)(0x80u | (codepoint & 0x3Fu));
    } else if (codepoint <= 0xFFFFu) {
        if (pos + 3u > out_cap) return 0;
        out[pos++] = (uint8_t)(0xE0u | (codepoint >> 12));
        out[pos++] = (uint8_t)(0x80u | ((codepoint >> 6) & 0x3Fu));
        out[pos++] = (uint8_t)(0x80u | (codepoint & 0x3Fu));
    } else if (codepoint <= 0x10FFFFu) {
        if (pos + 4u > out_cap) return 0;
        out[pos++] = (uint8_t)(0xF0u | (codepoint >> 18));
        out[pos++] = (uint8_t)(0x80u | ((codepoint >> 12) & 0x3Fu));
        out[pos++] = (uint8_t)(0x80u | ((codepoint >> 6) & 0x3Fu));
        out[pos++] = (uint8_t)(0x80u | (codepoint & 0x3Fu));
    } else {
        return 0;
    }
    return pos;
}

size_t k93_terminal_encode_key(K93TerminalCore *term,
                               K93TerminalKey key,
                               uint8_t mods,
                               uint8_t *out,
                               size_t out_cap) {
    VTermKey vkey;
    if (!out || out_cap == 0 || key == K93_TERM_KEY_NONE) {
        return 0;
    }
    vkey = k93_map_key(key);
    if (vkey == VTERM_KEY_NONE) {
        return 0;
    }

    if (term && term->vt) {
        size_t written;
        term->capturing = 1;
        term->capture_buf = out;
        term->capture_cap = out_cap;
        term->capture_len = 0;
        vterm_keyboard_key(term->vt, vkey, k93_map_mods(mods));
        written = term->capture_len;
        term->capturing = 0;
        term->capture_buf = NULL;
        term->capture_cap = 0;
        term->capture_len = 0;
        return written;
    }

    /* Standalone ANSI/VT220 fallback when term == NULL */
    const char *seq = NULL;
    switch (key) {
        case K93_TERM_KEY_ENTER:     seq = "\r"; break;
        case K93_TERM_KEY_TAB:       seq = "\t"; break;
        case K93_TERM_KEY_BACKSPACE: seq = "\x7f"; break;
        case K93_TERM_KEY_ESCAPE:    seq = "\x1b"; break;
        case K93_TERM_KEY_UP:        seq = "\x1b[A"; break;
        case K93_TERM_KEY_DOWN:      seq = "\x1b[B"; break;
        case K93_TERM_KEY_RIGHT:     seq = "\x1b[C"; break;
        case K93_TERM_KEY_LEFT:      seq = "\x1b[D"; break;
        case K93_TERM_KEY_HOME:      seq = "\x1b[H"; break;
        case K93_TERM_KEY_END:       seq = "\x1b[F"; break;
        case K93_TERM_KEY_INSERT:    seq = "\x1b[2~"; break;
        case K93_TERM_KEY_DELETE:    seq = "\x1b[3~"; break;
        case K93_TERM_KEY_PAGE_UP:   seq = "\x1b[5~"; break;
        case K93_TERM_KEY_PAGE_DOWN: seq = "\x1b[6~"; break;
        default: break;
    }
    if (!seq) {
        return 0;
    }
    {
        size_t slen = strlen(seq);
        if (slen > out_cap) {
            return 0;
        }
        memcpy(out, seq, slen);
        return slen;
    }
}

size_t k93_terminal_encode_mouse(const K93TerminalCore *term,
                                 int row,
                                 int col,
                                 int button,
                                 K93TerminalMouseAction action,
                                 uint8_t mods,
                                 uint8_t *out,
                                 size_t out_cap) {
    int cb = 0;
    char suffix = 'M';
    int n;

    (void)term;
    if (!out || out_cap < 10u || row < 0 || col < 0) {
        return 0;
    }

    switch (action) {
        case K93_TERM_MOUSE_PRESS:
            cb = (button >= 0 && button <= 2) ? button : 0;
            suffix = 'M';
            break;
        case K93_TERM_MOUSE_RELEASE:
            cb = (button >= 0 && button <= 2) ? button : 0;
            suffix = 'm';
            break;
        case K93_TERM_MOUSE_MOVE:
            cb = ((button >= 0 && button <= 2) ? button : 3) + 32;
            suffix = 'M';
            break;
        case K93_TERM_MOUSE_WHEEL_UP:
            cb = 64;
            suffix = 'M';
            break;
        case K93_TERM_MOUSE_WHEEL_DOWN:
            cb = 65;
            suffix = 'M';
            break;
        default:
            return 0;
    }

    if (mods & K93_TERM_MOD_SHIFT) cb |= 4;
    if (mods & K93_TERM_MOD_ALT)   cb |= 8;
    if (mods & K93_TERM_MOD_CTRL)  cb |= 16;

    /* xterm SGR 1006 CSI mouse encoding (1-based col;row) */
    n = snprintf((char *)out, out_cap, "\x1b[<%d;%d;%d%c",
                 cb, col + 1, row + 1, suffix);
    if (n <= 0 || (size_t)n >= out_cap) {
        return 0;
    }
    return (size_t)n;
}
