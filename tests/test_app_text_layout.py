"""Exercise application row/cell layout with font metrics supplied by the ABI."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_login_lifecycle import XAPI_STUB

ROOT = Path(__file__).resolve().parents[1]


class ApplicationTextLayoutTests(unittest.TestCase):
    def test_reference_rows_and_terminal_cells_share_font_metrics(self):
        compiler = shutil.which("g++")
        if not compiler:
            self.skipTest("A host C++ compiler is required")
        source = r'''
#include <cassert>
#include <xtext_layout.h>
static int recorded_x, recorded_y, queries;
INT64 xapi_GetTextMetrics(const XTextStyle *style, const char *, XTextMetrics *out)
{
    ++queries;
    *out = {};
    if (style->font == XTEXT_FONT_MONO)
    {
        out->ascent = 17; out->descent = 5; out->line_height = 24; out->ch_width = 9;
        out->reference_top = -12; out->reference_bottom = 0;
    }
    else
    {
        out->reference_top = -(INT32)style->size;
        out->reference_bottom = 2;
        out->ink_left = 2;
    }
    return 0;
}
INT64 xapi_GetTextPosition(const XTextStyle *, const char *, UINT32 offset, INT32 *position)
{
    *position = offset ? (INT32)offset * 9 - 3 : 0;
    return 0;
}
void xapi_DrawTextTop(HDLE, INT32 x, INT32 y, char *, UINT32, UINT32)
{ recorded_x = x; recorded_y = y; }
void xapi_DrawMonoTextTop(HDLE, INT32 x, INT32 y, char *, UINT32)
{ recorded_x = x; recorded_y = y; }
INT64 xapi_DrawTextEx(HDLE, INT32 x, INT32 y, const char *, const XTextStyle *style,
                      UINT32, const XTextRect *)
{
    assert(style->font == XTEXT_FONT_MONO && style->anchor == XTEXT_ANCHOR_BASELINE);
    recorded_x = x; recorded_y = y;
    return 0;
}
int main()
{
    assert(sizeof(XTextStyle) == 24 && sizeof(XTextMetrics) == 64);
    // Both fonts center their measured reference box in the same control.
    xtext_draw_ui_row(1, 7, 40, 30, (char *)"中文 Hgj", 12, 0);
    assert(recorded_x == 7 && recorded_y == 48);
    xtext_draw_ui_row(1, 7, 40, 30, (char *)"中文 Hgj", 24, 0);
    assert(recorded_y == 42);
    xtext_draw_mono_row(1, 7, 40, 30, (char *)"Hgj", 0);
    assert(recorded_y == 49);
    // A proportional caret shares the full run's kerning and visible-left origin.
    assert(xtext_reference_position(XTEXT_FONT_UI, 12, "AV", 1) == 4);
    const XTextMonoCell &cell = xtext_mono_cell();
    assert(cell.width == 9 && cell.height == 24 && cell.baseline == 18);
    int before = queries;
    xtext_draw_mono_line(1, 8, 4, "Hgj 中文", 0);
    assert(recorded_x == 8 && recorded_y == 22);
    xtext_draw_mono_line(1, 8 + cell.width * 2, 4 + cell.height, "gj", 0);
    assert(recorded_x == 26 && recorded_y == 46 && queries == before);
}
'''
        with tempfile.TemporaryDirectory(prefix="xj380-app-text-") as directory:
            tmp = Path(directory)
            (tmp / "x3api.h").write_text(XAPI_STUB)
            (tmp / "xtext.h").write_bytes((ROOT / "user/xapi/include/xtext.h").read_bytes())
            (tmp / "layout.cpp").write_text(source)
            binary = tmp / "layout"
            subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                            "-I", str(ROOT / "user/include"), str(tmp / "layout.cpp"), "-o", str(binary)],
                           check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
