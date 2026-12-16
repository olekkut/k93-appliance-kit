#ifndef K93_MARKDOWN_RENDERER_H
#define K93_MARKDOWN_RENDERER_H

#include <stddef.h>
#include <stdint.h>

/*
 * K93MarkdownRenderer (Pure C99 over md4c)
 * Parses CommonMark + GFM (headings H1-H6, paragraphs, bold/italic/code/
 * strikethrough/links, bullet/ordered/task lists, blockquotes, GFM tables,
 * fenced code blocks with language tag, thematic breaks, and collapsible
 * <thinking>...</thinking> / :::thinking reasoning blocks) into a flat,
 * memory-bounded array of K93MDBlock + K93MDSpan records backed by one
 * contiguous UTF-8 text arena. Zero UIKit/Foundation dependencies.
 */

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    K93_MD_BLOCK_PARAGRAPH      = 0,
    K93_MD_BLOCK_HEADING        = 1,
    K93_MD_BLOCK_CODE           = 2,
    K93_MD_BLOCK_QUOTE          = 3,
    K93_MD_BLOCK_LIST_ITEM      = 4,
    K93_MD_BLOCK_TABLE          = 5,
    K93_MD_BLOCK_THEMATIC_BREAK = 6,
    K93_MD_BLOCK_THINKING       = 7
} K93MDBlockType;

/* Bitmask style flags for K93MDSpan */
#define K93_MD_SPAN_PLAIN         0x00u
#define K93_MD_SPAN_BOLD          0x01u
#define K93_MD_SPAN_ITALIC        0x02u
#define K93_MD_SPAN_CODE          0x04u
#define K93_MD_SPAN_STRIKETHROUGH 0x08u
#define K93_MD_SPAN_LINK          0x10u
#define K93_MD_SPAN_SOFT_BREAK    0x20u
#define K93_MD_SPAN_HARD_BREAK    0x40u

typedef enum {
    K93_MD_ALIGN_DEFAULT = 0,
    K93_MD_ALIGN_LEFT    = 1,
    K93_MD_ALIGN_CENTER  = 2,
    K93_MD_ALIGN_RIGHT   = 3
} K93MDAlign;

typedef struct {
    uint32_t text_offset;  /* byte offset into doc->text_buf */
    uint32_t text_len;     /* byte length (excluding NUL) */
    uint32_t href_offset;  /* byte offset into doc->text_buf (links only) */
    uint32_t href_len;     /* byte length of href (0 if none) */
    uint16_t style_flags;  /* bitmask of K93_MD_SPAN_* */
    uint16_t row_index;    /* table row index (0-based, K93_MD_BLOCK_TABLE only) */
    uint16_t col_index;    /* table column index (0-based, K93_MD_BLOCK_TABLE only) */
    uint8_t  align;        /* K93MDAlign (tables only) */
    uint8_t  is_header;    /* 1 if table header cell */
} K93MDSpan;

typedef struct {
    K93MDBlockType type;
    uint32_t       first_span;    /* index into doc->spans */
    uint32_t       span_count;    /* number of spans belonging to this block */

    uint32_t       text_offset;   /* raw code / thinking content offset in doc->text_buf */
    uint32_t       text_len;      /* raw code / thinking content byte length */
    uint32_t       lang_offset;   /* fenced code language / thinking title offset */
    uint32_t       lang_len;      /* language / title byte length */

    uint8_t        heading_level; /* 1..6 for K93_MD_BLOCK_HEADING */
    uint8_t        list_ordered;  /* 0 = bullet, 1 = ordered */
    uint8_t        list_depth;    /* nesting depth (0 = top-level) */
    uint8_t        is_task;       /* 1 if GFM task list item */
    uint8_t        task_checked;  /* 1 if [x]/[X] */
    uint8_t        quote_depth;   /* blockquote nesting depth */
    uint16_t       list_index;    /* 1-based item index for ordered lists */
    uint16_t       table_rows;    /* row count for K93_MD_BLOCK_TABLE */
    uint16_t       table_cols;    /* column count for K93_MD_BLOCK_TABLE */
} K93MDBlock;

typedef struct {
    size_t max_blocks;           /* default 4096 */
    size_t max_spans;            /* default 32768 */
    size_t max_text_bytes;       /* default 2 * 1024 * 1024 */
    int    parse_thinking_blocks;/* default 1 (<thinking>, <think>, :::thinking) */
} K93MDParseOptions;

typedef struct {
    K93MDBlock *blocks;
    size_t      block_count;
    size_t      block_cap;

    K93MDSpan  *spans;
    size_t      span_count;
    size_t      span_cap;

    char       *text_buf;
    size_t      text_len;
    size_t      text_cap;

    int         truncated;       /* 1 if input hit memory/count bounds cleanly */
} K93MDDocument;

K93MDParseOptions k93_md_default_options(void);

/*
 * Parse UTF-8 CommonMark + GFM + thinking blocks into out_doc.
 * Always initializes out_doc first; caller must call k93_md_document_free(out_doc).
 * Returns 0 on success, -1 on invalid args, -2 on allocation failure, -3 on parser error.
 */
int k93_md_parse(const char *utf8,
                 size_t len,
                 const K93MDParseOptions *opts,
                 K93MDDocument *out_doc);

void k93_md_document_free(K93MDDocument *doc);

/* Safe arena slice accessors (return "" with *out_len = 0 when empty/invalid). */
const char *k93_md_span_text(const K93MDDocument *doc, const K93MDSpan *span, size_t *out_len);
const char *k93_md_span_href(const K93MDDocument *doc, const K93MDSpan *span, size_t *out_len);
const char *k93_md_block_text(const K93MDDocument *doc, const K93MDBlock *block, size_t *out_len);
const char *k93_md_block_lang(const K93MDDocument *doc, const K93MDBlock *block, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* K93_MARKDOWN_RENDERER_H */
