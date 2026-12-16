#include "ui/K93MarkdownRenderer.h"
#include "md4c.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define K93_MD_DEFAULT_MAX_BLOCKS     4096u
#define K93_MD_DEFAULT_MAX_SPANS      32768u
#define K93_MD_DEFAULT_MAX_TEXT_BYTES (2u * 1024u * 1024u)
#define K93_MD_MAX_LIST_DEPTH         16
#define K93_MD_MAX_HREF_DEPTH         8

typedef struct {
    uint8_t  ordered;
    uint16_t next_index;
} K93MDListFrame;

typedef struct {
    uint32_t offset;
    uint32_t len;
} K93MDHrefFrame;

typedef struct {
    int32_t  block_idx;
    int      quote_depth;
} K93MDListItemFrame;

typedef struct {
    K93MDDocument     *doc;
    K93MDParseOptions  opts;

    /* Current active block index (-1 if none) */
    int32_t            cur_block;
    int32_t            cur_table_block;

    /* Nesting state */
    K93MDListFrame     list_stack[K93_MD_MAX_LIST_DEPTH];
    K93MDListFrame     overflow_list_frame;
    int                list_depth;
    K93MDListItemFrame list_item_stack[K93_MD_MAX_LIST_DEPTH];
    int                list_item_depth;
    int                quote_depth;

    /* Table state */
    int                in_table;
    int                in_thead;
    int                in_cell;
    int                cell_had_span;
    uint16_t           cur_row;
    uint16_t           cur_col;
    uint8_t            cur_align;

    /* Code block scratch accumulator */
    int                in_code_block;
    char              *code_buf;
    size_t             code_len;
    size_t             code_cap;

    /* Inline span style stack */
    int                bold_depth;
    int                italic_depth;
    int                code_depth;
    int                strike_depth;
    K93MDHrefFrame     href_stack[K93_MD_MAX_HREF_DEPTH];
    int                href_depth;

    int                oom;
} K93MDParseCtx;

K93MDParseOptions k93_md_default_options(void) {
    K93MDParseOptions o;
    o.max_blocks = K93_MD_DEFAULT_MAX_BLOCKS;
    o.max_spans = K93_MD_DEFAULT_MAX_SPANS;
    o.max_text_bytes = K93_MD_DEFAULT_MAX_TEXT_BYTES;
    o.parse_thinking_blocks = 1;
    return o;
}

void k93_md_document_free(K93MDDocument *doc) {
    if (!doc) return;
    free(doc->blocks);
    free(doc->spans);
    free(doc->text_buf);
    memset(doc, 0, sizeof(*doc));
}

static int k93_md_ensure_text_cap(K93MDParseCtx *ctx, size_t extra) {
    K93MDDocument *doc = ctx->doc;
    if (extra > ctx->opts.max_text_bytes ||
        doc->text_len > ctx->opts.max_text_bytes - extra) {
        doc->truncated = 1;
        return 0;
    }
    size_t needed = doc->text_len + extra;
    if (needed > UINT32_MAX - 16u) {
        doc->truncated = 1;
        return 0;
    }
    if (needed <= doc->text_cap) {
        return 1;
    }
    size_t new_cap = (doc->text_cap > 0) ? doc->text_cap : 256u;
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2u) {
            new_cap = needed;
            break;
        }
        new_cap *= 2u;
    }
    if (ctx->opts.max_text_bytes <= SIZE_MAX - 16u &&
        new_cap > ctx->opts.max_text_bytes + 16u) {
        new_cap = needed;
    }
    char *grown = (char *)realloc(doc->text_buf, new_cap);
    if (!grown) {
        ctx->oom = 1;
        return 0;
    }
    doc->text_buf = grown;
    doc->text_cap = new_cap;
    return 1;
}

/* Stores data[0..len) followed by NUL terminator into the arena. */
static int k93_md_arena_store(K93MDParseCtx *ctx,
                              const char *data,
                              size_t len,
                              uint32_t *out_offset,
                              uint32_t *out_len) {
    if (out_offset) *out_offset = 0;
    if (out_len) *out_len = 0;
    if (!data || len == 0) {
        return 1;
    }
    if (!k93_md_ensure_text_cap(ctx, len + 1u)) {
        return 0;
    }
    K93MDDocument *doc = ctx->doc;
    uint32_t off = (uint32_t)doc->text_len;
    memcpy(doc->text_buf + off, data, len);
    doc->text_buf[off + len] = '\0';
    doc->text_len = off + len + 1u;
    if (out_offset) *out_offset = off;
    if (out_len) *out_len = (uint32_t)len;
    return 1;
}

static int32_t k93_md_push_block(K93MDParseCtx *ctx, K93MDBlockType type) {
    K93MDDocument *doc = ctx->doc;
    if (doc->block_count >= ctx->opts.max_blocks ||
        doc->block_count >= (size_t)INT32_MAX - 1u) {
        doc->truncated = 1;
        return -1;
    }
    if (doc->block_count >= doc->block_cap) {
        size_t new_cap = (doc->block_cap > 0) ? doc->block_cap * 2u : 32u;
        if (new_cap > ctx->opts.max_blocks) {
            new_cap = ctx->opts.max_blocks;
        }
        if (new_cap > SIZE_MAX / sizeof(K93MDBlock)) {
            ctx->oom = 1;
            return -1;
        }
        K93MDBlock *grown = (K93MDBlock *)realloc(doc->blocks, new_cap * sizeof(K93MDBlock));
        if (!grown) {
            ctx->oom = 1;
            return -1;
        }
        doc->blocks = grown;
        doc->block_cap = new_cap;
    }
    int32_t idx = (int32_t)doc->block_count;
    K93MDBlock *b = &doc->blocks[idx];
    memset(b, 0, sizeof(*b));
    b->type = type;
    b->first_span = (uint32_t)doc->span_count;
    b->span_count = 0;
    doc->block_count++;
    return idx;
}

static int k93_md_push_span(K93MDParseCtx *ctx,
                            const char *text,
                            size_t len,
                            uint16_t style_flags) {
    K93MDDocument *doc = ctx->doc;
    int32_t bidx = ctx->in_table ? ctx->cur_table_block : ctx->cur_block;
    if (bidx < 0 || (size_t)bidx >= doc->block_count) {
        return 1;
    }

    uint32_t href_off = 0;
    uint32_t href_len = 0;
    if (ctx->href_depth > 0) {
        int hidx = ctx->href_depth - 1;
        if (hidx >= K93_MD_MAX_HREF_DEPTH) hidx = K93_MD_MAX_HREF_DEPTH - 1;
        style_flags |= K93_MD_SPAN_LINK;
        href_off = ctx->href_stack[hidx].offset;
        href_len = ctx->href_stack[hidx].len;
    }

    K93MDBlock *blk = &doc->blocks[bidx];
    if (blk->span_count > 0 &&
        (size_t)blk->first_span + (size_t)blk->span_count != doc->span_count) {
        return 1;
    }
    uint16_t row_i = ctx->in_table ? ctx->cur_row : 0;
    uint16_t col_i = ctx->in_table ? ctx->cur_col : 0;
    uint8_t  align = ctx->in_table ? ctx->cur_align : (uint8_t)K93_MD_ALIGN_DEFAULT;
    uint8_t  is_hdr = (ctx->in_table && ctx->in_thead) ? 1u : 0u;

    /* Coalesce contiguous text spans in the same block with identical style & cell */
    if (blk->span_count > 0 &&
        len > 0 &&
        (style_flags & (K93_MD_SPAN_SOFT_BREAK | K93_MD_SPAN_HARD_BREAK)) == 0) {
        K93MDSpan *prev = &doc->spans[blk->first_span + blk->span_count - 1u];
        if (prev->style_flags == style_flags &&
            prev->href_offset == href_off &&
            prev->href_len == href_len &&
            prev->row_index == row_i &&
            prev->col_index == col_i &&
            prev->align == align &&
            prev->is_header == is_hdr &&
            (size_t)prev->text_offset + (size_t)prev->text_len + 1u == doc->text_len) {
            if (!k93_md_ensure_text_cap(ctx, len)) {
                return 0;
            }
            /* Overwrite previous NUL terminator and re-terminate */
            size_t write_pos = doc->text_len - 1u;
            memcpy(doc->text_buf + write_pos, text, len);
            doc->text_buf[write_pos + len] = '\0';
            doc->text_len = write_pos + len + 1u;
            prev->text_len += (uint32_t)len;
            if (ctx->in_cell) ctx->cell_had_span = 1;
            return 1;
        }
    }

    if (doc->span_count >= ctx->opts.max_spans ||
        doc->span_count >= (size_t)UINT32_MAX - 1u) {
        doc->truncated = 1;
        return 0;
    }
    if (doc->span_count >= doc->span_cap) {
        size_t new_cap = (doc->span_cap > 0) ? doc->span_cap * 2u : 64u;
        if (new_cap > ctx->opts.max_spans) {
            new_cap = ctx->opts.max_spans;
        }
        if (new_cap > SIZE_MAX / sizeof(K93MDSpan)) {
            ctx->oom = 1;
            return 0;
        }
        K93MDSpan *grown = (K93MDSpan *)realloc(doc->spans, new_cap * sizeof(K93MDSpan));
        if (!grown) {
            ctx->oom = 1;
            return 0;
        }
        doc->spans = grown;
        doc->span_cap = new_cap;
    }

    uint32_t t_off = 0;
    uint32_t t_len = 0;
    if (len > 0) {
        if (!k93_md_arena_store(ctx, text, len, &t_off, &t_len)) {
            return 0;
        }
    }

    K93MDSpan *s = &doc->spans[doc->span_count];
    s->text_offset = t_off;
    s->text_len = t_len;
    s->href_offset = href_off;
    s->href_len = href_len;
    s->style_flags = style_flags;
    s->row_index = row_i;
    s->col_index = col_i;
    s->align = align;
    s->is_header = is_hdr;
    doc->span_count++;

    if (blk->span_count == 0) {
        blk->first_span = (uint32_t)(doc->span_count - 1u);
    }
    blk->span_count++;
    if (ctx->in_cell) ctx->cell_had_span = 1;
    return 1;
}

static uint16_t k93_md_current_style_flags(const K93MDParseCtx *ctx) {
    uint16_t f = K93_MD_SPAN_PLAIN;
    if (ctx->bold_depth > 0)   f |= K93_MD_SPAN_BOLD;
    if (ctx->italic_depth > 0) f |= K93_MD_SPAN_ITALIC;
    if (ctx->code_depth > 0)   f |= K93_MD_SPAN_CODE;
    if (ctx->strike_depth > 0) f |= K93_MD_SPAN_STRIKETHROUGH;
    return f;
}

static int k93_md_code_append(K93MDParseCtx *ctx, const char *data, size_t len) {
    if (!data || len == 0) return 1;
    if (len > ctx->opts.max_text_bytes ||
        ctx->code_len > ctx->opts.max_text_bytes - len) {
        ctx->doc->truncated = 1;
        return 0;
    }
    size_t needed = ctx->code_len + len;
    if (needed > ctx->code_cap) {
        size_t new_cap = (ctx->code_cap > 0) ? ctx->code_cap : 256u;
        while (new_cap < needed) {
            if (new_cap > SIZE_MAX / 2u) {
                new_cap = needed;
                break;
            }
            new_cap *= 2u;
        }
        char *grown = (char *)realloc(ctx->code_buf, new_cap);
        if (!grown) {
            ctx->oom = 1;
            return 0;
        }
        ctx->code_buf = grown;
        ctx->code_cap = new_cap;
    }
    memcpy(ctx->code_buf + ctx->code_len, data, len);
    ctx->code_len += len;
    return 1;
}

static int k93_md_enter_block_cb(MD_BLOCKTYPE type, void *detail, void *userdata) {
    K93MDParseCtx *ctx = (K93MDParseCtx *)userdata;
    if (ctx->oom) return -1;

    switch (type) {
        case MD_BLOCK_DOC:
            break;

        case MD_BLOCK_QUOTE:
            ctx->quote_depth++;
            break;

        case MD_BLOCK_UL:
            if (ctx->list_depth < K93_MD_MAX_LIST_DEPTH) {
                ctx->list_stack[ctx->list_depth].ordered = 0;
                ctx->list_stack[ctx->list_depth].next_index = 1;
            } else {
                ctx->overflow_list_frame.ordered = 0;
                ctx->overflow_list_frame.next_index = 1;
            }
            ctx->list_depth++;
            break;

        case MD_BLOCK_OL: {
            const MD_BLOCK_OL_DETAIL *d = (const MD_BLOCK_OL_DETAIL *)detail;
            unsigned start = (d && d->start <= 65535u) ? d->start : 1u;
            if (ctx->list_depth < K93_MD_MAX_LIST_DEPTH) {
                ctx->list_stack[ctx->list_depth].ordered = 1;
                ctx->list_stack[ctx->list_depth].next_index = (uint16_t)start;
            } else {
                ctx->overflow_list_frame.ordered = 1;
                ctx->overflow_list_frame.next_index = (uint16_t)start;
            }
            ctx->list_depth++;
            break;
        }

        case MD_BLOCK_LI: {
            const MD_BLOCK_LI_DETAIL *d = (const MD_BLOCK_LI_DETAIL *)detail;
            int32_t idx = k93_md_push_block(ctx, K93_MD_BLOCK_LIST_ITEM);
            ctx->cur_block = idx;
            if (ctx->list_item_depth < K93_MD_MAX_LIST_DEPTH) {
                ctx->list_item_stack[ctx->list_item_depth].block_idx = idx;
                ctx->list_item_stack[ctx->list_item_depth].quote_depth = ctx->quote_depth;
            }
            ctx->list_item_depth++;
            if (idx >= 0) {
                K93MDBlock *b = &ctx->doc->blocks[idx];
                if (ctx->list_depth > 0) {
                    K93MDListFrame *lf = (ctx->list_depth <= K93_MD_MAX_LIST_DEPTH)
                        ? &ctx->list_stack[ctx->list_depth - 1]
                        : &ctx->overflow_list_frame;
                    b->list_ordered = lf->ordered;
                    b->list_index = lf->next_index;
                    if (lf->next_index < 65535u) {
                        lf->next_index++;
                    }
                    b->list_depth = (uint8_t)((ctx->list_depth - 1) > 255 ? 255 : (ctx->list_depth - 1));
                }
                b->quote_depth = (uint8_t)(ctx->quote_depth > 255 ? 255 : ctx->quote_depth);
                if (d && d->is_task) {
                    b->is_task = 1;
                    b->task_checked = (d->task_mark == 'x' || d->task_mark == 'X') ? 1u : 0u;
                }
            }
            break;
        }

        case MD_BLOCK_H: {
            const MD_BLOCK_H_DETAIL *d = (const MD_BLOCK_H_DETAIL *)detail;
            int32_t idx = k93_md_push_block(ctx, K93_MD_BLOCK_HEADING);
            ctx->cur_block = idx;
            if (idx >= 0) {
                unsigned lvl = d ? d->level : 1u;
                if (lvl < 1u) lvl = 1u;
                if (lvl > 6u) lvl = 6u;
                ctx->doc->blocks[idx].heading_level = (uint8_t)lvl;
                ctx->doc->blocks[idx].quote_depth = (uint8_t)(ctx->quote_depth > 255 ? 255 : ctx->quote_depth);
            }
            break;
        }

        case MD_BLOCK_P: {
            /* Loose list items emit MD_BLOCK_P inside MD_BLOCK_LI; reuse only when quote depth matches and contiguous */
            if (ctx->list_item_depth > 0 && ctx->list_item_depth <= K93_MD_MAX_LIST_DEPTH) {
                K93MDListItemFrame *lif = &ctx->list_item_stack[ctx->list_item_depth - 1];
                if (lif->block_idx >= 0 &&
                    (size_t)lif->block_idx < ctx->doc->block_count &&
                    ctx->cur_block == lif->block_idx &&
                    ctx->quote_depth == lif->quote_depth) {
                    K93MDBlock *li = &ctx->doc->blocks[lif->block_idx];
                    if (li->span_count == 0) {
                        break;
                    }
                    if ((size_t)li->first_span + (size_t)li->span_count == ctx->doc->span_count) {
                        (void)k93_md_push_span(ctx, "\n", 1u, K93_MD_SPAN_HARD_BREAK);
                        break;
                    }
                }
            }
            K93MDBlockType btype = (ctx->quote_depth > 0) ? K93_MD_BLOCK_QUOTE : K93_MD_BLOCK_PARAGRAPH;
            int32_t idx = k93_md_push_block(ctx, btype);
            ctx->cur_block = idx;
            if (idx >= 0) {
                ctx->doc->blocks[idx].quote_depth = (uint8_t)(ctx->quote_depth > 255 ? 255 : ctx->quote_depth);
            }
            break;
        }

        case MD_BLOCK_CODE: {
            const MD_BLOCK_CODE_DETAIL *d = (const MD_BLOCK_CODE_DETAIL *)detail;
            int32_t idx = k93_md_push_block(ctx, K93_MD_BLOCK_CODE);
            ctx->cur_block = idx;
            ctx->in_code_block = 1;
            ctx->code_len = 0;
            if (idx >= 0) {
                ctx->doc->blocks[idx].quote_depth = (uint8_t)(ctx->quote_depth > 255 ? 255 : ctx->quote_depth);
                if (d && d->lang.text && d->lang.size > 0) {
                    uint32_t loff = 0, llen = 0;
                    if (k93_md_arena_store(ctx, d->lang.text, (size_t)d->lang.size, &loff, &llen)) {
                        ctx->doc->blocks[idx].lang_offset = loff;
                        ctx->doc->blocks[idx].lang_len = llen;
                    }
                }
            }
            break;
        }

        case MD_BLOCK_HR:
            (void)k93_md_push_block(ctx, K93_MD_BLOCK_THEMATIC_BREAK);
            ctx->cur_block = -1;
            break;

        case MD_BLOCK_TABLE: {
            const MD_BLOCK_TABLE_DETAIL *d = (const MD_BLOCK_TABLE_DETAIL *)detail;
            int32_t idx = k93_md_push_block(ctx, K93_MD_BLOCK_TABLE);
            ctx->cur_table_block = idx;
            ctx->cur_block = idx;
            ctx->in_table = 1;
            ctx->in_thead = 0;
            ctx->cur_row = 0;
            ctx->cur_col = 0;
            if (idx >= 0 && d) {
                ctx->doc->blocks[idx].table_cols = (uint16_t)(d->col_count > 256u ? 256u : d->col_count);
            }
            break;
        }

        case MD_BLOCK_THEAD:
            ctx->in_thead = 1;
            break;

        case MD_BLOCK_TBODY:
            ctx->in_thead = 0;
            break;

        case MD_BLOCK_TR:
            ctx->cur_col = 0;
            if (ctx->cur_table_block >= 0 && (size_t)ctx->cur_table_block < ctx->doc->block_count) {
                K93MDBlock *tb = &ctx->doc->blocks[ctx->cur_table_block];
                ctx->cur_row = tb->table_rows;
                if (tb->table_rows < 65535u) {
                    tb->table_rows++;
                }
            }
            break;

        case MD_BLOCK_TH:
        case MD_BLOCK_TD: {
            const MD_BLOCK_TD_DETAIL *d = (const MD_BLOCK_TD_DETAIL *)detail;
            ctx->in_cell = 1;
            ctx->cell_had_span = 0;
            ctx->cur_align = (uint8_t)K93_MD_ALIGN_DEFAULT;
            if (d) {
                switch (d->align) {
                    case MD_ALIGN_LEFT:   ctx->cur_align = (uint8_t)K93_MD_ALIGN_LEFT; break;
                    case MD_ALIGN_CENTER: ctx->cur_align = (uint8_t)K93_MD_ALIGN_CENTER; break;
                    case MD_ALIGN_RIGHT:  ctx->cur_align = (uint8_t)K93_MD_ALIGN_RIGHT; break;
                    default:              ctx->cur_align = (uint8_t)K93_MD_ALIGN_DEFAULT; break;
                }
            }
            break;
        }

        default:
            break;
    }

    return ctx->oom ? -1 : 0;
}

static int k93_md_leave_block_cb(MD_BLOCKTYPE type, void *detail, void *userdata) {
    (void)detail;
    K93MDParseCtx *ctx = (K93MDParseCtx *)userdata;
    if (ctx->oom) return -1;

    switch (type) {
        case MD_BLOCK_QUOTE:
            if (ctx->quote_depth > 0) ctx->quote_depth--;
            break;

        case MD_BLOCK_UL:
        case MD_BLOCK_OL:
            if (ctx->list_depth > 0) ctx->list_depth--;
            break;

        case MD_BLOCK_LI:
            if (ctx->list_item_depth > 0) ctx->list_item_depth--;
            ctx->cur_block = -1;
            break;

        case MD_BLOCK_H:
            ctx->cur_block = -1;
            break;

        case MD_BLOCK_P: {
            int keep_li = 0;
            if (ctx->list_item_depth > 0 && ctx->list_item_depth <= K93_MD_MAX_LIST_DEPTH) {
                K93MDListItemFrame *lif = &ctx->list_item_stack[ctx->list_item_depth - 1];
                if (ctx->cur_block == lif->block_idx && ctx->quote_depth == lif->quote_depth) {
                    keep_li = 1;
                }
            }
            if (!keep_li) {
                ctx->cur_block = -1;
            }
            break;
        }

        case MD_BLOCK_CODE:
            if (ctx->cur_block >= 0 && (size_t)ctx->cur_block < ctx->doc->block_count) {
                /* Trim one trailing newline added by md4c for cleaner display */
                size_t clen = ctx->code_len;
                if (clen > 0 && ctx->code_buf[clen - 1u] == '\n') {
                    clen--;
                }
                uint32_t toff = 0, tlen = 0;
                if (clen > 0 && k93_md_arena_store(ctx, ctx->code_buf, clen, &toff, &tlen)) {
                    ctx->doc->blocks[ctx->cur_block].text_offset = toff;
                    ctx->doc->blocks[ctx->cur_block].text_len = tlen;
                }
            }
            ctx->in_code_block = 0;
            ctx->code_len = 0;
            ctx->cur_block = -1;
            break;

        case MD_BLOCK_TABLE:
            ctx->in_table = 0;
            ctx->in_thead = 0;
            ctx->cur_table_block = -1;
            ctx->cur_block = -1;
            break;

        case MD_BLOCK_TH:
        case MD_BLOCK_TD:
            if (!ctx->cell_had_span) {
                (void)k93_md_push_span(ctx, "", 0u, K93_MD_SPAN_PLAIN);
            }
            ctx->in_cell = 0;
            if (ctx->cur_col < 65535u) {
                ctx->cur_col++;
            }
            break;

        default:
            break;
    }

    return ctx->oom ? -1 : 0;
}

static int k93_md_enter_span_cb(MD_SPANTYPE type, void *detail, void *userdata) {
    K93MDParseCtx *ctx = (K93MDParseCtx *)userdata;
    if (ctx->oom) return -1;

    switch (type) {
        case MD_SPAN_STRONG:
            ctx->bold_depth++;
            break;
        case MD_SPAN_EM:
            ctx->italic_depth++;
            break;
        case MD_SPAN_CODE:
            ctx->code_depth++;
            break;
        case MD_SPAN_DEL:
            ctx->strike_depth++;
            break;
        case MD_SPAN_A: {
            const MD_SPAN_A_DETAIL *d = (const MD_SPAN_A_DETAIL *)detail;
            uint32_t hoff = 0, hlen = 0;
            if (d && d->href.text && d->href.size > 0) {
                (void)k93_md_arena_store(ctx, d->href.text, (size_t)d->href.size, &hoff, &hlen);
            }
            if (ctx->href_depth < K93_MD_MAX_HREF_DEPTH) {
                ctx->href_stack[ctx->href_depth].offset = hoff;
                ctx->href_stack[ctx->href_depth].len = hlen;
            }
            ctx->href_depth++;
            break;
        }
        default:
            break;
    }
    return ctx->oom ? -1 : 0;
}

static int k93_md_leave_span_cb(MD_SPANTYPE type, void *detail, void *userdata) {
    (void)detail;
    K93MDParseCtx *ctx = (K93MDParseCtx *)userdata;
    if (ctx->oom) return -1;

    switch (type) {
        case MD_SPAN_STRONG:
            if (ctx->bold_depth > 0) ctx->bold_depth--;
            break;
        case MD_SPAN_EM:
            if (ctx->italic_depth > 0) ctx->italic_depth--;
            break;
        case MD_SPAN_CODE:
            if (ctx->code_depth > 0) ctx->code_depth--;
            break;
        case MD_SPAN_DEL:
            if (ctx->strike_depth > 0) ctx->strike_depth--;
            break;
        case MD_SPAN_A:
            if (ctx->href_depth > 0) ctx->href_depth--;
            break;
        default:
            break;
    }
    return 0;
}

static int k93_md_decode_entity(const char *ent, size_t len, char *out, size_t *out_len) {
    if (len == 5 && memcmp(ent, "&amp;", 5) == 0)  { out[0] = '&'; *out_len = 1; return 1; }
    if (len == 4 && memcmp(ent, "&lt;", 4) == 0)   { out[0] = '<'; *out_len = 1; return 1; }
    if (len == 4 && memcmp(ent, "&gt;", 4) == 0)   { out[0] = '>'; *out_len = 1; return 1; }
    if (len == 6 && memcmp(ent, "&quot;", 6) == 0) { out[0] = '"'; *out_len = 1; return 1; }
    if (len == 6 && memcmp(ent, "&apos;", 6) == 0) { out[0] = '\''; *out_len = 1; return 1; }
    if (len == 5 && memcmp(ent, "&#39;", 5) == 0)  { out[0] = '\''; *out_len = 1; return 1; }
    if (len == 6 && memcmp(ent, "&nbsp;", 6) == 0) { out[0] = ' '; *out_len = 1; return 1; }
    return 0;
}

static int k93_md_text_cb(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *userdata) {
    K93MDParseCtx *ctx = (K93MDParseCtx *)userdata;
    if (ctx->oom) return -1;

    if (ctx->in_code_block) {
        (void)k93_md_code_append(ctx, text, (size_t)size);
        return ctx->oom ? -1 : 0;
    }

    if (!ctx->in_table && ctx->cur_block < 0 && size > 0) {
        K93MDBlockType btype = (ctx->quote_depth > 0) ? K93_MD_BLOCK_QUOTE : K93_MD_BLOCK_PARAGRAPH;
        int32_t idx = k93_md_push_block(ctx, btype);
        ctx->cur_block = idx;
        if (idx >= 0) {
            ctx->doc->blocks[idx].quote_depth = (uint8_t)(ctx->quote_depth > 255 ? 255 : ctx->quote_depth);
        }
    }

    uint16_t flags = k93_md_current_style_flags(ctx);

    switch (type) {
        case MD_TEXT_BR:
            (void)k93_md_push_span(ctx, "\n", 1u, (uint16_t)(flags | K93_MD_SPAN_HARD_BREAK));
            break;

        case MD_TEXT_SOFTBR:
            (void)k93_md_push_span(ctx, " ", 1u, (uint16_t)(flags | K93_MD_SPAN_SOFT_BREAK));
            break;

        case MD_TEXT_NULLCHAR: {
            static const char repl[3] = { (char)0xEF, (char)0xBF, (char)0xBD };
            (void)k93_md_push_span(ctx, repl, 3u, flags);
            break;
        }

        case MD_TEXT_ENTITY: {
            char decoded[8];
            size_t dlen = 0;
            if (k93_md_decode_entity(text, (size_t)size, decoded, &dlen)) {
                (void)k93_md_push_span(ctx, decoded, dlen, flags);
            } else {
                (void)k93_md_push_span(ctx, text, (size_t)size, flags);
            }
            break;
        }

        case MD_TEXT_HTML:
            if (size >= 4 && size <= 8 &&
                text[0] == '<' && (text[1] == 'b' || text[1] == 'B') &&
                (text[2] == 'r' || text[2] == 'R') && text[size - 1u] == '>') {
                size_t p = 3u;
                while (p < size - 1u && (text[p] == ' ' || text[p] == '\t')) p++;
                if (p < size - 1u && text[p] == '/') p++;
                while (p < size - 1u && (text[p] == ' ' || text[p] == '\t')) p++;
                if (p == size - 1u) {
                    (void)k93_md_push_span(ctx, "\n", 1u, (uint16_t)(flags | K93_MD_SPAN_HARD_BREAK));
                }
            }
            break;

        case MD_TEXT_NORMAL:
        case MD_TEXT_CODE:
        case MD_TEXT_LATEXMATH:
        default:
            if (size > 0) {
                (void)k93_md_push_span(ctx, text, (size_t)size, flags);
            }
            break;
    }

    return ctx->oom ? -1 : 0;
}

/* Case-insensitive ASCII prefix match */
static int k93_md_strncaseeq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb) return 0;
    }
    return 1;
}

static size_t k93_md_line_end(const char *s, size_t len, size_t pos, size_t *out_next_line) {
    size_t i = pos;
    while (i < len && s[i] != '\n' && s[i] != '\r') {
        i++;
    }
    size_t next = i;
    if (next < len && s[next] == '\r') next++;
    if (next < len && s[next] == '\n') next++;
    if (out_next_line) *out_next_line = next;
    return i;
}

static int k93_md_parse_chunk(K93MDParseCtx *ctx, const char *utf8, size_t len) {
    if (!utf8 || len == 0) return 0;

    /* Skip pure-whitespace chunks */
    size_t ws = 0;
    while (ws < len && (utf8[ws] == ' ' || utf8[ws] == '\t' || utf8[ws] == '\r' || utf8[ws] == '\n')) {
        ws++;
    }
    if (ws == len) return 0;

    MD_PARSER parser;
    memset(&parser, 0, sizeof(parser));
    parser.abi_version = 0;
    parser.flags = MD_FLAG_TABLES |
                   MD_FLAG_STRIKETHROUGH |
                   MD_FLAG_TASKLISTS |
                   MD_FLAG_PERMISSIVEURLAUTOLINKS |
                   MD_FLAG_PERMISSIVEWWWAUTOLINKS |
                   MD_FLAG_PERMISSIVEATXHEADERS;
    parser.enter_block = k93_md_enter_block_cb;
    parser.leave_block = k93_md_leave_block_cb;
    parser.enter_span = k93_md_enter_span_cb;
    parser.leave_span = k93_md_leave_span_cb;
    parser.text = k93_md_text_cb;

    if (len > (size_t)UINT32_MAX) {
        len = (size_t)UINT32_MAX;
        ctx->doc->truncated = 1;
    }
    int rc = md_parse(utf8, (MD_SIZE)len, &parser, ctx);
    if (ctx->oom) return -2;
    return (rc == 0) ? 0 : -3;
}

static void k93_md_emit_thinking_block(K93MDParseCtx *ctx,
                                       const char *title,
                                       size_t title_len,
                                       const char *body,
                                       size_t body_len) {
    /* Trim leading and trailing blank newlines from thinking body */
    while (body_len > 0 && (body[0] == '\n' || body[0] == '\r')) {
        body++;
        body_len--;
    }
    while (body_len > 0 && (body[body_len - 1u] == '\n' || body[body_len - 1u] == '\r' ||
                            body[body_len - 1u] == ' ' || body[body_len - 1u] == '\t')) {
        body_len--;
    }

    int32_t idx = k93_md_push_block(ctx, K93_MD_BLOCK_THINKING);
    if (idx < 0) return;

    const char *lbl = (title && title_len > 0) ? title : "Thinking";
    size_t lbl_len = (title && title_len > 0) ? title_len : 8u;

    uint32_t loff = 0, llen = 0;
    if (k93_md_arena_store(ctx, lbl, lbl_len, &loff, &llen)) {
        ctx->doc->blocks[idx].lang_offset = loff;
        ctx->doc->blocks[idx].lang_len = llen;
    }
    uint32_t toff = 0, tlen = 0;
    if (body_len > 0 && k93_md_arena_store(ctx, body, body_len, &toff, &tlen)) {
        ctx->doc->blocks[idx].text_offset = toff;
        ctx->doc->blocks[idx].text_len = tlen;
    }
}

/* Detects <thinking ...> or <think ...> at line start (ignoring up to 3 leading spaces). */
static int k93_md_match_xml_think_open(const char *line,
                                       size_t line_len,
                                       int *out_is_short_tag,
                                       size_t *out_after_tag) {
    size_t i = 0;
    while (i < line_len && i < 3u && line[i] == ' ') i++;
    if (i >= line_len || line[i] != '<') return 0;

    int is_short = 0;
    size_t tag_end = 0;
    if (line_len - i >= 10u && k93_md_strncaseeq(line + i, "<thinking", 9u)) {
        tag_end = i + 9u;
        is_short = 0;
    } else if (line_len - i >= 7u && k93_md_strncaseeq(line + i, "<think", 6u)) {
        tag_end = i + 6u;
        is_short = 1;
    } else {
        return 0;
    }

    if (tag_end >= line_len) return 0;
    if (line[tag_end] != '>' && line[tag_end] != ' ' && line[tag_end] != '\t' && line[tag_end] != '/') {
        return 0;
    }
    while (tag_end < line_len && line[tag_end] != '>') {
        tag_end++;
    }
    if (tag_end >= line_len || line[tag_end] != '>') return 0;
    /* Ignore self-closing <thinking/> or <think /> so it never swallows the rest of the document */
    size_t prev = tag_end;
    while (prev > i && (line[prev - 1u] == ' ' || line[prev - 1u] == '\t')) {
        prev--;
    }
    if (prev > i && line[prev - 1u] == '/') return 0;
    if (out_is_short_tag) *out_is_short_tag = is_short;
    if (out_after_tag) *out_after_tag = tag_end + 1u;
    return 1;
}

static int k93_md_find_xml_think_close(const char *buf,
                                       size_t len,
                                       size_t start_pos,
                                       int is_short,
                                       size_t *out_close_start,
                                       size_t *out_close_end) {
    const char *needle = is_short ? "</think>" : "</thinking>";
    size_t nlen = is_short ? 8u : 11u;
    if (len < nlen || start_pos > len - nlen) return 0;
    for (size_t i = start_pos; i <= len - nlen; i++) {
        if (buf[i] == '<' && buf[i + 1u] == '/' && k93_md_strncaseeq(buf + i, needle, nlen)) {
            if (out_close_start) *out_close_start = i;
            if (out_close_end) *out_close_end = i + nlen;
            return 1;
        }
    }
    return 0;
}

/* Detects :::thinking [optional title] at line start (ignoring up to 3 spaces). */
static int k93_md_match_colon_think_open(const char *line,
                                         size_t line_len,
                                         const char **out_title,
                                         size_t *out_title_len) {
    size_t i = 0;
    while (i < line_len && i < 3u && line[i] == ' ') i++;
    if (line_len - i < 11u) return 0;
    if (memcmp(line + i, ":::", 3u) != 0) return 0;
    i += 3u;
    while (i < line_len && (line[i] == ' ' || line[i] == '\t')) i++;
    if (line_len - i < 8u || !k93_md_strncaseeq(line + i, "thinking", 8u)) {
        return 0;
    }
    i += 8u;
    if (i < line_len && line[i] != ' ' && line[i] != '\t') {
        return 0;
    }
    while (i < line_len && (line[i] == ' ' || line[i] == '\t')) i++;
    size_t end = line_len;
    while (end > i && (line[end - 1u] == ' ' || line[end - 1u] == '\t')) end--;
    if (out_title) *out_title = line + i;
    if (out_title_len) *out_title_len = end - i;
    return 1;
}

static int k93_md_match_colon_close(const char *line, size_t line_len) {
    size_t i = 0;
    while (i < line_len && i < 3u && line[i] == ' ') i++;
    if (line_len - i < 3u) return 0;
    size_t colons = 0;
    while (i + colons < line_len && line[i + colons] == ':') colons++;
    if (colons < 3u) return 0;
    i += colons;
    while (i < line_len) {
        if (line[i] != ' ' && line[i] != '\t') return 0;
        i++;
    }
    return 1;
}

int k93_md_parse(const char *utf8,
                 size_t len,
                 const K93MDParseOptions *opts,
                 K93MDDocument *out_doc) {
    if (!out_doc) return -1;
    memset(out_doc, 0, sizeof(*out_doc));
    if (!utf8 && len > 0) return -1;

    K93MDParseCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.doc = out_doc;
    ctx.opts = opts ? *opts : k93_md_default_options();
    if (ctx.opts.max_blocks == 0) ctx.opts.max_blocks = K93_MD_DEFAULT_MAX_BLOCKS;
    if (ctx.opts.max_spans == 0) ctx.opts.max_spans = K93_MD_DEFAULT_MAX_SPANS;
    if (ctx.opts.max_text_bytes == 0) ctx.opts.max_text_bytes = K93_MD_DEFAULT_MAX_TEXT_BYTES;
    if (ctx.opts.max_text_bytes > (size_t)UINT32_MAX - 16u) {
        ctx.opts.max_text_bytes = (size_t)UINT32_MAX - 16u;
    }
    ctx.cur_block = -1;
    ctx.cur_table_block = -1;

    if (len == 0) {
        return 0;
    }

    int rc = 0;
    if (!ctx.opts.parse_thinking_blocks) {
        rc = k93_md_parse_chunk(&ctx, utf8, len);
        free(ctx.code_buf);
        if (rc != 0) k93_md_document_free(out_doc);
        return rc;
    }

    /* Scan line-by-line tracking code fences so <thinking> inside ``` code blocks is untouched */
    size_t seg_start = 0;
    size_t pos = 0;
    int in_fence = 0;
    char fence_ch = 0;
    size_t fence_len = 0;

    while (pos < len && rc == 0 && !ctx.oom) {
        size_t next_line = 0;
        size_t line_end = k93_md_line_end(utf8, len, pos, &next_line);
        const char *line = utf8 + pos;
        size_t llen = line_end - pos;

        /* Track fenced code blocks (``` or ~~~) */
        size_t fi = 0;
        while (fi < llen && fi < 3u && line[fi] == ' ') fi++;
        if (fi < llen && (line[fi] == '`' || line[fi] == '~')) {
            char ch = line[fi];
            size_t run = 0;
            while (fi + run < llen && line[fi + run] == ch) run++;
            if (run >= 3u) {
                if (!in_fence) {
                    /* CommonMark: backtick fence info string cannot contain backticks */
                    int valid_open = 1;
                    if (ch == '`') {
                        for (size_t k = fi + run; k < llen; k++) {
                            if (line[k] == '`') {
                                valid_open = 0;
                                break;
                            }
                        }
                    }
                    if (valid_open) {
                        in_fence = 1;
                        fence_ch = ch;
                        fence_len = run;
                        pos = next_line;
                        continue;
                    }
                } else if (ch == fence_ch && run >= fence_len) {
                    /* Closing fence must only have trailing spaces */
                    size_t rest = fi + run;
                    while (rest < llen && (line[rest] == ' ' || line[rest] == '\t')) rest++;
                    if (rest == llen) {
                        in_fence = 0;
                    }
                    pos = next_line;
                    continue;
                }
            }
        }

        if (!in_fence) {
            int is_short = 0;
            size_t after_open = 0;
            if (k93_md_match_xml_think_open(line, llen, &is_short, &after_open)) {
                if (pos > seg_start) {
                    rc = k93_md_parse_chunk(&ctx, utf8 + seg_start, pos - seg_start);
                    if (rc != 0) break;
                }
                size_t body_start = pos + after_open;
                size_t close_start = 0, close_end = 0;
                if (k93_md_find_xml_think_close(utf8, len, body_start, is_short, &close_start, &close_end)) {
                    k93_md_emit_thinking_block(&ctx, NULL, 0u, utf8 + body_start, close_start - body_start);
                    /* Advance past optional line break after closing tag */
                    size_t resume = close_end;
                    if (resume < len && utf8[resume] == '\r') resume++;
                    if (resume < len && utf8[resume] == '\n') resume++;
                    pos = resume;
                    seg_start = resume;
                } else {
                    /* Streaming unclosed thinking block: emit remainder as active thinking block */
                    k93_md_emit_thinking_block(&ctx, NULL, 0u, utf8 + body_start, len - body_start);
                    pos = len;
                    seg_start = len;
                }
                continue;
            }

            const char *ctitle = NULL;
            size_t ctitle_len = 0;
            if (k93_md_match_colon_think_open(line, llen, &ctitle, &ctitle_len)) {
                if (pos > seg_start) {
                    rc = k93_md_parse_chunk(&ctx, utf8 + seg_start, pos - seg_start);
                    if (rc != 0) break;
                }
                size_t body_start = next_line;
                size_t scan = next_line;
                size_t body_end = len;
                size_t resume = len;
                while (scan < len) {
                    size_t sn = 0;
                    size_t se = k93_md_line_end(utf8, len, scan, &sn);
                    if (k93_md_match_colon_close(utf8 + scan, se - scan)) {
                        body_end = scan;
                        resume = sn;
                        break;
                    }
                    scan = sn;
                }
                k93_md_emit_thinking_block(&ctx, ctitle, ctitle_len,
                                           utf8 + body_start,
                                           (body_end > body_start) ? (body_end - body_start) : 0u);
                pos = resume;
                seg_start = resume;
                continue;
            }
        }

        pos = next_line;
    }

    if (rc == 0 && !ctx.oom && seg_start < len) {
        rc = k93_md_parse_chunk(&ctx, utf8 + seg_start, len - seg_start);
    }

    free(ctx.code_buf);
    if (ctx.oom) rc = -2;
    if (rc != 0) {
        k93_md_document_free(out_doc);
    }
    return rc;
}

static const char *k93_md_slice(const K93MDDocument *doc,
                                uint32_t off,
                                uint32_t len,
                                size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!doc || !doc->text_buf || len == 0) {
        return "";
    }
    if ((size_t)off >= doc->text_len || (size_t)len > doc->text_len - (size_t)off) {
        return "";
    }
    if (out_len) *out_len = (size_t)len;
    return doc->text_buf + off;
}

const char *k93_md_span_text(const K93MDDocument *doc, const K93MDSpan *span, size_t *out_len) {
    if (!span) {
        if (out_len) *out_len = 0;
        return "";
    }
    return k93_md_slice(doc, span->text_offset, span->text_len, out_len);
}

const char *k93_md_span_href(const K93MDDocument *doc, const K93MDSpan *span, size_t *out_len) {
    if (!span) {
        if (out_len) *out_len = 0;
        return "";
    }
    return k93_md_slice(doc, span->href_offset, span->href_len, out_len);
}

const char *k93_md_block_text(const K93MDDocument *doc, const K93MDBlock *block, size_t *out_len) {
    if (!block) {
        if (out_len) *out_len = 0;
        return "";
    }
    return k93_md_slice(doc, block->text_offset, block->text_len, out_len);
}

const char *k93_md_block_lang(const K93MDDocument *doc, const K93MDBlock *block, size_t *out_len) {
    if (!block) {
        if (out_len) *out_len = 0;
        return "";
    }
    return k93_md_slice(doc, block->lang_offset, block->lang_len, out_len);
}
