// Use little-endian records. Unless specified, byte offsets start at the file base.
// Zero indicates an absent optional record. Keep GPU data in aligned linear memory.
// Validate counts, indices and ranges before passing records to the renderer.
#ifndef CITROGX_NATIVE_FORMAT_H
#define CITROGX_NATIVE_FORMAT_H

#include <cstddef>
#include <cstdint>

namespace citrogx::native {

constexpr std::uint32_t kModelMagic = 0x4C444D57; // "WMDL"
constexpr std::uint32_t kTableMagic = 0x4C42544D; // "MTBL"
constexpr std::uint16_t kVersion = 3;
constexpr unsigned kGpuAlign = 128; // Byte alignment for file data, vertices, indices and pixels.

// PICA200 TEXUNITn_TYPE values. The renderer uses the value of L8 and L4 as alpha too.
enum class PixelFormat : std::uint8_t {
    RGBA8,
    RGB8,
    RGBA5551,
    RGB565,
    RGBA4,
    LA8,
    HILO8,
    L8,
    A8,
    LA4,
    L4,
    A4,
    ETC1,
    ETC1A4
};
// Return zero for an unknown format.
constexpr unsigned bitsPerPixel(PixelFormat f) {
    constexpr std::uint8_t bits[]{32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    return unsigned(f) < sizeof(bits) / sizeof(bits[0]) ? bits[unsigned(f)] : 0;
}

enum ImageFlag : std::uint8_t {
    ImageFrame = 1,    // Sample a picture selected by Image::picture.
    ImageWholeS = 2,   // Use the full stored width for texture coordinates.
    ImageWholeT = 4,   // Use the full stored height for texture coordinates.
    ImageTiles = 8,    // CPU tiles. Each 8 x 8 block becomes a 4 x 4 premultiplied RGBA8 tile.
    ImageNumbers = 16, // CPU data. One byte per texel in top-down row order.
    ImageBlended = 32, // Enable mipmap blending with minFilter 4 or 5.
};

// The first row in memory lies at t = 1 and the last row at t = 0. Keep a small picture at s = 0 and
// t = 0. Fill the rest of the stored size with copies of its edge texels.
struct Image {
    PixelFormat format;
    std::uint8_t alpha;                 // 0 opaque, 1 binary, 2 smooth.
    std::uint16_t width, height;        // Logical dimensions in texels.
    std::uint8_t wrapS, wrapT;          // 0 clamp, 1 repeat, 2 mirror.
    std::uint8_t widthLog2, heightLog2; // Log2 of each stored dimension, from 3 to 10.
    std::uint8_t flags;
    std::uint8_t picture;   // For ImageFrame, use a citrogx::Copy value or citrogx::kOwnPicture.
    std::uint32_t dataSize; // Total bytes for all levels.
    std::uint32_t reserved1;
    std::uint8_t minFilter,
        magFilter; // 0 nearest, 1 linear. Minification also accepts 2 to 5 for mipmaps.
    std::uint8_t minLevel, maxLevel; // LOD limits in eighths of a level.
    std::uint8_t levels;
    std::uint8_t halved;    // 1 if the first level has half the logical dimensions.
    std::int16_t levelBias; // LOD bias in hundredths of a level.
    std::int32_t data;      // Signed pixel offset in bytes from this Image.
};
static_assert(sizeof(Image) == 0x20 && offsetof(Image, width) == 2 && offsetof(Image, wrapS) == 6 &&
              offsetof(Image, data) == 0x1C);

// Return the texel index in 8 x 8 Morton tiles. Row 0 is the first row in memory. Use the stored
// width in texels.
constexpr unsigned texelIndex(unsigned column, unsigned row, unsigned width) {
    constexpr auto spread = [](unsigned v) { return (v & 1) | (v & 2) << 1 | (v & 4) << 2; };
    return ((row >> 3) * (width >> 3) + (column >> 3)) * 64 +
           (spread(column & 7) | spread(row & 7) << 1);
}

// Parameter indices for RGBA constants and derived values.
enum Parameter : std::uint8_t {
    P_Zero = 0,
    P_One = 1,       // 255
    P_Eighth = 1,    // Add n from 1 to 7 for a value of 32 * n.
    P_Color = 12,    // Low bytes of C0 to C2 in RGBA order.
    P_Konst = 24,    // K0 to K3 in RGBA order.
    P_Fog = 40,      // Fog RGB and alpha 255.
    P_Material = 44, // Material RGBA.
    P_Ambient = 48,
    P_Derived = 52, // Results in Look::derived order.
    P_Sum = 64,     // C0 to C2 saturated to unsigned bytes.
    P_Count = 76
};

// Compute (d +/- mix(a, b, c)) * 2^scale. Clamp or wrap the result to a byte.
struct Derived {
    std::uint8_t a, b, c, d; // Use base parameters or earlier derived results.
    std::uint8_t subtract;
    std::uint8_t scale; // 0 x1, 1 x2, 2 x4
    std::uint8_t wrap;  // Nonzero keeps the low byte.
    std::uint8_t reserved;
};

struct LookStage {
    std::uint32_t source, operand, combiner, scale; // TEXENVn_SOURCE, _OPERAND, _COMBINER, _SCALE
    std::uint8_t constant[4];                       // RGBA parameter indices for TEXENVn_COLOR.
};

enum UnitImage : std::uint8_t {
    U_Material = 0,   // Add the material image index (0 to 7).
    U_FogRamp = 0x40, // Alpha increases from 0 to 1 along S.
    U_None = 0xFF
};

enum class Generator : std::uint8_t {
    None,
    Texture0,
    Texture1, // Transform the first or second vertex UV pair.
    Position,
    Normal, // Use the material joint unless the surface or pose overrides it.
    Light,  // Red and green components of the lit color.
    Fog,    // Fog factor from the eye-space distance.
    Constant,
    Screen,  // Project a frame image on unit 0 for unlit batches. UV0 offsets the sample.
    Texture2 // Unit 2 uses the second pair in the four-component UV attribute.
};

struct LookCoordinate {
    Generator generator;
    std::uint8_t matrix;     // Material texture matrix index, or 0xFF for none.
    std::uint8_t projective; // Divide by the third row on unit 0.
    std::uint8_t source;     // Source coordinate index.
};

enum LookFlag : std::uint16_t {
    LookLit = 1, // Material uses lit RGB.
    LookLitAlpha = 2,
    LookFogInPrimary = 4, // Store fog in primary alpha.
    LookAlphaDropped = 8, // Omit the alpha result.
    LookWarp = 16,        // An image distorts a texture coordinate.
    LookApproximate = 32, // The look approximates the source material.
    LookFogless = 64,     // No stage applies fog.
};

// Use up to three units, six stages and twelve derived parameters.
// Interpolate each primary component between low and high with the selected channel.
struct Look {
    std::uint8_t stageCount;
    std::uint8_t derivedCount;
    std::uint16_t flags;
    std::uint8_t unit[3];      // UnitImage
    std::uint8_t bufferUpdate; // Bits 0 to 3 update RGB from stages 0 to 3. Bits 4 to 7 update alpha.
    LookCoordinate coordinate[3]; // One entry per unit.
    std::uint8_t low[4], high[4]; // RGBA parameter indices.
    std::uint8_t select[4];       // 0 to 3 select RGBA. 4 selects high.
    std::uint8_t bufferColor[4];  // Parameter indices for the initial buffer color.
    LookStage stage[6];
    Derived derived[12];
};
static_assert(sizeof(LookStage) == 20 && sizeof(Look) == 4 + 4 + 12 + 16 + 120 + 96);

// Check parameter table indices before the renderer reads a look.
constexpr bool validLook(const Look& look) {
    if (look.stageCount > 6 || look.derivedCount > 12) {
        return false;
    }
    for (unsigned c = 0; c < 4; ++c) {
        if (look.low[c] >= P_Count || look.high[c] >= P_Count || look.bufferColor[c] >= P_Count ||
            look.select[c] > 4) {
            return false;
        }
    }
    for (unsigned i = 0; i < look.stageCount; ++i) {
        for (auto parameter : look.stage[i].constant) {
            if (parameter >= P_Count) {
                return false;
            }
        }
    }
    return true;
}

// PICA200 fragment and culling registers.
struct PixelState {
    std::uint32_t alphaTest; // FRAGOP_ALPHA_TEST
    std::uint32_t operation; // COLOR_OPERATION
    std::uint32_t blend;     // BLEND_FUNC
    std::uint32_t logic;     // LOGIC_OP
    std::uint32_t depth;     // DEPTH_COLOR_MASK
    std::uint32_t cull;      // FACECULLING_CONFIG
    constexpr bool operator==(const PixelState&) const = default;
};
enum class Compare : std::uint32_t {
    Never,
    Always,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual
};
enum class Factor : std::uint32_t {
    Zero,
    One,
    Source,
    OneMinusSource,
    Destination,
    OneMinusDestination,
    SourceAlpha,
    OneMinusSourceAlpha,
    DestinationAlpha,
    OneMinusDestinationAlpha
};
// Front faces wind clockwise. Skip draws with Cull::Both before submission.
enum class Cull : std::uint32_t { None = 0, Back = 1, Front = 2, Both = 3 };
constexpr std::uint32_t kBlending = 0x00E40100; // Select BLEND_FUNC instead of LOGIC_OP.
constexpr std::uint32_t kWriteColor = 0x700, kWriteAlpha = 0x800,
                        kWriteDepth = 0x1000; // In PixelState::depth
constexpr std::uint32_t blendWord(Factor source, Factor destination, Factor alphaSource,
                                  Factor alphaDestination) {
    return std::uint32_t(source) << 16 | std::uint32_t(destination) << 20 |
           std::uint32_t(alphaSource) << 24 |
           std::uint32_t(alphaDestination) << 28; // Use addition for RGB and alpha.
}
constexpr std::uint32_t blendWord(Factor source, Factor destination) {
    return blendWord(source, destination, source, destination);
}
constexpr std::uint32_t kNoBlend = blendWord(Factor::One, Factor::Zero);
// Write source RGB and zero alpha when all color channels are enabled.
constexpr std::uint32_t kCover = blendWord(Factor::One, Factor::Zero, Factor::Zero, Factor::Zero);
// Depth decreases from 1 at the near plane to 0 at the far plane.
constexpr std::uint32_t depthWord(Compare compare, std::uint32_t writes) {
    return 1u | std::uint32_t(compare) << 4 | writes;
}
constexpr std::uint32_t alphaWord(Compare compare, unsigned reference) {
    return compare == Compare::Always ? 0x10u : 1u | std::uint32_t(compare) << 4 | reference << 8;
}

struct Fog {
    std::uint8_t type, adjust;
    std::uint16_t center;
    float start, end, nearZ, farZ;
    std::uint8_t color[4];
    std::uint16_t table[10];
};
static_assert(sizeof(Fog) == 0x2C);

struct TextureMatrix {
    std::uint8_t projection, info, pad[2];
    float center[3];
    float scaleS, scaleT;
    std::int16_t rotation, pad2;
    float translateS, translateT;
    float effect[4][4];
};
static_assert(sizeof(TextureMatrix) == 0x64);

// Surface lighting uses the ambient register even when ChannelVertexAmbient is set.
enum ChannelBit : std::uint16_t {
    ChannelLit = 1,
    ChannelVertexMaterial = 2,
    ChannelVertexAmbient = 4,
    ChannelLight0 = 0x100, // Shift left by n to enable light n on a lit channel.
};

enum DepthBit : std::uint8_t { // The low three bits hold Compare.
    DepthTest = 8,
    DepthWrite = 16,
};

struct WarpMatrix {
    float value[2][3];
    std::int8_t exponent;
    std::int8_t pad[3];
};

struct Material {
    std::uint32_t look;      // Look offset.
    std::uint32_t shortLook; // Optional look without the final stage.
    std::uint8_t mode;       // 1 opaque, 2 alpha tested, 4 translucent
    std::uint8_t stageCount; // Source stage count.
    std::uint8_t coordinateCount;
    std::uint8_t channelCount;
    std::uint8_t hasFog;
    std::uint8_t hidden;     // Both sides culled
    std::uint8_t depthState; // Compare and DepthBit flags.
    std::uint8_t blendState; // Source factor in the low nibble, destination factor in the high nibble.
    std::uint8_t konstSelect[8]; // Constant selection per source stage.
    std::uint8_t materialColor[4], ambientColor[4];
    std::uint16_t channel[4]; // ChannelBit masks for RGB0, alpha0, RGB1 and alpha1.
    std::int16_t color[4][4]; // C0 to C2 and initial result.
    std::uint8_t konst[4][4];
    std::uint16_t image[8];  // Image indices. 0xFFFF indicates no image.
    std::uint32_t matrix[8]; // TextureMatrix offsets.
    PixelState pixel;
    std::uint8_t warpImage, warpCoordinate, warpScaleS, warpScaleT;
    std::uint32_t warpMatrix; // Offset of up to three WarpMatrix records.
    Fog fog;
};
static_assert(sizeof(Material) == 8 + 8 + 8 + 8 + 8 + 32 + 16 + 16 + 32 + 24 + 4 + 4 + 0x2C);

// Start with three position floats. Append optional attributes in this order.
// Use four signed shorts for slot 1, then UV pairs and four RGBA bytes.
// Store each UV pair as signed shorts unless its float flag is set.
enum ShapeFlag : std::uint16_t {
    ShapeNormal = 1, // Slot 1 holds the normal in XYZ.
    ShapeSkin = 2,   // Slot 1 W holds three times the group matrix index.
    ShapeTexture0 = 4,
    ShapeTexture0Float = 8,
    ShapeTexture1 = 16,
    ShapeTexture1Float = 32,
    ShapeColor = 64,
    ShapeTexture2 = 256, // Pack two UV pairs in attribute 3. Also set ShapeTexture1.
    ShapeMovement = 128, // For batches, use slot 1 for Movement instead of normals or skinning.
};
constexpr unsigned kNormalOne = 16384; // Fixed-point scale for normals.
constexpr unsigned kMovementOne = 32;  // Fixed-point scale for displacement.

struct Shape {
    std::uint8_t matrixKind; // 0 rigid, 1 billboard, 2 Y-axis billboard, 3 multiple matrices.
    std::uint8_t stride;
    std::uint16_t flags;
    float radius;
    float low[3], high[3];  // Source bounds.
    std::uint32_t vertices; // Vertex data offset.
    std::uint32_t vertexCount;
    std::uint32_t indices; // Offset of 16-bit indices. Use three per triangle.
    std::uint32_t indexCount;
    std::uint16_t firstGroup, groupCount;
    float textureStep[2];  // Multiply stored UV components by these factors.
    std::uint32_t sources; // Optional SourceIndex array offset, one per vertex.
    float origin[3];       // Local origin for rigid vertex positions.
    float extent[3];       // Bounding box half-size. Zero for multiple matrices.
    std::uint16_t firstCluster, clusterCount;
    std::uint16_t joint; // Material joint index.
    std::uint16_t reserved;
};
static_assert(sizeof(Shape) == 96);

// Use contiguous index ranges for culling. Omit clusters for a single range.
struct Cluster {
    std::uint32_t firstIndex, indexCount;
    float center[3], extent[3]; // Center relative to Shape::origin and half-size.
};
constexpr unsigned kClusterTriangles = 96;

struct SourceIndex {
    std::uint16_t position, normal;
}; // Source array indices.

// Draw this index range with up to kGroupMatrices matrices.
struct Group {
    std::uint32_t firstIndex, indexCount;
    std::uint16_t firstMatrix, matrixCount; // Range in Model::matrixTable.
};
constexpr unsigned kGroupMatrices = 20;

struct Joint {
    std::uint16_t kind;
    std::uint8_t noParentScale, pad;
    float scale[3];
    std::int16_t rotation[3], pad2;
    float translation[3];
    float radius;
    float low[3], high[3];
};
static_assert(sizeof(Joint) == 64);

struct Model {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t flags; // Source load flags for scaling.
    std::uint32_t size;
    std::uint32_t packetCount, positionCount, normalCount;
    std::uint16_t jointCount, shapeCount, materialCount, imageCount;
    std::uint16_t drawMatrixCount, rigidMatrixCount, envelopeCount, locked;
    std::uint32_t hierarchy; // Pairs of 16-bit kind and index. Kind 0 ends the list.
    std::uint32_t joints;
    std::uint32_t jointNames;        // Name tables retain big-endian encoding.
    std::uint32_t drawMatrixKinds;   // One byte each. 1 selects a weighted matrix.
    std::uint32_t drawMatrixNumbers; // 16-bit joint or envelope indices.
    std::uint32_t envelopeSizes;     // u8 each
    std::uint32_t envelopeJoints;    // u16
    std::uint32_t envelopeWeights;   // float
    std::uint32_t inverseBind;       // 12 floats per joint.
    std::uint32_t shapes, groups;
    std::uint32_t matrixTable; // 16-bit pose indices. Joint matrices precede envelope matrices.
    std::uint32_t clusters;
    std::uint32_t materials;
    std::uint32_t materialIds; // Equal 16-bit IDs refer to the same material.
    std::uint32_t materialNames;
    std::uint32_t images; // Contiguous Image records.
    std::uint32_t imageNames;
    std::uint32_t positions, normals; // Optional source arrays of three floats per element.
    std::uint32_t gpuStart;           // Start of vertex, index and pixel data.
};

// Alternate material and image table for a model.
struct Table {
    std::uint32_t magic;
    std::uint16_t version, reserved;
    std::uint32_t size;
    std::uint16_t materialCount, imageCount;
    std::uint32_t materials, materialIds, materialNames, images, imageNames, gpuStart;
};

// Store named models and images. Each model has one shape and no material.
constexpr std::uint32_t kPartsMagic = 0x54525057; // "WPRT"
struct Parts {
    std::uint32_t magic;
    std::uint16_t version, count;
    std::uint32_t size, reserved;
};
struct Part { // Parts::count entries follow the header.
    char name[28];
    std::uint32_t offset; // File offset in bytes. Align to kGpuAlign.
};
static_assert(sizeof(Part) == 32);

} // namespace citrogx::native

#endif // CITROGX_NATIVE_FORMAT_H
