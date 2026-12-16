#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/K93MarkdownRenderer.h"
#include "ui/K93ThemeTokens.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

static void test_wcag_theme_tokens(void) {
    CHECK(K93_THEME_TOKEN_COUNT == 5, "5 calibrated IPS themes present");

    double bw = k93_wcag_contrast_ratio(0x000000u, 0xFFFFFFu);
    CHECK(fabs(bw - 21.0) < 1e-6, "WCAG black vs white == 21.0");
    CHECK(fabs(k93_wcag_contrast_ratio(0x777777u, 0x777777u) - 1.0) < 1e-6, "WCAG identical color == 1.0");

    for (int i = 0; i < K93_THEME_TOKEN_COUNT; i++) {
        const K93ThemeTokenSpec *t = &kK93ThemeTokenSpecs[i];
        CHECK(t->mode_index == i && t->name != NULL, "theme index & name valid");

        double page_cr = k93_wcag_contrast_ratio(t->page_text_rgb, t->canvas_rgb);
        CHECK(page_cr >= 7.0, "page_text vs canvas >= 7.0 (WCAG AAA)");

        double prim_cap_wc = k93_wcag_worst_case_on_glass(t->primary_on_glass_rgb, t->capsule_fill, t->canvas_rgb);
        double prim_sh_wc  = k93_wcag_worst_case_on_glass(t->primary_on_glass_rgb, t->sheet_fill, t->canvas_rgb);
        CHECK(prim_cap_wc >= 4.5, "primary_on_glass worst-case on capsule >= 4.5 (WCAG AA)");
        CHECK(prim_sh_wc >= 4.5, "primary_on_glass worst-case on sheet >= 4.5 (WCAG AA)");

        double sec_sh = k93_wcag_contrast_over_glass(t->secondary_on_glass_rgb, t->sheet_fill, t->canvas_rgb);
        CHECK(sec_sh >= 4.5, "secondary_on_glass over sheet >= 4.5 (WCAG AA)");

        double acc_sh = k93_wcag_contrast_over_glass(t->accent_on_glass_rgb, t->sheet_fill, t->canvas_rgb);
        double on_acc = k93_wcag_contrast_ratio(t->on_accent_button_rgb, t->accent_on_glass_rgb);
        CHECK(acc_sh >= 4.5, "accent_on_glass over sheet >= 4.5 (WCAG AA)");
        CHECK(on_acc >= 4.5, "on_accent_button vs accent >= 4.5 (WCAG AA)");

        double dest_sh = k93_wcag_contrast_over_glass(t->destructive_on_glass_rgb, t->sheet_fill, t->canvas_rgb);
        CHECK(dest_sh >= 4.5, "destructive_on_glass over sheet >= 4.5 (WCAG AA)");

        double code_cr = k93_wcag_contrast_ratio(t->codeTextRGB, t->codeBgRGB);
        CHECK(code_cr >= 7.0, "codeTextRGB vs codeBgRGB >= 7.0 (WCAG AAA)");

        CHECK(k93_wcag_contrast_ratio(t->successRGB, t->elevated_rgb) >= 4.5, "successRGB vs elevated >= 4.5");
        CHECK(k93_wcag_contrast_ratio(t->warningRGB, t->elevated_rgb) >= 4.5, "warningRGB vs elevated >= 4.5");
        CHECK(k93_wcag_contrast_ratio(t->dangerRGB,  t->elevated_rgb) >= 4.5, "dangerRGB vs elevated >= 4.5");
        CHECK(k93_wcag_contrast_ratio(t->infoRGB,    t->elevated_rgb) >= 4.5, "infoRGB vs elevated >= 4.5");
        CHECK(k93_wcag_contrast_ratio(t->primary_on_glass_rgb, t->reduce_transparency_rgb) >= 4.5,
              "primary_on_glass vs reduce_transparency_rgb >= 4.5");
    }
    CHECK(kK93ThemeTokenSpecs[K93_THEME_ID_EINK].is_eink == 1, "E-Ink flag set");
    CHECK(kK93ThemeTokenSpecs[K93_THEME_ID_NIGHT].is_dark == 1, "Night IPS dark flag set");
    CHECK(kK93ThemeTokenSpecs[K93_THEME_ID_WARM_NIGHT].is_dark == 1, "Warm Night dark flag set");
}

static void test_markdown_renderer(void) {
    const char *md =
        "<thinking>\n"
        "Evaluating 512 MB Jetsam ceiling and CoreText line metrics.\n"
        "</thinking>\n\n"
        "# K93ApplianceKit Overview\n\n"
        "Paragraph with **bold**, *italic*, `inline_code`, ~~old~~, and [Docs](https://example.org/k93).\n\n"
        "> Quoted hardware rule for iPad 2.\n\n"
        "- [x] Mbed TLS 3.6.8 active\n"
        "- [ ] Optional libssh linked\n\n"
        "1. First ordered item\n"
        "2. Second ordered item\n\n"
        "| Module | Budget | Status |\n"
        "| :--- | :---: | ---: |\n"
        "| Core | 3 MB | PASS |\n"
        "| GLES2 | 256 KB | PASS |\n\n"
        "```c\n"
        "int main(void) { return 0; }\n"
        "```\n\n"
        "---\n\n"
        ":::thinking\n"
        "Secondary fenced reasoning note.\n"
        ":::\n";

    K93MDParseOptions opts = k93_md_default_options();
    K93MDDocument doc;
    CHECK(k93_md_parse(md, strlen(md), &opts, &doc) == 0, "md_parse valid GFM + thinking");
    CHECK(doc.truncated == 0, "md_parse not truncated under default caps");
    CHECK(doc.block_count >= 9, "md_parse produced >= 9 blocks");

    int found_thinking = 0;
    int found_h1 = 0;
    int found_bold = 0, found_italic = 0, found_code_span = 0, found_strike = 0, found_link = 0;
    int found_quote = 0;
    int found_task_checked = 0, found_task_unchecked = 0;
    int found_ordered = 0;
    int found_table = 0;
    int found_code_block = 0;
    int found_hr = 0;

    for (size_t i = 0; i < doc.block_count; i++) {
        const K93MDBlock *b = &doc.blocks[i];
        if (b->type == K93_MD_BLOCK_THINKING) {
            size_t tlen = 0;
            const char *txt = k93_md_block_text(&doc, b, &tlen);
            if (tlen > 0 && (strstr(txt, "Jetsam") != NULL || strstr(txt, "Secondary") != NULL)) {
                found_thinking++;
            }
        } else if (b->type == K93_MD_BLOCK_HEADING && b->heading_level == 1) {
            found_h1 = 1;
        } else if (b->type == K93_MD_BLOCK_PARAGRAPH) {
            for (uint32_t s = 0; s < b->span_count; s++) {
                const K93MDSpan *sp = &doc.spans[b->first_span + s];
                if (sp->style_flags & K93_MD_SPAN_BOLD) found_bold = 1;
                if (sp->style_flags & K93_MD_SPAN_ITALIC) found_italic = 1;
                if (sp->style_flags & K93_MD_SPAN_CODE) found_code_span = 1;
                if (sp->style_flags & K93_MD_SPAN_STRIKETHROUGH) found_strike = 1;
                if (sp->style_flags & K93_MD_SPAN_LINK) {
                    size_t hlen = 0;
                    const char *href = k93_md_span_href(&doc, sp, &hlen);
                    if (hlen == strlen("https://example.org/k93") && memcmp(href, "https://example.org/k93", hlen) == 0) {
                        found_link = 1;
                    }
                }
            }
        } else if (b->type == K93_MD_BLOCK_QUOTE) {
            found_quote = 1;
        } else if (b->type == K93_MD_BLOCK_LIST_ITEM) {
            if (b->is_task && b->task_checked) found_task_checked = 1;
            if (b->is_task && !b->task_checked) found_task_unchecked = 1;
            if (b->list_ordered) found_ordered++;
        } else if (b->type == K93_MD_BLOCK_TABLE) {
            found_table = 1;
            CHECK(b->table_rows == 3 && b->table_cols == 3, "GFM table 3 rows x 3 cols");
            int header_cells = 0;
            int has_left = 0, has_center = 0, has_right = 0;
            for (uint32_t s = 0; s < b->span_count; s++) {
                const K93MDSpan *sp = &doc.spans[b->first_span + s];
                if (sp->is_header) header_cells++;
                if (sp->align == K93_MD_ALIGN_LEFT) has_left = 1;
                if (sp->align == K93_MD_ALIGN_CENTER) has_center = 1;
                if (sp->align == K93_MD_ALIGN_RIGHT) has_right = 1;
            }
            CHECK(header_cells >= 3, "GFM table has 3 header cells");
            CHECK(has_left && has_center && has_right, "GFM table preserves L/C/R column alignments");
        } else if (b->type == K93_MD_BLOCK_CODE) {
            size_t llen = 0, clen = 0;
            const char *lang = k93_md_block_lang(&doc, b, &llen);
            const char *code = k93_md_block_text(&doc, b, &clen);
            if (llen == 1 && lang[0] == 'c' && clen > 0 && strstr(code, "return 0") != NULL) {
                found_code_block = 1;
            }
        } else if (b->type == K93_MD_BLOCK_THEMATIC_BREAK) {
            found_hr = 1;
        }
    }

    CHECK(found_thinking == 2, "parsed both <thinking> and :::thinking blocks");
    CHECK(found_h1 == 1, "parsed H1 heading");
    CHECK(found_bold && found_italic && found_code_span && found_strike && found_link, "parsed all inline GFM span styles + link href");
    CHECK(found_quote == 1, "parsed blockquote");
    CHECK(found_task_checked && found_task_unchecked, "parsed GFM checked and unchecked task items");
    CHECK(found_ordered >= 2, "parsed ordered list items");
    CHECK(found_table == 1, "parsed GFM table");
    CHECK(found_code_block == 1, "parsed fenced C code block with language tag");
    CHECK(found_hr == 1, "parsed thematic break");
    k93_md_document_free(&doc);

    /* Bounded memory truncation test */
    K93MDParseOptions tight = k93_md_default_options();
    tight.max_blocks = 2;
    K93MDDocument tdoc;
    CHECK(k93_md_parse(md, strlen(md), &tight, &tdoc) == 0, "bounded md_parse succeeds cleanly");
    CHECK(tdoc.block_count <= 2 && tdoc.truncated == 1, "bounded md_parse enforces max_blocks and sets truncated");
    k93_md_document_free(&tdoc);

    /* Regression: inline triple-backtick, self-closing <thinking/>, thinking inside fence, <brx> */
    const char *edge_md =
        "```inline``` text on first line\n\n"
        "<thinking/>\n\n"
        "<thinking>\nValid reasoning after inline ticks and self-closing tag.\n</thinking>\n\n"
        "```xml\n<thinking>\nNot a thinking block inside code fence\n</thinking>\n```\n\n"
        "LineA<br>LineB<br/>LineC<brx>LineD\n\n"
        "- Outer one\n"
        "  - Inner one\n"
        "  - Inner two\n"
        "- Outer two\n\n"
        "  > Quote inside list item\n\n"
        "  ```c\n"
        "  int y = 2;\n"
        "  ```\n\n"
        "  Trailing list paragraph\n";
    K93MDDocument edoc;
    CHECK(k93_md_parse(edge_md, strlen(edge_md), &opts, &edoc) == 0, "md_parse regression edges");
    int e_think = 0, e_code = 0, e_quote = 0, e_outer = 0, e_inner = 0, e_trailing = 0, e_br_ok = 0;
    for (size_t i = 0; i < edoc.block_count; i++) {
        const K93MDBlock *b = &edoc.blocks[i];
        size_t tlen = 0;
        const char *txt = k93_md_block_text(&edoc, b, &tlen);
        char sbuf[512];
        size_t spos = 0;
        sbuf[0] = '\0';
        for (uint32_t s = 0; s < b->span_count; s++) {
            const K93MDSpan *sp = &edoc.spans[b->first_span + s];
            size_t slen = 0;
            const char *st = k93_md_span_text(&edoc, sp, &slen);
            if (st && slen > 0 && spos + slen < sizeof(sbuf)) {
                memcpy(sbuf + spos, st, slen);
                spos += slen;
                sbuf[spos] = '\0';
            }
        }
        if (b->type == K93_MD_BLOCK_THINKING) {
            if (txt && strstr(txt, "Valid reasoning") != NULL) e_think++;
        } else if (b->type == K93_MD_BLOCK_CODE) {
            e_code++;
        } else if (b->type == K93_MD_BLOCK_QUOTE) {
            if (strstr(sbuf, "Quote inside list") != NULL) e_quote++;
        } else if (b->type == K93_MD_BLOCK_LIST_ITEM) {
            if (b->list_depth == 0) e_outer++;
            if (b->list_depth == 1) e_inner++;
        } else if (b->type == K93_MD_BLOCK_PARAGRAPH) {
            if (strstr(sbuf, "Trailing list paragraph") != NULL) e_trailing++;
            if (strstr(sbuf, "LineA\nLineB\nLineC") != NULL && strstr(sbuf, "LineC\nLineD") == NULL) {
                e_br_ok = 1;
            }
        }
    }
    CHECK(e_think == 1, "inline triple-backtick & self-closing <thinking/> preserve real <thinking> only");
    CHECK(e_code == 2, "parsed fenced xml and fenced c code inside list");
    CHECK(e_quote == 1, "blockquote inside list kept distinct as QUOTE block");
    CHECK(e_outer >= 2 && e_inner == 2, "nested lists preserve outer depth 0 and inner depth 1");
    CHECK(e_trailing == 1, "trailing paragraph after code block inside list not dropped");
    CHECK(e_br_ok == 1, "<br> and <br/> become newlines while <brx> does not");
    k93_md_document_free(&edoc);
}

int main(void) {
    test_wcag_theme_tokens();
    test_markdown_renderer();
    printf("test_ui_tokens_md: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
