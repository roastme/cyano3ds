// Read a DVLB file and write its programs as register commands. See "SHBIN" on 3dbrew.
#include "3ds.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <vector>

namespace {

namespace reg {
enum : unsigned {
    OutputCount = 0x04F,
    OutputMap = 0x050,
    CodeEnd = 0x2BF,
    Bools = 0x2B0,
    Integers = 0x2B1,
    Entry = 0x2BA,
    OutputMask = 0x2BD,
    UniformIndex = 0x2C0,
    UniformData = 0x2C1,
    CodeIndex = 0x2CB,
    CodeData = 0x2CC,
    DescriptorIndex = 0x2D5,
    DescriptorData = 0x2D6,
};
}

enum ConstantType : u16 { Bool, Bytes, Floats };

u32 wordAt(const u8* p) {
    u32 v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

// The first vertex slot of each output type: position, quaternion, color, texture 0, texture 0 W,
// texture 1, texture 2, unused, view.
constexpr u8 kSlot[]{0, 4, 8, 12, 16, 14, 22, 31, 18};
constexpr u32 kNoSlot = 0x1F;

u32 *gWords, gRoom, gUsed;

void command(unsigned number, const u32* values, unsigned count) {
    const unsigned words = count + 1 + (~count & 1); // Commands have an even length.
    if (!count || gRoom - gUsed < words) {
        gUsed = gRoom + 1; // The caller compares the count with the room.
        return;
    }
    u32* out = gWords + gUsed;
    out[0] = values[0];
    out[1] = number | 15u << 16 | (count - 1) << 20;
    std::copy(values + 1, values + count, out + 2);
    if (~count & 1) {
        out[count + 1] = 0;
    }
    gUsed += words;
}
void command(unsigned number, u32 value) {
    command(number, &value, 1);
}
// Send a table through one data register. A command holds at most 256 values.
void table(unsigned index, unsigned data, const std::vector<u32>& values) {
    constexpr std::size_t kMost = 128;
    command(index, 0);
    for (std::size_t i = 0; i < values.size(); i += kMost) {
        command(data, values.data() + i, unsigned(std::min(kMost, values.size() - i)));
    }
}

void constants(const DVLE_s& e) {
    u32 on = 0;
    for (u32 i = 0; i < e.constTableSize; ++i) {
        const DVLE_constEntry_s& c = e.constTableData[i];
        if (c.type == Bool) {
            on |= (c.data[0] & 1) << c.id;
        } else if (c.type == Bytes) {
            command(reg::Integers + c.id, c.data[0]);
        } else if (c.type == Floats) {
            // Four 24-bit floats in three words. W comes first.
            const u32 packed[3]{c.data[3] << 8 | (c.data[2] >> 16 & 255),
                                c.data[2] << 16 | (c.data[1] >> 8 & 0xFFFF),
                                c.data[1] << 24 | (c.data[0] & 0xFFFFFF)};
            command(reg::UniformIndex, c.id);
            command(reg::UniformData, packed, 3);
        }
    }
    command(reg::Bools, 0x7FFF0000 | on);
}

// Each map word gives the slots of the four components of one output register.
void outputs(const DVLE_s& e) {
    u32 map[16], mask = 0;
    std::fill(std::begin(map), std::end(map), kNoSlot * 0x01010101u);
    for (u32 i = 0; i < e.outTableSize; ++i) {
        const DVLE_outEntry_s& o = e.outTableData[i];
        if (o.regID >= std::size(map) || o.type >= std::size(kSlot)) {
            continue;
        }
        mask |= 1u << o.regID;
        u32 slot = kSlot[o.type];
        for (unsigned c = 0; c < 4; ++c) {
            if (o.mask >> c & 1) {
                map[o.regID] = (map[o.regID] & ~(255u << 8 * c)) | slot++ << 8 * c;
            }
        }
    }
    unsigned used = 0;
    for (unsigned r = 0; r < std::size(map); ++r) {
        if (mask >> r & 1) {
            command(reg::OutputMap + used++, map[r]);
        }
    }
    command(reg::OutputCount, used);
    command(reg::OutputMask, mask);
}

} // namespace

DVLB_s* DVLB_ParseFile(u32* file, u32 size) {
    auto* bytes = reinterpret_cast<u8*>(file);
    const auto inside = [&](u32 at, u32 need) { return at <= size && need <= size - at; };
    if (!inside(0, 8) || std::memcmp(bytes, "DVLB", 4)) {
        return nullptr;
    }
    const u32 count = wordAt(bytes + 4);
    if (count > size / 4 || !inside(8 + 4 * count, 0x28)) {
        return nullptr;
    }
    const u32 program = 8 + 4 * count;
    const u8* p = bytes + program;
    if (std::memcmp(p, "DVLP", 4)) {
        return nullptr;
    }
    const auto words = [](u8* at) { return reinterpret_cast<u32*>(at); };
    auto* all = new DVLB_s{};
    all->numDVLE = count;
    all->DVLP = {wordAt(p + 12), words(bytes + program + wordAt(p + 8)), wordAt(p + 20),
                 words(bytes + program + wordAt(p + 16))};
    all->DVLE = new DVLE_s[count]{};
    bool good = inside(program + wordAt(p + 8), all->DVLP.codeSize * 4) &&
                inside(program + wordAt(p + 16), all->DVLP.opdescSize * 8);
    for (u32 i = 0; i < count && good; ++i) {
        const u32 at = wordAt(bytes + 8 + 4 * i);
        if (!inside(at, 0x40) || std::memcmp(bytes + at, "DVLE", 4)) {
            good = false;
            break;
        }
        u8* e = bytes + at;
        all->DVLE[i] = {&all->DVLP,
                        wordAt(e + 0x08),
                        wordAt(e + 0x0C),
                        wordAt(e + 0x1C),
                        reinterpret_cast<DVLE_constEntry_s*>(e + wordAt(e + 0x18)),
                        wordAt(e + 0x2C),
                        reinterpret_cast<DVLE_outEntry_s*>(e + wordAt(e + 0x28))};
        good = inside(at + wordAt(e + 0x18), wordAt(e + 0x1C) * sizeof(DVLE_constEntry_s)) &&
               inside(at + wordAt(e + 0x28), wordAt(e + 0x2C) * sizeof(DVLE_outEntry_s));
    }
    if (!good) {
        DVLB_Free(all);
        return nullptr;
    }
    return all;
}
void DVLB_Free(DVLB_s* file) {
    if (file) {
        delete[] file->DVLE;
        delete file;
    }
}

Result shaderProgramInit(shaderProgram_s* program) {
    *program = {};
    return 0;
}
Result shaderProgramSetVsh(shaderProgram_s* program, DVLE_s* entry) {
    program->vertexShader = entry;
    return entry ? 0 : -1;
}
Result shaderProgramFree(shaderProgram_s*) {
    return 0;
}
// Write only the registers that the software PICA200 reads.
Result shaderProgramUse(shaderProgram_s* program) {
    if (!program->vertexShader || !gWords) {
        return -1;
    }
    const DVLE_s& e = *program->vertexShader;
    const DVLP_s& code = *e.dvlp;
    table(reg::CodeIndex, reg::CodeData, {code.codeData, code.codeData + code.codeSize});
    command(reg::CodeEnd, 1);
    std::vector<u32> descriptors(code.opdescSize);
    for (u32 i = 0; i < code.opdescSize; ++i) {
        descriptors[i] = code.opcdescData[2 * i];
    }
    table(reg::DescriptorIndex, reg::DescriptorData, descriptors);
    constants(e);
    outputs(e);
    command(reg::Entry, 0x7FFF0000 | (e.mainOffset & 0xFFFF));
    return gUsed > gRoom ? -1 : 0;
}

void GPUCMD_SetBuffer(u32* words, u32 size, u32 offset) {
    gWords = words, gRoom = size, gUsed = offset;
}
void GPUCMD_GetBuffer(u32** words, u32* size, u32* offset) {
    if (words) {
        *words = gWords;
    }
    if (size) {
        *size = gRoom;
    }
    if (offset) {
        *offset = gUsed;
    }
}
