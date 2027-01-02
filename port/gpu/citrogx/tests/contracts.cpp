#include <citrogx/hand.hpp>
#include <citrogx/native_format.h>
#include <citrogx/parameters.hpp>
#include <citrogx/render.hpp>

#include "matrix.hpp"
#include "record.hpp"
#include "words.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <type_traits>

namespace {
namespace gx = citrogx;

#define CHECK(condition)                                                                               \
    do {                                                                                               \
        if (!(condition)) {                                                                            \
            std::fprintf(stderr, "%s:%d: %s failed\n", __func__, __LINE__, #condition);                \
            return false;                                                                              \
        }                                                                                              \
    } while (false)

bool stepMemoryGrowsFromBothEnds() {
    alignas(32) std::uint8_t memory[128]{};
    gx::Record record;
    record.place(memory, sizeof memory);
    CHECK(record.bytes(1) == memory);
    CHECK(record.vertexBytes(33) == memory + 64);
    CHECK(record.bytes(9) == memory + 8);
    CHECK(record.vertexBytes(1) == memory + 32);
    CHECK(record.recordSize() == 24 && record.vertexSize() == 96);
    CHECK(record.bytes(8) == memory + 24);
    CHECK(record.vertexStart() == memory + record.recordSize());
    CHECK(!record.bytes(1) && !record.vertexBytes(1));
    CHECK(record.lost == 2);
    return true;
}

bool failedAllocationsLeaveSpaceAvailable() {
    alignas(32) std::uint8_t memory[64]{};
    gx::Record record;
    record.place(memory, sizeof memory);
    for (std::size_t size : {std::size_t{0}, std::size_t{65}, SIZE_MAX}) {
        CHECK(!record.bytes(size));
        CHECK(!record.vertexBytes(size));
    }
    CHECK(record.lost == 6);
    CHECK(record.vertexBytes(32) == memory + 32);
    CHECK(record.bytes(32) == memory);
    return true;
}

bool rewindPreservesStorageAndReplacesTail() {
    alignas(32) std::uint8_t memory[256]{};
    gx::Record record;
    record.place(memory, sizeof memory);
    auto* start = record.end();
    auto* camera = record.add<gx::CameraEntry>(gx::Kind::Camera);
    CHECK(camera && record.first == camera && camera->kind == gx::Kind::Camera);
    auto* mark = record.end();
    auto* draw = record.add<gx::BatchEntry>(gx::Kind::Batch);
    CHECK(draw && camera->next == draw && !record.isLast(camera));
    draw->vertices = record.vertexBytes(3 * sizeof(gx::PlainVertex));
    CHECK(draw->vertices && record.isLast(draw));
    const auto used = record.recordSize();
    record.cut(mark);
    CHECK(record.recordSize() == used && record.vertexSize() == 64);
    CHECK(record.isLast(camera) && !camera->next);
    auto* copy = record.add<gx::CopyEntry>(gx::Kind::Copy);
    CHECK(copy && camera->next == copy && !copy->next && record.isLast(copy));
    record.cut(start);
    CHECK(!record.first && record.end() == start);
    return true;
}

bool fullRecordKeepsLastDrawUntilReset() {
    alignas(32) std::uint8_t memory[64]{};
    gx::Record record;
    record.place(memory, sizeof memory);
    auto* entry = record.add<gx::ViewportEntry>(gx::Kind::Viewport);
    CHECK(entry && record.vertexBytes(32));
    CHECK(!record.add<gx::BatchEntry>(gx::Kind::Batch));
    CHECK(record.lost == 1 && record.isLast(entry) && !entry->next);
    record.clear = 0xff;
    record.questions = 1;
    record.empty();
    CHECK(!record.first && record.end() == &record.first);
    CHECK(!record.lost && !record.clear && !record.questions);
    CHECK(!record.recordSize() && !record.vertexSize());
    CHECK(record.vertexBytes(sizeof memory) == memory);
    return true;
}

bool nearMatrix(const gx::Matrix& actual, const gx::Matrix& expected) {
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 4; ++col) {
            CHECK(std::fabs(actual.m[row][col] - expected.m[row][col]) < 1e-5f);
        }
    }
    return true;
}

bool affineProductAppliesRightTransformFirst() {
    const gx::Matrix a{{{0, -1, 0, 4}, {1, 0, 0, 5}, {0, 0, 1, 6}}};
    const gx::Matrix b{{{2, 1, 0, 3}, {0, 3, 0, 2}, {0, 0, -2, 1}}};
    const auto m = gx::product(a, b);
    const float point[]{1, 2, 3};
    float result[3]{};
    gx::apply(m, point, result);
    CHECK(result[0] == -4 && result[1] == 12 && result[2] == 1);
    gx::Matrix inverse{};
    CHECK(gx::inverse(m, inverse));
    CHECK(nearMatrix(gx::product(m, inverse), gx::kUnit));
    CHECK(nearMatrix(gx::product(inverse, m), gx::kUnit));
    return true;
}

bool singularInverseLeavesOutputIntact() {
    const gx::Matrix singular{{{1, 2, 3, 4}, {2, 4, 6, 8}, {0, 0, 1, 2}}};
    auto out = gx::kUnit;
    CHECK(!gx::inverse(singular, out));
    CHECK(nearMatrix(out, gx::kUnit));
    return true;
}

bool poseMidpointRestoresScaleAndPreservesShear() {
    const gx::Matrix a{{{2, 0, 0, 0}, {0, 2, 0, 0}, {0, 0, -2, 0}}};
    const gx::Matrix b{{{0, -2, 0, 6}, {2, 0, 0, 4}, {0, 0, -2, 2}}};
    const float s = std::sqrt(2.f);
    CHECK(nearMatrix(gx::middlePose(a, b), {{{s, -s, 0, 3}, {s, s, 0, 2}, {0, 0, -2, 1}}}));
    auto shear = gx::kUnit;
    shear.m[0][1] = 2;
    auto expected = gx::kUnit;
    expected.m[0][1] = 1;
    CHECK(nearMatrix(gx::middlePose(gx::kUnit, shear), expected));
    return true;
}

bool viewMidpointUsesWorldSpaceEye() {
    const gx::Matrix view{{{0, -1, 0, 0}, {1, 0, 0, -4}, {0, 0, 1, 0}}};
    const float s = std::sqrt(.5f);
    CHECK(nearMatrix(gx::halfwayView(gx::kUnit, view),
                     {{{s, -s, 0, -2 * s}, {s, s, 0, -2 * s}, {0, 0, 1, 0}}}));
    const gx::Matrix opposite{{{-1, 0, 0, 2}, {0, 1, 0, 0}, {0, 0, -1, 0}}};
    CHECK(nearMatrix(gx::halfwayView(gx::kUnit, opposite), opposite));
    CHECK(nearMatrix(gx::middlePose(gx::kUnit, opposite), gx::kUnit));
    return true;
}

bool movementTruncatesAndRejectsInvalidAxes() {
    const auto m = gx::movement(1.99f, -1.99f, 999.96875f);
    CHECK(m.x == 63 && m.y == -63 && m.z == 31999 && m.zero == 0);
    for (float bad : {1000.f, -1000.f, std::numeric_limits<float>::infinity(),
                      std::numeric_limits<float>::quiet_NaN()}) {
        const auto stopped = gx::movement(1, bad, 2);
        CHECK(!stopped.x && !stopped.y && !stopped.z && !stopped.zero);
    }
    return true;
}

bool registerRunsPadToEvenWords() {
    gx::u32 buffer[12];
    std::fill_n(buffer, 12, 0xffffffff);
    gx::Words words(buffer, buffer + 12);
    const gx::u32 values[]{10, 20, 30};
    words.run(0x40, nullptr, 0);
    words.copy(nullptr, 0);
    words.rows(0, 0, nullptr);
    words.matrices(0, 0, nullptr);
    CHECK(!words.size() && words.room(12) && !words.room(13));
    words.one(0x123, 7, 5);
    words.run(0x40, values, 2);
    words.run(0x80, values, 3);
    CHECK(words.room(2) && !words.room(3));
    words.copy(values, 2);
    constexpr gx::u32 expected[]{7, 0x00050123, 10, 0x801f0040, 20, 0, 10, 0x802f0080, 20, 30, 10, 20};
    CHECK(words.size() == 12 && !words.room(1));
    CHECK(std::equal(std::begin(expected), std::end(expected), buffer));
    return true;
}

bool finalizeAlignsToSixteenBytes() {
    for (unsigned prefix : {0u, 2u}) {
        gx::u32 buffer[5]{0, 0, 0, 0, 42};
        gx::Words words(buffer, buffer + 4);
        if (prefix) {
            words.one(0x40, 1);
        }
        words.finish();
        CHECK(words.size() == 4 && buffer[4] == 42);
        for (unsigned i = prefix; i < 4; i += 2) {
            CHECK(buffer[i] == 0x12345678 && buffer[i + 1] == 0x000f0010);
        }
    }
    return true;
}

bool uniformRowsUseWzyxOrder() {
    constexpr float rows[][4]{{1, 2, 3, 4}, {-1, -2, -3, -4}};
    gx::u32 buffer[12];
    std::fill_n(buffer, 12, 0xffffffff);
    gx::Words words(buffer, buffer + 12);
    words.rows(5, 2, rows);
    constexpr gx::u32 expected[]{0x80000005, 0x000f02c0, 0x40800000, 0x007f02c1, 0x40400000, 0x40000000,
                                 0x3f800000, 0xc0800000, 0xc0400000, 0xc0000000, 0xbf800000, 0};
    CHECK(words.size() == 12 && std::equal(std::begin(expected), std::end(expected), buffer));
    return true;
}

bool fullPaletteMatchesContiguousUpload() {
    constexpr unsigned count = gx::native::kGroupMatrices;
    float rows[3 * count][4]{};
    const float (*matrices[count])[4];
    for (unsigned i = 0; i < count; ++i) {
        matrices[i] = rows + 3 * i;
        for (unsigned j = 0; j < 12; ++j) {
            rows[i * 3 + j / 4][j % 4] = float(12 * i + j);
        }
    }
    std::array<gx::u32, 12 * count + 4> a{}, b{};
    gx::Words palette(a.data(), a.data() + a.size());
    gx::Words contiguous(b.data(), b.data() + b.size());
    palette.matrices(0, count, matrices);
    contiguous.rows(0, 3 * count, rows);
    CHECK(palette.size() == a.size() && contiguous.size() == b.size());
    CHECK(a == b);
    return true;
}

bool picaFloatsEncodeSignFractionAndRange() {
    CHECK(gx::float24(-1.5f) == 0xbf8000 && gx::float31(-1.5f) == 0x5fc00000);
    CHECK(gx::float24(0x1p-80f) == 0 && gx::float31(-0.f) == 0x40000000);
    CHECK(gx::float24(-0x1p80f) == 0xff0000 && gx::float31(0x1p80f) == 0x3f800000);
    return true;
}

bool textureFormatsAndRelativeOffsets() {
    constexpr unsigned bits[]{32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    for (unsigned i = 0; i < std::size(bits); ++i) {
        CHECK(gx::native::bitsPerPixel(gx::native::PixelFormat(i)) == bits[i]);
    }
    CHECK(gx::native::bitsPerPixel(gx::native::PixelFormat(255)) == 0);
    gx::native::Image images[3]{};
    images[1].data = sizeof(gx::native::Image);
    CHECK(gx::pixelsOf(&images[1]) == &images[2]);
    images[1].data = -int(sizeof(gx::native::Image));
    CHECK(gx::pixelsOf(&images[1]) == &images[0]);
    return true;
}

bool mortonTilesCoverEachTexelOnce() {
    CHECK(gx::native::texelIndex(5, 2, 32) == 25);
    CHECK(gx::native::texelIndex(8, 0, 32) == 64);
    CHECK(gx::native::texelIndex(0, 8, 32) == 256);
    std::array<bool, 32 * 16> seen{};
    for (unsigned y = 0; y < 16; ++y) {
        for (unsigned x = 0; x < 32; ++x) {
            const auto index = gx::native::texelIndex(x, y, 32);
            CHECK(index < seen.size() && !seen[index]);
            seen[index] = true;
        }
    }
    return true;
}

bool materialParametersClampWrapAndRejectForwardReads() {
    using namespace citrogx::native;
    Registers colors{};
    colors.color[0][0] = -1;
    colors.color[0][1] = 300;
    colors.fog[2] = 99;
    Look look{};
    look.derivedCount = 6;
    look.derived[0] = {P_Zero, P_One, P_Eighth + 4, P_Zero, 0, 0, 0, 0};
    look.derived[1] = {P_Derived, P_Zero, P_Zero, P_One, 1, 1, 0, 0};
    look.derived[2] = {P_One, P_Zero, P_Zero, P_Zero, 1, 0, 1, 0};
    look.derived[3] = {P_Sum + 1, P_Zero, P_Zero, P_One, 0, 0, 0, 0};
    look.derived[4] = {P_Derived + 5, P_Zero, P_Zero, P_One, 0, 0, 0, 0};
    look.derived[5] = {P_One, P_Zero, P_Zero, P_Zero, 0, 3, 0, 0};
    std::uint8_t values[P_Count];
    std::fill_n(values, P_Count, 42);
    parametersOf(look, colors, values);
    CHECK(values[P_Color] == 255 && values[P_Color + 1] == 44);
    CHECK(values[P_Sum] == 0 && values[P_Sum + 1] == 255);
    CHECK(values[P_Fog + 2] == 99 && values[P_Fog + 3] == 255);
    CHECK(values[P_Derived] == 128 && values[P_Derived + 1] == 254);
    CHECK(values[P_Derived + 2] == 1 && values[P_Derived + 3] == 255);
    for (unsigned i = P_Derived + 4; i < P_Sum; ++i) {
        CHECK(values[i] == 0);
    }
    return true;
}

template <gx::hand::Stage... stages>
concept ConstantLook =
    requires { typename std::integral_constant<unsigned, gx::hand::look({stages...}).stageCount>; };

bool materialRejectsIllegalStagesAtCompileTime() {
    using namespace citrogx::hand;
    constexpr Stage plain{keep(Raster), keep(Raster)};
    constexpr Stage buffer{keep(Start), keep(Before)};
    constexpr Stage threeReads{mix(Image0, Image1, Raster), keep(Raster)};
    CHECK((ConstantLook<threeReads, buffer>));
    CHECK(!ConstantLook<buffer>);
    CHECK((!ConstantLook<plain, threeReads>));
    CHECK((ConstantLook<plain, plain, plain, plain, plain, plain>));
    CHECK((!ConstantLook<plain, plain, plain, plain, plain, plain, plain>));
    return true;
}

bool materialRejectsInvalidIndices() {
    using namespace citrogx::hand;
    auto material = look({{keep(Raster), keep(Raster)}});
    CHECK(gx::native::validLook(material));
    CHECK(!gx::native::validLook(look({{keep(Start), keep(Raster)}})));
    CHECK(!gx::native::validLook(from(material, 3, gx::native::Generator::Texture0)));
    CHECK(!gx::native::validLook(from(material, 1, gx::native::Generator::Texture0, true)));
    material.stage[0].constant[2] = gx::native::P_Count;
    CHECK(!gx::native::validLook(material));
    material.stage[0].constant[2] = gx::native::P_Zero;
    material.stageCount = 7;
    CHECK(!gx::native::validLook(material));
    material.stageCount = 1;
    material.select[0] = 5;
    CHECK(!gx::native::validLook(material));
    return true;
}

bool materialStagesSelectTexturesAndFog() {
    using namespace citrogx::hand;
    constexpr auto alpha = keep(Raster);
    constexpr auto base =
        look({{times(Image1, Raster), alpha}, {keep(Before), alpha}, {add(Before, Kept), alpha}}, K0);
    constexpr auto material = fogged(keeping(base, 0));
    CHECK(material.stageCount == 4 && material.bufferUpdate == 0x11);
    CHECK(material.bufferColor[3] == K0[3]);
    CHECK(material.unit[1] == 1 && material.coordinate[1].generator == gx::native::Generator::Texture0);
    CHECK(material.unit[0] == gx::native::U_FogRamp && material.unit[2] == gx::native::U_None);
    CHECK(material.coordinate[0].generator == gx::native::Generator::Fog);
    CHECK(material.stage[0].source == 4 && material.stage[0].combiner == 1);
    CHECK(material.stage[3].source == 0x0fff03fe && material.stage[3].operand == 0x200);
    CHECK(material.stage[3].constant[0] == gx::native::P_Fog);
    CHECK(keeping(base, 1).bufferUpdate == 0);
    CHECK(parameters(gx::native::P_Count - 3) == Nothing && all(gx::native::P_Count) == Nothing);
    return true;
}

bool pixelStateSeparatesColorAlphaAndDepth() {
    using namespace citrogx::hand;
    constexpr auto opaque = pixels(Opaque, DepthWritten, gx::native::Cull::Back);
    constexpr auto over = pixels(Over, NoDepth);
    constexpr auto separate = pixels(Over, Added, DepthTested);
    CHECK(opaque.blend == 0x00010000 && opaque.depth == 0x1f71 && opaque.cull == 1);
    CHECK(over.blend == 0x76760000 && over.depth == 0x700);
    CHECK(separate.blend == 0x11760000 && separate.depth == 0xf71);
    CHECK(unseen(DepthWritten).depth == 0x1071);
    constexpr auto color = keep(Raster);
    static constexpr auto flat = look({{color, color}});
    constexpr auto draw = marked(surface(flat, opaque), gx::Marks::Set, 7);
    CHECK(draw.look == &flat && draw.pixel == opaque);
    CHECK(draw.channel[0] == gx::native::ChannelVertexMaterial && draw.channel[1] == draw.channel[0]);
    CHECK(draw.marks == gx::Marks::Set && draw.mark == 7);
    return true;
}
} // namespace

int main() {
    unsigned failures = 0;
#define RUN(test)                                                                                      \
    do {                                                                                               \
        const bool passed = test();                                                                    \
        std::printf("%s %s\n", passed ? "PASS" : "FAIL", #test);                                       \
        failures += !passed;                                                                           \
    } while (false)
    RUN(stepMemoryGrowsFromBothEnds);
    RUN(failedAllocationsLeaveSpaceAvailable);
    RUN(rewindPreservesStorageAndReplacesTail);
    RUN(fullRecordKeepsLastDrawUntilReset);
    RUN(affineProductAppliesRightTransformFirst);
    RUN(singularInverseLeavesOutputIntact);
    RUN(poseMidpointRestoresScaleAndPreservesShear);
    RUN(viewMidpointUsesWorldSpaceEye);
    RUN(movementTruncatesAndRejectsInvalidAxes);
    RUN(registerRunsPadToEvenWords);
    RUN(finalizeAlignsToSixteenBytes);
    RUN(uniformRowsUseWzyxOrder);
    RUN(fullPaletteMatchesContiguousUpload);
    RUN(picaFloatsEncodeSignFractionAndRange);
    RUN(textureFormatsAndRelativeOffsets);
    RUN(mortonTilesCoverEachTexelOnce);
    RUN(materialParametersClampWrapAndRejectForwardReads);
    RUN(materialRejectsIllegalStagesAtCompileTime);
    RUN(materialRejectsInvalidIndices);
    RUN(materialStagesSelectTexturesAndFog);
    RUN(pixelStateSeparatesColorAlphaAndDepth);
    return failures ? 1 : 0;
}
