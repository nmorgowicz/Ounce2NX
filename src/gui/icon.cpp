#include "icon.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <system_error>

// Own copies of stb_image and stb_image_write (third_party/stb), static:
// borealis builds its own stb_image (nanovg's) with its own settings.
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_PSD
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#if defined(__GNUC__) && !defined(__clang__)
// A false alarm of GCC on stbi_load_from_memory.
#pragma GCC diagnostic ignored "-Wreturn-local-addr"
#endif
#include "stb_image.h"
#include "stb_image_write.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace o2n::gui::icon
{
namespace
{
// Pictures larger than this are refused: decoded they would take more than
// 512 MiB.
constexpr long long kMaxPixels = 1LL << 27;

// The orientation tag of IFD0 in an EXIF block (a TIFF file), 1 without one.
int exifOrientation(const unsigned char* t, size_t n)
{
    if (n < 8) {
        return 1;
    }
    bool le = t[0] == 'I' && t[1] == 'I';
    if (!le && !(t[0] == 'M' && t[1] == 'M')) {
        return 1;
    }
    auto u16 = [&](size_t o) -> unsigned {
        return le ? t[o] | (unsigned)t[o + 1] << 8 : (unsigned)t[o] << 8 | t[o + 1];
    };
    auto u32 = [&](size_t o) -> uint32_t {
        return le ? (uint32_t)u16(o) | (uint32_t)u16(o + 2) << 16
                  : (uint32_t)u16(o) << 16 | (uint32_t)u16(o + 2);
    };
    if (u16(2) != 42) {
        return 1;
    }
    uint32_t ifd = u32(4);
    if (ifd > n - 2) {
        return 1;
    }
    unsigned count = u16(ifd);
    for (unsigned k = 0; k < count; k++) {
        size_t e = ifd + 2 + 12 * (size_t)k;
        if (e + 12 > n) {
            return 1;
        }
        if (u16(e) == 0x0112) {
            // SHORT, one value.
            if (u16(e + 2) != 3 || u32(e + 4) != 1) {
                return 1;
            }
            unsigned v = u16(e + 8);
            return v >= 1 && v <= 8 ? (int)v : 1;
        }
    }
    return 1;
}

// The source pixels that one output pixel averages along one axis, with
// their weights: an area average when the picture shrinks, linear between
// the two nearest when it grows.
struct Taps
{
    int first = 0;
    std::vector<float> w;
};

std::vector<Taps> taps(int src, int dst)
{
    std::vector<Taps> out(dst);
    double scale = (double)src / dst;
    for (int o = 0; o < dst; o++) {
        Taps& t = out[o];
        if (scale >= 1) {
            double a = o * scale, b = (o + 1) * scale;
            int i0 = (int)std::floor(a);
            int i1 = std::min(src, (int)std::ceil(b));
            t.first = i0;
            for (int i = i0; i < i1; i++) {
                double lo = std::max(a, (double)i), hi = std::min(b, (double)i + 1);
                t.w.push_back((float)((hi - lo) / scale));
            }
        } else {
            double c = (o + 0.5) * scale - 0.5;
            int i0   = (int)std::floor(c);
            float f  = (float)(c - i0);
            int a = std::clamp(i0, 0, src - 1), b = std::clamp(i0 + 1, 0, src - 1);
            t.first = a;
            t.w     = a == b ? std::vector<float>{ 1.f } : std::vector<float>{ 1.f - f, f };
        }
    }
    return out;
}

void put(void* ctx, void* data, int size)
{
    auto* v = static_cast<std::vector<unsigned char>*>(ctx);
    v->insert(v->end(), static_cast<unsigned char*>(data), static_cast<unsigned char*>(data) + size);
}
}

std::string problem(const std::vector<unsigned char>& data)
{
    if (data.size() > kMaxBytes) {
        return std::to_string(data.size()) + " bytes, more than the " + std::to_string(kMaxBytes) +
               " an icon may have";
    }
    if (data.size() < 2 || data[0] != 0xFF || data[1] != 0xD8) {
        return "not a JPEG file";
    }
    size_t i = 2;
    while (i + 4 <= data.size()) {
        if (data[i] != 0xFF) {
            return "a broken JPEG (no marker at byte " + std::to_string(i) + ")";
        }
        unsigned m = data[i + 1];
        if (m == 0xFF) {
            i += 1;
            continue;
        }
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        if (m == 0xD9 || m == 0xDA) {
            break;
        }
        size_t n = (size_t)data[i + 2] << 8 | data[i + 3];
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (m != 0xC0) {
                char hex[8];
                std::snprintf(hex, sizeof hex, "%02x", m);
                bool progressive = m == 0xC2 || m == 0xC6 || m == 0xCA || m == 0xCE;
                return std::string("not a baseline JPEG (frame type 0x") + hex +
                       (progressive ? ", progressive" : "") + ")";
            }
            if (i + 10 > data.size()) {
                return "a broken JPEG (frame header cut off)";
            }
            unsigned bits  = data[i + 4];
            unsigned h     = (unsigned)data[i + 5] << 8 | data[i + 6];
            unsigned w     = (unsigned)data[i + 7] << 8 | data[i + 8];
            unsigned comps = data[i + 9];
            if (w != (unsigned)kSide || h != (unsigned)kSide) {
                return std::to_string(w) + "x" + std::to_string(h) + ", not 256x256";
            }
            if (bits != 8) {
                return "a " + std::to_string(bits) + "-bit JPEG, not 8-bit";
            }
            if (comps != 3) {
                return comps == 1 ? "grayscale, not colour (YCbCr)"
                                  : std::to_string(comps) + " colour components, not colour (YCbCr)";
            }
            if (i + 19 > data.size()) {
                return "a broken JPEG (frame header cut off)";
            }
            unsigned y = data[i + 11];
            if (data[i + 14] != 0x11 || data[i + 17] != 0x11 ||
                (y != 0x11 && y != 0x21 && y != 0x12 && y != 0x22)) {
                return "a JPEG with unusual colour sampling";
            }
            return "";
        }
        i += 2 + n;
    }
    return "a JPEG without a frame header";
}

int orientation(const std::vector<unsigned char>& d)
{
    if (d.size() < 4 || d[0] != 0xFF || d[1] != 0xD8) {
        return 1;
    }
    size_t i = 2;
    while (i + 4 <= d.size()) {
        if (d[i] != 0xFF) {
            return 1;
        }
        unsigned m = d[i + 1];
        if (m == 0xFF) {
            i += 1;
            continue;
        }
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        if (m == 0xD9 || m == 0xDA) {
            return 1;
        }
        size_t n = (size_t)d[i + 2] << 8 | d[i + 3];
        if (n < 2 || i + 2 + n > d.size()) {
            return 1;
        }
        if (m == 0xE1 && n >= 2 + 6 && std::memcmp(&d[i + 4], "Exif\0\0", 6) == 0) {
            return exifOrientation(&d[i + 10], n - 8);
        }
        i += 2 + n;
    }
    return 1;
}

bool hasMetadata(const std::vector<unsigned char>& d)
{
    size_t i = 2;
    while (i + 4 <= d.size()) {
        unsigned m = d[i + 1];
        if (d[i] != 0xFF || m == 0xD9 || m == 0xDA) {
            return false;
        }
        if (m == 0xFF) {
            i += 1;
            continue;
        }
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        if ((m >= 0xE1 && m <= 0xEF) || m == 0xFE) {
            return true;
        }
        i += 2 + ((size_t)d[i + 2] << 8 | d[i + 3]);
    }
    return false;
}

std::vector<unsigned char> convert(const std::vector<unsigned char>& in, std::string& why)
{
    int w = 0, h = 0, n = 0;
    if (in.empty() || in.size() > (size_t)INT_MAX ||
        !stbi_info_from_memory(in.data(), (int)in.size(), &w, &h, &n)) {
        why = std::string("not a picture this app reads (") +
              (in.empty() ? "an empty file" : stbi_failure_reason()) + ")";
        return {};
    }
    if ((long long)w * h > kMaxPixels) {
        why = std::to_string(w) + "x" + std::to_string(h) + " pixels, more than this app converts";
        return {};
    }
    // Gray and colour pictures come as RGB, those with transparency as RGBA.
    int ch = n == 2 || n == 4 ? 4 : 3;
    std::unique_ptr<unsigned char, void (*)(void*)> px(
        stbi_load_from_memory(in.data(), (int)in.size(), &w, &h, &n, ch), stbi_image_free);
    if (!px) {
        why = std::string("a picture that does not decode (") + stbi_failure_reason() + ")";
        return {};
    }
    // Upright: the size it shows at and, for a pixel of that, the stored one.
    int o  = orientation(in);
    bool t = o >= 5;
    int dw = t ? h : w, dh = t ? w : h;
    auto at = [&](int x, int y) -> const unsigned char* {
        int sx = x, sy = y;
        switch (o) {
        case 2: sx = w - 1 - x; break;
        case 3: sx = w - 1 - x; sy = h - 1 - y; break;
        case 4: sy = h - 1 - y; break;
        case 5: sx = y; sy = x; break;
        case 6: sx = y; sy = h - 1 - x; break;
        case 7: sx = w - 1 - y; sy = h - 1 - x; break;
        case 8: sx = w - 1 - y; sy = x; break;
        default: break;
        }
        return px.get() + ((size_t)sy * w + sx) * ch;
    };
    // The middle square, as the magick line pack-game.py suggests crops.
    int side = std::min(dw, dh), ox = (dw - side) / 2, oy = (dh - side) / 2;
    auto sample = [&](int x, int y, float out[3]) {
        const unsigned char* p = at(ox + x, oy + y);
        float a = ch == 4 ? p[3] / 255.f : 1.f;
        for (int c = 0; c < 3; c++) {
            out[c] = p[c] * a + 255.f * (1.f - a);
        }
    };
    std::vector<Taps> tp = taps(side, kSide);
    // Across first (every row of the square to 256 wide), then down.
    std::vector<float> row((size_t)side * kSide * 3);
    for (int y = 0; y < side; y++) {
        for (int x = 0; x < kSide; x++) {
            float acc[3] = { 0, 0, 0 }, s[3];
            for (size_t k = 0; k < tp[x].w.size(); k++) {
                sample(tp[x].first + (int)k, y, s);
                for (int c = 0; c < 3; c++) {
                    acc[c] += s[c] * tp[x].w[k];
                }
            }
            std::copy(acc, acc + 3, &row[((size_t)y * kSide + x) * 3]);
        }
    }
    std::vector<unsigned char> rgb((size_t)kSide * kSide * 3);
    for (int y = 0; y < kSide; y++) {
        for (int x = 0; x < kSide; x++) {
            for (int c = 0; c < 3; c++) {
                float acc = 0;
                for (size_t k = 0; k < tp[y].w.size(); k++) {
                    acc += row[((size_t)(tp[y].first + (int)k) * kSide + x) * 3 + c] * tp[y].w[k];
                }
                rgb[((size_t)y * kSide + x) * 3 + c] =
                    (unsigned char)std::lround(std::clamp(acc, 0.f, 255.f));
            }
        }
    }
    // stb writes baseline JPEGs, at quality 90 and below with 4:2:0 colour
    // subsampling: the structure of the icons known to show on the console.
    for (int q : { 90, 85, 80, 70, 60, 50, 40 }) {
        std::vector<unsigned char> jpg;
        if (!stbi_write_jpg_to_func(put, &jpg, kSide, kSide, 3, rgb.data(), q)) {
            why = "the JPEG could not be written";
            return {};
        }
        if (jpg.size() <= kMaxBytes) {
            return jpg;
        }
    }
    why = "no JPEG of it fits in 128 KiB";
    return {};
}

namespace
{
namespace fs = std::filesystem;

fs::path u8(const std::string& s)
{
#if defined(_WIN32) && defined(__cpp_char8_t)
    return fs::path(std::u8string(s.begin(), s.end()));
#else
    return fs::u8path(s);
#endif
}

std::string str(const fs::path& p)
{
#if defined(__cpp_char8_t)
    auto s = p.u8string();
    return std::string(s.begin(), s.end());
#else
    return p.u8string();
#endif
}

// <folder>-<16 hex digits>.jpg: a conversion of the folder's icon.
bool conversionOf(const std::string& name, const std::string& folder)
{
    size_t n = folder.size();
    if (name.size() != n + 1 + 16 + 4 || name.compare(0, n, folder) != 0 || name[n] != '-' ||
        name.compare(n + 17, 4, ".jpg") != 0) {
        return false;
    }
    for (size_t i = n + 1; i < n + 17; i++) {
        if (!std::isxdigit((unsigned char)name[i])) {
            return false;
        }
    }
    return true;
}
}

std::string fileFor(const std::string& path, const std::string& dir, const std::string& folder,
                    const std::string& keep, std::string& why)
{
    std::ifstream f(u8(path), std::ios::binary);
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)),
                                    std::istreambuf_iterator<char>());
    if (!f.is_open() || f.bad()) {
        why = "cannot read " + path;
        return "";
    }
    // Kept as it is only when it is already built like Nintendo's own icons,
    // metadata included: EXIF (which also carries the orientation), XMP or
    // an ICC profile can make the console show a placeholder (hacBrewPack's
    // README), so such a file is converted, which writes plain JFIF.
    if (problem(data).empty() && !hasMetadata(data)) {
        return path;
    }
    std::string reason;
    std::vector<unsigned char> jpg = convert(data, reason);
    if (jpg.empty()) {
        why = path + ": " + reason;
        return "";
    }
    // Named by its contents: a new icon is a new file, which the title
    // builder and the app's preview see as changed.
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char b : jpg) {
        h = (h ^ b) * 1099511628211ULL;
    }
    char name[24];
    std::snprintf(name, sizeof name, "-%016llx.jpg", (unsigned long long)h);
    std::error_code ec;
    fs::create_directories(u8(dir), ec);
    fs::path out = u8(dir) / u8(folder + name);
    fs::path tmp = out;
    tmp += ".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        o.write(reinterpret_cast<const char*>(jpg.data()), (std::streamsize)jpg.size());
        o.close();
        if (!o) {
            fs::remove(tmp, ec);
            why = "cannot write " + str(out);
            return "";
        }
    }
    fs::rename(tmp, out, ec);
    if (ec) {
        fs::remove(tmp, ec);
        why = "cannot write " + str(out);
        return "";
    }
    fs::path kept = keep.empty() ? fs::path() : u8(keep).lexically_normal();
    for (fs::directory_iterator it(u8(dir), ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (conversionOf(str(p.filename()), folder) && p.filename() != out.filename() &&
            p.lexically_normal() != kept) {
            std::error_code rm;
            fs::remove(p, rm);
        }
    }
    return str(out);
}
}
