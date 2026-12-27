/* Build on Linux:
 * cc -Iinclude tests/wrap-cjk.c include/cjson/cJSON.c -o /tmp/cat-wrap-cjk \
 *   $(pkg-config --cflags --libs sdl2 SDL2_ttf SDL2_image) -lm -lpthread
 * On macOS, add -lobjc. Run from the repo root.
 *
 * Chinese and Japanese have no spaces, so wrapped text also breaks beside a CJK
 * character, never next to the punctuation that belongs with its neighbour and
 * never inside a UTF-8 sequence. Latin, Cyrillic and Korean break at spaces only.
 */
#define CAT_IMPLEMENTATION
#include "catastrophe.h"
#include <assert.h>

static TTF_Font *g_base;

static int width_of(const char *text) {
    int w = 0;
    TTF_SizeUTF8(cat__font_for_text(g_base, text), text, &w, NULL);
    return w;
}

/* Wrap `text` at max_w and compare with `want`, its lines joined with '|'. The
   lines come from cat__wrap_line_end, as both callers take them; the counted
   height must be theirs. */
static void expect(const char *label, const char *text, int max_w, const char *want) {
    TTF_Font *font = cat__font_for_text(g_base, text);
    char buf[1024], got[2048] = "";
    int lines = 0;
    snprintf(buf, sizeof(buf), "%s", text);
    for (char *p = buf; *p; lines++) {
        if (lines) strcat(got, "|");
        if (*p == '\n') { p++; continue; }
        char *end = cat__wrap_line_end(font, p, max_w);
        strncat(got, p, (size_t)(end - p));
        p = (*end == ' ' || *end == '\n') ? end + 1 : end;
    }
    int h = cat_measure_wrapped_text_height(g_base, text, max_w);
    if (strcmp(got, want) == 0 && strcmp(buf, text) == 0 &&
        h == lines * TTF_FontLineSkip(font)) return;
    fprintf(stderr, "%s: got [%s] height %d, expected [%s]\n", label, got, h, want);
    exit(1);
}

int main(void) {
    char base_path[PATH_MAX], fonts_dir[PATH_MAX];
    assert(realpath("res/fonts/Nunito/Nunito-Bold.ttf", base_path));
    assert(realpath("res/fonts", fonts_dir));
    setenv("CAT_FONTS_DIR", fonts_dir, 1);
    setenv("CAT_CJK_FONT_PATH", "SourceHanSansCN/SourceHanSansCN-Regular.otf", 1);
    setenv("CAT_HANGUL_FONT_PATH", "LeafHanSansKR/LeafHanSansKR-Regular.otf", 1);
    assert(TTF_Init() == 0);
    cat__g.device_scale = 1;
    assert(cat__load_fonts(base_path) == CAT_OK);
    g_base = cat__g.fonts[CAT_FONT_MEDIUM];

    int five = width_of("一二三四五");   /* room for five characters */

    expect("fits", "一二三四五", five, "一二三四五");
    expect("breaks between characters", "一二三四五六七八九十百", five,
           "一二三四五|六七八九十|百");
    expect("kana", "あいうえおかきくけこ", five, "あいうえお|かきくけこ");

    /* The fifth character would be alone at the end, or the sixth at the start. */
    expect("closing punctuation off the start", "一二三四五，六七八", five,
           "一二三四|五，六七八");
    expect("a run of it", "一二三四”。五六", five, "一二三|四”。五六");
    expect("opening punctuation off the end", "一二三四（五六）", five,
           "一二三四|（五六）");
    expect("curly quote off the end", "一二三四五“六", five, "一二三四五|“六");
    expect("ellipsis", "一二三四五…六", five, "一二三四|五…六");
    expect("small kana and long mark", "ああああキャー", five, "ああああ|キャー");

    /* At a width of 1 every place that may break does. */
    expect("small katakana extensions", "カㇰ二", 1, "カㇰ|二");
    expect("variation selectors", "一\uFE00二\U000E0100三", 1, "一\uFE00|二\U000E0100|三");
    expect("tone marks", "一\u302A二", 1, "一\u302A|二");
    expect("halfwidth Hangul", "\uFFA1\uFFC2 \uFFA1\uFFC2", 1, "\uFFA1\uFFC2|\uFFA1\uFFC2");
    expect("halfwidth katakana", "ｱｲ", 1, "ｱ|ｲ");

    /* A Latin word inside keeps its letters together and may stand beside a
       character with no space. */
    int mixed = width_of("请打开Settings");
    expect("Latin word kept whole", "请打开Settings设置", mixed, "请打开Settings|设置");
    expect("Latin word moved whole", "请打开Settings设置", mixed - 1, "请打开|Settings设置");
    expect("space swallowed", "一二三四五 六七", five, "一二三四五|六七");

    expect("explicit breaks", "一二\n三四五六七八\n\n九", five, "一二|三四五六七|八||九");
    /* The first word is wider than the line: it overflows alone. */
    expect("wide first word", "Settings一二", width_of("Setting"), "Settings|一二");

    /* A cut-off sequence is stepped over, never split or run past. */
    expect("malformed bytes", "一二三四五\xE5\xAD", five * 2, "一二三四五\xE5\xAD");

    /* Spaces only, as before. */
    int word = width_of("Settings");
    expect("Latin", "Settings Settings, (Settings)", word, "Settings|Settings,|(Settings)");
    expect("Latin word wider than the line", "a Settings-Settings/Settings b", word,
           "a|Settings-Settings/Settings|b");
    expect("Cyrillic", "Настройки Настройки", width_of("Настройки"), "Настройки|Настройки");
    expect("Korean", "설정을 확인하세요 설정", width_of("확인하세요"), "설정을|확인하세요|설정");
    expect("Korean word wider than the line", "설정을 확인하세요: 설정", width_of("확인"),
           "설정을|확인하세요:|설정");
    expect("Hanja keeps its particle", "漢字을 확인", width_of("字을"), "漢|字을|확인");

    puts("wrap-cjk: ok");
    return 0;
}
