#include "cm_xingji_avatar.h"

// Decode only from bounded memory, in the control-center worker. LodePNG
// uses its built-in inflater. No filesystem, C++ containers or metadata.
#define LODEPNG_NO_COMPILE_CPP
#define LODEPNG_NO_COMPILE_DISK
#define LODEPNG_NO_COMPILE_ENCODER
#define LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
#define LODEPNG_NO_COMPILE_ERROR_TEXT
#define LODEPNG_MAX_ALLOC (4U * 1024 * 1024)
#include "../../third_party/litehtml/containers/test/lodepng.cpp"

namespace {
// Match the site's centered object-fit: cover and border-radius: 50%.
// Integrate source pixels over each output pixel in premultiplied alpha
// so that transparent borders do not introduce a dark fringe.
void crop(const uint8_t *src, unsigned width, unsigned height, XingjiAvatar &out)
{
    constexpr int size = XINGJI_AVATAR_SIZE;
    const int     side = width < height ? width : height;
    // In these units a source pixel has width 2*size. This keeps a
    // half-pixel offset when the difference between the dimensions is odd.
    const int     scale = 2 * size;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            int coverage = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx)
                {
                    int dx    = 8 * x + 2 * sx + 1 - 4 * size;
                    int dy    = 8 * y + 2 * sy + 1 - 4 * size;
                    coverage += dx * dx + dy * dy <= 16 * size * size;
                }

            uint8_t  *pixel = out.rgba + (y * size + x) * 4;
            const int left = (width - side) * size + 2 * x * side, right = left + 2 * side;
            const int top = (height - side) * size + 2 * y * side, bottom = top + 2 * side;
            uint64_t  alpha = 0, color[3] = {};
            for (int row = top / scale; coverage && row * scale < bottom; ++row)
            {
                int y0 = row * scale, y1 = y0 + scale;
                int h = (y1 < bottom ? y1 : bottom) - (y0 > top ? y0 : top);
                for (int col = left / scale; col * scale < right; ++col)
                {
                    int            x0 = col * scale, x1 = x0 + scale;
                    int            w       = (x1 < right ? x1 : right) - (x0 > left ? x0 : left);
                    const uint8_t *p       = src + (row * width + col) * 4;
                    unsigned       weight  = w * h * p[3];
                    alpha                 += weight;
                    for (int c = 0; c < 3; ++c)
                        color[c] += p[c] * weight;
                }
            }
            for (int c = 0; c < 3; ++c)
                pixel[c] = alpha ? (color[c] + alpha / 2) / alpha : 0;
            const unsigned area = 4 * side * side * 16;
            pixel[3]            = (alpha * coverage + area / 2) / area;
        }
}
} // namespace

bool xingji_decode_avatar(const uint8_t *png, size_t bytes, XingjiAvatar &out)
{
    if (!png || !bytes || bytes > XINGJI_AVATAR_LIMIT) return false;
    LodePNGState state;
    lodepng_state_init(&state);
    state.decoder.zlibsettings.max_output_size = XINGJI_AVATAR_LIMIT;
    unsigned width = 0, height = 0;
    uint8_t *pixels = nullptr;
    bool     ok     = !lodepng_inspect(&width, &height, &state, png, bytes) && width && height && width <= 512 &&
              height <= 512 && !lodepng_decode(&pixels, &width, &height, &state, png, bytes);
    if (ok) crop(pixels, width, height, out);
    free(pixels);
    lodepng_state_cleanup(&state);
    return ok;
}
