// Exercise the production font layout with real trusted font files.
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>
#define STB_TRUETYPE_IMPLEMENTATION
#include "../font/ttf/stb_ttf.h"
#undef STB_TRUETYPE_IMPLEMENTATION
#include <ttf.h>

stbtt_fontinfo font = {}, font_c = {};
static stbtt_fontinfo font_light = {}, font_bold = {};

int ttf_font_acquire(uint32_t role, TTFFontFace *face)
{
    if (role > XTEXT_FONT_BOLD) return -22;
    stbtt_fontinfo *faces[] = {&font, &font_c, &font_light, &font_bold};
    *face = {faces[role], 1, role, nullptr};
    return 0;
}

void ttf_font_release(TTFFontFace *) {}
SHEET_BUFFER LCD_AlphaBlend(SHEET_BUFFER fg, SHEET_BUFFER bg, uint8_t coverage)
{
    unsigned alpha = (unsigned(fg.a) * coverage + 127) / 255;
    bg.a = alpha + (unsigned(bg.a) * (255 - alpha) + 127) / 255;
    return bg;
}
int chartorune(Rune *out, const char *text)
{
    unsigned char c = *text;
    if (c < 128) { *out = c; return 1; }
    int length = c < 224 ? 2 : c < 240 ? 3 : 4;
    unsigned value = c & (127 >> length);
    for (int n = 1; n < length; ++n) {
        if (!text[n] || (text[n] & 192) != 128) { *out = 0xfffd; return 1; }
        value = (value << 6) | (text[n] & 63);
    }
    *out = value;
    return length;
}
#include "../font/ttf/text_layout.cpp"

struct Canvas
{
    std::vector<SHEET_BUFFER> pixels;
    SHEET sheet;
    Canvas() : pixels(1024 * 512), sheet{pixels.data(), 1024, 512} {}
};

static XTextMetrics measure(const XTextStyle &style, const char *text)
{
    XTextMetrics metrics = {};
    assert(ttf_text_metrics(&style, text, &metrics));
    assert(metrics.size == sizeof(metrics) && metrics.version == XTEXT_VERSION);
    return metrics;
}

static XTextMetrics draw(Canvas &canvas, XTextStyle style, const char *text, int x, int y,
                          unsigned flags = 0, int cx = 0, int cy = 0, int cw = 0, int ch = 0)
{
    XTextRequest request = {};
    request.style = style; request.x = x; request.y = y; request.color = 0xffffffff;
    request.flags = flags; request.clip_x = cx; request.clip_y = cy;
    request.clip_width = cw; request.clip_height = ch;
    XTextMetrics metrics;
    assert(ttf_text_draw(&canvas.sheet, &request, text, &metrics));
    return metrics;
}

int main(int argc, char **argv)
{
    assert(argc > 1);
    std::vector<std::vector<unsigned char>> files;
    for (int n = 1; n < argc; ++n) {
        std::ifstream input(argv[n], std::ios::binary);
        assert(input.good());
        files.emplace_back(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    }
    unsigned cases = 0;
    for (const auto &data : files) {
        assert(stbtt_InitFont(&font, data.data(), stbtt_GetFontOffsetForIndex(data.data(), 0)));
        font_c = font;
        font_light = font_bold = font;
        for (unsigned unit : {XTEXT_SIZE_NATIVE, XTEXT_SIZE_EM_PIXELS}) {
            for (unsigned role : {XTEXT_FONT_UI, XTEXT_FONT_MONO, XTEXT_FONT_LIGHT, XTEXT_FONT_BOLD}) {
                for (unsigned size : {8U, 9U, 10U, 11U, 12U, 14U, 16U, 20U, 24U, 32U, 36U, 40U}) {
                    XTextStyle style = {role, size, unit, XTEXT_ANCHOR_REFERENCE, XTEXT_REFERENCE_AUTO, 0};
                    auto metrics = measure(style, "AV To 中文 Agj É");
                    assert(metrics.line_height >= metrics.ascent + metrics.descent);
                    assert(metrics.reference_top < metrics.reference_bottom);
                    Canvas reference;
                    auto dirty = draw(reference, style, "H田", 100, 100);
                    if (role != XTEXT_FONT_MONO && stbtt_FindGlyphIndex(&font, 0x7530)) {
                        assert(dirty.ink_top == 0); // actual H+田 calibration, not font ascender
                    }
                    Canvas baseline;
                    XTextStyle base = style; base.anchor = XTEXT_ANCHOR_BASELINE;
                    draw(baseline, base, "H田", 100, 100 - metrics.reference_top);
                    assert(std::memcmp(reference.pixels.data(), baseline.pixels.data(),
                                       reference.pixels.size() * sizeof(SHEET_BUFFER)) == 0);
                    Canvas line_top;
                    XTextStyle line = style; line.anchor = XTEXT_ANCHOR_LINE_TOP;
                    draw(line_top, line, "H田", 100, 100 - metrics.reference_top - metrics.ascent);
                    assert(std::memcmp(reference.pixels.data(), line_top.pixels.data(),
                                       reference.pixels.size() * sizeof(SHEET_BUFFER)) == 0);
                    Canvas full, clipped;
                    draw(full, base, "AV 中文 Agj ÉAV", -7, 100);
                    auto visible = draw(clipped, base, "AV 中文 Agj ÉAV", -7, 100, XTEXT_CLIP, 13, 71, 91, 43);
                    for (int y = 0; y < 512; ++y) for (int x = 0; x < 1024; ++x) {
                        bool inside = x >= 13 && x < 104 && y >= 71 && y < 114;
                        assert(clipped.pixels[y * 1024 + x].a == (inside ? full.pixels[y * 1024 + x].a : 0));
                    }
                    assert(!visible.ink_right || visible.ink_left - 7 >= 13);
                    Canvas aligned;
                    auto aligned_bounds = draw(aligned, style, "jAg", 100, 100, XTEXT_INK_LEFT);
                    assert(aligned_bounds.ink_left >= 0);
                    auto single = measure(style, "Hg");
                    auto lines = measure(style, "Hg\nHg");
                    assert(lines.ink_bottom == single.ink_bottom + metrics.line_height);
                    assert(lines.advance_x == single.advance_x);
                    assert(measure(style, "").advance_x == 0);
                    assert(measure(style, "AV ").advance_x > measure(style, "AV").advance_x);
                    XTextMetrics caret;
                    assert(ttf_text_position(&style, "AV中文", 1, &caret));
                    int a = stbtt_FindGlyphIndex(&font, 'A'), v = stbtt_FindGlyphIndex(&font, 'V');
                    int aw, ab;
                    stbtt_GetGlyphHMetrics(&font, a, &aw, &ab);
                    assert(caret.advance_x == pixel_round((aw + stbtt_GetGlyphKernAdvance(&font, a, v)) * font_scale(style, &font)));
                    assert(!ttf_text_position(&style, "中文", 1, &caret));
                    assert(ttf_text_position(&style, "AV中文", 8, &caret));
                    assert(caret.advance_x == measure(style, "AV中文").advance_x);
                    std::string long_text;
                    for (int i = 0; i < 180; ++i) long_text += "AV中文";
                    auto long_metrics = measure(style, long_text.c_str());
                    float pen = 0, scale = font_scale(style, &font);
                    int previous = 0;
                    const char *cursor = long_text.c_str();
                    while (*cursor) {
                        Rune rune; cursor += chartorune(&rune, cursor);
                        int glyph = stbtt_FindGlyphIndex(&font, rune), advance, bearing;
                        if (previous) pen += stbtt_GetGlyphKernAdvance(&font, previous, glyph) * scale;
                        stbtt_GetGlyphHMetrics(&font, glyph, &advance, &bearing);
                        pen += advance * scale; previous = glyph;
                    }
                    assert(long_metrics.advance_x == pixel_round(pen));
                    ++cases;
                }
            }
        }
    }
    assert(files.size() >= 2);
    assert(stbtt_InitFont(&font, files[0].data(), stbtt_GetFontOffsetForIndex(files[0].data(), 0)));
    assert(stbtt_InitFont(&font_c, files[1].data(), stbtt_GetFontOffsetForIndex(files[1].data(), 0)));
    XTextStyle mono = {XTEXT_FONT_MONO, 12, XTEXT_SIZE_NATIVE, XTEXT_ANCHOR_BASELINE, XTEXT_REFERENCE_AUTO, 0};
    XTextStyle ui = mono; ui.font = XTEXT_FONT_UI;
    for (const char *sample : {"é", "ß", "ç", "體", "灣", "ひ", "カ"})
    {
        Rune rune; int bytes = chartorune(&rune, sample);
        assert(!stbtt_FindGlyphIndex(&font_c, rune) && stbtt_FindGlyphIndex(&font, rune));
        auto metrics = measure(mono, sample);
        assert(metrics.advance_x == metrics.ch_width * (rune >= 0x2e80 ? 2 : 1));
        Canvas fallback, reference;
        draw(fallback, mono, sample, 100, 100);
        draw(reference, ui, sample, 100, 100);
        assert(!std::memcmp(fallback.pixels.data(), reference.pixels.data(),
                            fallback.pixels.size() * sizeof(SHEET_BUFFER)));
        std::string pair = std::string(sample) + "A";
        XTextMetrics caret;
        assert(ttf_text_position(&mono, pair.c_str(), bytes, &caret));
        assert(caret.advance_x == metrics.advance_x);
        assert(ttf_text_position(&mono, pair.c_str(), pair.size(), &caret));
        assert(caret.advance_x == measure(mono, pair.c_str()).advance_x);
    }
    XTextStyle bad = {0, 0, 0, 0, 0, 0}; XTextMetrics result;
    assert(!ttf_text_metrics(&bad, "bad", &result));
    std::printf("TEXT_LAYOUT PASS %u real-font configurations; anchors, coverage, clip, advances, long UTF8\n", cases);
}
