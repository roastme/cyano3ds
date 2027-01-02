#include "picture.hpp"

#include "citrogx/render.hpp"
#include "device.hpp"
#include "pica_parts.hpp" // unpack()

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace citrogx::host {

std::uint32_t lcdPlace(); // In device.cpp. Zero before the first picture.

Picture draw(const std::function<void()>& scene, unsigned pictures) {
    beginStep(pictures);
    scene();
    endStep();
    finish();
    return stopped() ? Picture{} : lcd();
}

namespace {

// A row in memory is a column on the LCD. It starts at the bottom.
template <class F> Picture turned(unsigned width, unsigned height, F&& read) {
    const pica::Memory& m = *memory();
    const unsigned s = m.scale();
    Picture p{width * s, height * s, {}};
    p.pixels.resize(std::size_t(p.width) * p.height * 4);
    for (unsigned y = 0; y < p.height; ++y) {
        const unsigned up = p.height - 1 - y;
        for (unsigned x = 0; x < p.width; ++x) {
            read(m, x % s * s + up % s, up / s, x / s, p.at(x, y));
        }
    }
    return p;
}

} // namespace

Picture lcd() {
    const std::uint32_t place = lcdPlace();
    if (!place) {
        return {};
    }
    constexpr unsigned kWidth = device::kScreenWidth, kHeight = device::kScreenHeight;
    return turned(kWidth, kHeight,
                  [&](const pica::Memory& m, unsigned plane, unsigned x, unsigned y, std::uint8_t* to) {
                      std::uint8_t bgr[3];
                      m.load(plane, place + (y * kHeight + x) * 3, bgr, 3);
                      to[0] = bgr[2], to[1] = bgr[1], to[2] = bgr[0], to[3] = 255;
                  });
}

Picture buffer(std::uint32_t address, unsigned width, unsigned height, unsigned format,
               unsigned rowWidth) {
    if (!memory() || format > 4) {
        return {};
    }
    const unsigned bytes = pica::bitsPerPixel(format) / 8;
    return turned(width, height,
                  [&](const pica::Memory& m, unsigned plane, unsigned x, unsigned y, std::uint8_t* to) {
                      const unsigned texel =
                          (y / 8 * (rowWidth / 8) + x / 8) * 64 + pica::mortonIndex(x % 8, y % 8);
                      std::uint8_t raw[4]{};
                      m.load(plane, address + texel * bytes, raw, bytes);
                      const pica::Color c = pica::unpack(format, raw);
                      to[0] = c.r, to[1] = c.g, to[2] = c.b, to[3] = c.a;
                  });
}

Difference compare(const Picture& a, const Picture& b, unsigned limit) {
    if (a.width != b.width || a.height != b.height || !a) {
        return {255, 255, 1};
    }
    Difference d;
    std::uint64_t sum = 0, above = 0;
    for (std::size_t i = 0; i < a.pixels.size(); i += 4) {
        unsigned worst = 0;
        for (unsigned c = 0; c < 3; ++c) {
            const unsigned one = unsigned(std::abs(int(a.pixels[i + c]) - int(b.pixels[i + c])));
            sum += one;
            worst = std::max(worst, one);
        }
        d.most = std::max(d.most, worst);
        above += worst > limit;
    }
    const double count = double(a.pixels.size() / 4);
    d.mean = double(sum) / (3 * count), d.share = double(above) / count;
    return d;
}

// ---- PNG ----

namespace {

using Bytes = std::vector<std::uint8_t>;

void big(Bytes& out, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(std::uint8_t(v >> shift));
    }
}
std::uint32_t crc(const std::uint8_t* p, std::size_t size) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
            }
            t[n] = c;
        }
        return t;
    }();
    std::uint32_t c = ~0u;
    while (size--) {
        c = table[(c ^ *p++) & 255] ^ c >> 8;
    }
    return ~c;
}
void chunk(Bytes& out, const char* name, const Bytes& data) {
    big(out, std::uint32_t(data.size()));
    const std::size_t start = out.size();
    out.insert(out.end(), name, name + 4);
    out.insert(out.end(), data.begin(), data.end());
    big(out, crc(&out[start], out.size() - start));
}

} // namespace

bool writePng(const char* path, const Picture& picture) {
    if (!picture) {
        return false;
    }
    Bytes rows; // Each row starts with filter type zero.
    for (unsigned y = 0; y < picture.height; ++y) {
        rows.push_back(0);
        const auto* row = picture.at(0, y);
        rows.insert(rows.end(), row, row + std::size_t(picture.width) * 4);
    }
    constexpr std::size_t kBlock = 65535;
    Bytes packed{0x78, 0x01};
    for (std::size_t i = 0; i < rows.size(); i += kBlock) {
        const std::size_t n = std::min(kBlock, rows.size() - i);
        const std::uint8_t head[5]{i + n == rows.size(), std::uint8_t(n), std::uint8_t(n >> 8),
                                   std::uint8_t(~n), std::uint8_t(~n >> 8)};
        packed.insert(packed.end(), head, head + 5);
        packed.insert(packed.end(), rows.begin() + long(i), rows.begin() + long(i + n));
    }
    std::uint32_t low = 1, high = 0; // Adler-32
    for (const std::uint8_t b : rows) {
        low = (low + b) % 65521, high = (high + low) % 65521;
    }
    big(packed, high << 16 | low);

    Bytes header;
    big(header, picture.width), big(header, picture.height);
    header.insert(header.end(), {8, 6, 0, 0, 0}); // Eight bits, RGBA.
    Bytes file{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    chunk(file, "IHDR", header);
    chunk(file, "IDAT", packed);
    chunk(file, "IEND", {});
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> out(std::fopen(path, "wb"), std::fclose);
    return out && std::fwrite(file.data(), 1, file.size(), out.get()) == file.size() &&
           std::fflush(out.get()) == 0;
}

} // namespace citrogx::host
