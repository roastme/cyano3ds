// Memory, registers, command lists and the jobs of the fill and transfer engines.
#include "pica_parts.hpp"

namespace pica {

unsigned bitsPerPixel(unsigned format) {
    constexpr u8 bits[]{32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    return format < std::size(bits) ? bits[format] : 0;
}
unsigned mortonIndex(unsigned x, unsigned y) {
    const auto spread = [](unsigned v) { return (v & 1) | (v & 2) << 1 | (v & 4) << 2; };
    return spread(x) | spread(y) << 1;
}

// ---- Memory ----

void Memory::map(u32 address, void* bytes, u32 size) {
    blocks_.push_back({address, size, static_cast<u8*>(bytes)});
}
u8* Memory::find(u32 address, u32 size) const {
    for (const Block& b : blocks_) {
        if (address >= b.address && address - b.address <= b.size &&
            size <= b.size - (address - b.address)) {
            return b.bytes + (address - b.address);
        }
    }
    return nullptr;
}
u8* Memory::extra(unsigned plane, const u8* at, bool make) const {
    const auto page = reinterpret_cast<std::uintptr_t>(at) / kPage;
    const auto offset = reinterpret_cast<std::uintptr_t>(at) % kPage;
    auto found = pages_.find(page);
    if (found == pages_.end()) {
        if (!make) {
            return nullptr;
        }
        auto bytes = std::make_unique<u8[]>(std::size_t(kPage) * (planes() - 1));
        const u8* first = at - offset;
        for (unsigned p = 0; p + 1 < planes(); ++p) {
            // The block may start or end inside the page. Copy only mapped bytes.
            for (const Block& b : blocks_) {
                const u8* low = std::max<const u8*>(first, b.bytes);
                const u8* high = std::min<const u8*>(first + kPage, b.bytes + b.size);
                if (low < high) {
                    std::memcpy(bytes.get() + std::size_t(p) * kPage + (low - first), low,
                                std::size_t(high - low));
                }
            }
        }
        found = pages_.emplace(page, std::move(bytes)).first;
    }
    return found->second.get() + std::size_t(plane - 1) * kPage + offset;
}
unsigned Memory::scaleAt(u32 address) const {
    for (const Range& r : plain_) {
        if (address - r.address < r.size) {
            return 1;
        }
    }
    return scale_;
}
bool Memory::fine(u32 address) const {
    const u8* at = scaleAt(address) > 1 ? find(address, 1) : nullptr;
    return at && pages_.count(reinterpret_cast<std::uintptr_t>(at) / kPage);
}
void Memory::load(unsigned plane, u32 address, void* to, u32 size) const {
    const u8* at = find(address, size);
    if (!at) {
        std::memset(to, 0, size);
        return;
    }
    if (!plane || scaleAt(address) == 1) {
        std::memcpy(to, at, size);
        return;
    }
    auto* out = static_cast<u8*>(to);
    while (size) {
        const u32 part = std::min(size, u32(kPage - reinterpret_cast<std::uintptr_t>(at) % kPage));
        const u8* from = extra(plane, at, false);
        std::memcpy(out, from ? from : at, part);
        out += part, at += part, size -= part;
    }
}
void Memory::store(unsigned plane, u32 address, const void* from, u32 size) {
    u8* at = find(address, size);
    if (!at) {
        return;
    }
    if (scaleAt(address) == 1) {
        if (!plane) { // The other planes have no place here.
            std::memcpy(at, from, size);
        }
        return;
    }
    const auto* in = static_cast<const u8*>(from);
    while (size) {
        const u32 part = std::min(size, u32(kPage - reinterpret_cast<std::uintptr_t>(at) % kPage));
        u8* to = extra(std::max(plane, 1u), at, true); // Make the page before the first change.
        std::memcpy(plane ? to : at, in, part);
        in += part, at += part, size -= part;
    }
}
void Memory::storeSame(u32 address, const void* from, u32 size) {
    if (u8* at = find(address, size); at && !fine(address)) {
        std::memcpy(at, from, size);
        return;
    }
    for (unsigned plane = 0; plane < planes(); ++plane) {
        store(plane, address, from, size);
    }
}
void Memory::dropFine() {
    pages_.clear();
}

// ---- Reports ----

namespace {
void note(std::vector<std::string>& list, const char* line) {
    if (std::find(list.begin(), list.end(), line) == list.end()) {
        list.emplace_back(line);
    }
}
} // namespace

void Gpu::lacks(const char* what) {
    note(missing_, what);
}
void Gpu::breaks(const char* rule) {
    note(broken_, rule);
}

// A change stays in the list until the pixel cache is in memory and the texture cache is empty.
void Gpu::changed(u32 address, u32 size, bool flushed) {
    const auto same = [&](const Change& c) { return c.address == address; };
    changes_.erase(std::remove_if(changes_.begin(), changes_.end(), same), changes_.end());
    changes_.push_back({address, size, flushed, false});
}
void Gpu::flushTargets() {
    for (Change& c : changes_) {
        c.flushed = true;
    }
}
void Gpu::forgetTexels() {
    noTexels_ = true;
    for (Change& c : changes_) {
        c.forgotten = true;
    }
}

// ---- Command lists ----

bool Gpu::list(u32 address, u32 bytes) {
    const u8* at = memory_.find(address, bytes);
    if (!at || bytes % 4) {
        return false;
    }
    std::vector<u32> words(bytes / 4);
    std::memcpy(words.data(), at, bytes);
    list(words.data(), words.size());
    return true;
}
void Gpu::list(const u32* words, std::size_t count) {
    for (std::size_t i = 0; i + 1 < count;) {
        const u32 head = words[i + 1];
        const unsigned number = head & 0xFFFF, mask = head >> 16 & 15, more = head >> 20 & 255;
        const bool next = head >> 31;
        write(number, words[i], mask);
        for (unsigned k = 0; k < more && i + 2 + k < count; ++k) {
            write(next ? number + k + 1 : number, words[i + 2 + k], mask);
        }
        i += 2 + more + (more & 1);
    }
}

void Gpu::write(unsigned number, u32 value, unsigned mask) {
    if (number >= kRegisters) {
        return;
    }
    u32 bits = 0;
    for (unsigned b = 0; b < 4; ++b) {
        bits |= (mask >> b & 1) ? 255u << 8 * b : 0u;
    }
    value = registers_[number] = (registers_[number] & ~bits) | (value & bits);
    if (!mask) {
        return;
    }

    if (number >= UniformData && number < UniformData + 8) {
        packet_[packed_++] = value;
        const u32 index = registers_[UniformIndex];
        const bool whole = index >> 31;
        if (packed_ < (whole ? 4u : 3u)) {
            return;
        }
        packed_ = 0;
        auto& row = uniforms_[std::min(index & 127, 95u)];
        if (whole) { // Four 32-bit floats: w, z, y, x.
            for (unsigned c = 0; c < 4; ++c) {
                row[3 - c] = shorten(fromBits(packet_[c]));
            }
        } else { // Four 24-bit floats in three words.
            row[3] = float24(packet_[0] >> 8);
            row[2] = float24((packet_[0] & 255) << 16 | packet_[1] >> 16);
            row[1] = float24((packet_[1] & 0xFFFF) << 8 | packet_[2] >> 24);
            row[0] = float24(packet_[2] & 0xFFFFFF);
        }
        registers_[UniformIndex] = (index & 0x80000000u) | ((index & 127) + 1);
        return;
    }
    if (number >= CodeData && number < CodeData + 8) {
        code_[registers_[CodeIndex]++ & 4095] = value;
        return;
    }
    if (number >= DescriptorData && number < DescriptorData + 8) {
        descriptors_[registers_[DescriptorIndex]++ & 127] = value;
        return;
    }
    if (number >= FogData && number < FogData + 8) {
        fog_[registers_[FogIndex]++ & 127] = value;
        return;
    }
    if (number >= FixedData && number < FixedData + 3) {
        packet_[fixedPacked_++] = value;
        if (fixedPacked_ < 3) {
            return;
        }
        fixedPacked_ = 0;
        float row[4]{float24(packet_[2] & 0xFFFFFF),
                     float24((packet_[1] & 0xFFFF) << 8 | packet_[2] >> 24),
                     float24((packet_[0] & 255) << 16 | packet_[1] >> 16), float24(packet_[0] >> 8)};
        const unsigned index = registers_[FixedIndex] & 15;
        if (index == 15) {
            immediate(row);
        } else {
            std::copy(row, row + 4, fixed_[index]);
            registers_[FixedIndex] = index + 1;
        }
        return;
    }
    switch (number) {
    case UniformIndex:
        packed_ = 0;
        break;
    case FixedIndex:
        fixedPacked_ = 0;
        pending_.clear();
        break;
    case PrimitiveRestart:
        held_ = 0, odd_ = false;
        break;
    case FlushPixels:
        if (value & 1) {
            flushTargets();
        }
        break;
    case TextureUnits:
        if (mask & 4 && value >> 16 & 1) {
            forgetTexels();
        }
        registers_[TextureUnits] &= ~(1u << 16); // A command, not a state.
        break;
    case DrawArrays:
    case DrawElements:
        if (value & 1) {
            draw(number == DrawElements);
        }
        break;
    case 0x23C:
    case 0x23D:
        lacks("a jump between command lists");
        break;
    default:
        break;
    }
}

void Gpu::setProgram(const u32* code, unsigned words, const u32* descriptors, unsigned count) {
    std::copy(code, code + std::min<std::size_t>(words, code_.size()), code_.begin());
    std::copy(descriptors, descriptors + std::min<std::size_t>(count, descriptors_.size()),
              descriptors_.begin());
}

// ---- Fill, transfer and copy ----

bool Gpu::job(const u32 (&words)[8]) {
    switch (words[0] & 255) {
    case 1:
        return list(words[1], words[2]);
    case 2:
        if (words[1]) {
            fill(words[1], words[3], words[2], words[7]);
        }
        if (words[4]) {
            fill(words[4], words[6], words[5], words[7] >> 16);
        }
        return true;
    case 3:
        transfer(words[1], words[2], words[3], words[4], words[5]);
        return true;
    case 4:
        copy(words[1], words[2], words[3], words[4], words[5]);
        return true;
    default:
        return (words[0] & 255) == 5; // A cache flush has no effect here.
    }
}

void Gpu::fill(u32 start, u32 end, u32 value, u32 control) {
    changed(start, end - start, true);
    const unsigned bytes = (control >> 8 & 3) + 2;
    for (unsigned plane = 0; plane < memory_.planes(); ++plane) {
        for (u32 at = start; at + bytes <= end; at += bytes) {
            memory_.store(plane, at, &value, bytes);
        }
    }
}

void Gpu::copy(u32 from, u32 to, u32 bytes, u32 fromLine, u32 toLine) {
    const u32 fromWidth = (fromLine & 0xFFFF) * 16, fromGap = (fromLine >> 16) * 16,
              toWidth = (toLine & 0xFFFF) * 16, toGap = (toLine >> 16) * 16;
    changed(to, toWidth ? bytes / toWidth * (toWidth + toGap) : bytes, true);
    u32 a = from, b = to, inA = 0, inB = 0;
    for (u32 done = 0; done < bytes; done += 16) {
        u8 line[16];
        if (memory_.fine(a)) {
            for (unsigned plane = 0; plane < memory_.planes(); ++plane) {
                memory_.load(plane, a, line, sizeof line);
                memory_.store(plane, b, line, sizeof line);
            }
        } else {
            memory_.load(0, a, line, sizeof line);
            memory_.storeSame(b, line, sizeof line);
        }
        a += 16, b += 16, inA += 16, inB += 16;
        if (fromWidth && inA == fromWidth) {
            a += fromGap, inA = 0;
        }
        if (toWidth && inB == toWidth) {
            b += toGap, inB = 0;
        }
    }
}

void Gpu::transfer(u32 from, u32 to, u32 size, u32 toSize, u32 flags) {
    const u32 width = size & 0xFFFF, toWidth = toSize & 0xFFFF, toHeight = toSize >> 16;
    const bool turn = flags & 1, fromLinear = flags >> 1 & 1, keepsTiles = flags >> 5 & 1;
    const unsigned input = kTransferFormat[flags >> 8 & 7], output = kTransferFormat[flags >> 12 & 7],
                   half = flags >> 24 & 3;
    const bool toTiled = fromLinear != keepsTiles, fromTiled = !fromLinear;
    const u32 across = half ? 2 : 1, down = half == 2 ? 2 : 1;
    const unsigned scale = memory_.scale();
    const auto read = [&](u32 x, u32 y) { // Samples from the first row in memory.
        const u32 px = x / scale, py = y / scale,
                  n = fromTiled ? tiledPixel(px, py, width) : py * width + px;
        u8 bytes[4]{};
        memory_.load(y % scale * scale + x % scale, from + n * kTargetBytes[input], bytes,
                     kTargetBytes[input]);
        return unpack(input, bytes);
    };
    const u32 rows = toHeight / down, columns = toWidth / across;
    changed(to, rows * columns * kTargetBytes[output], true);
    for (u32 y = 0; y < rows * scale; ++y) {
        for (u32 x = 0; x < columns * scale; ++x) {
            int sum[4]{};
            for (u32 j = 0; j < down; ++j) {
                for (u32 i = 0; i < across; ++i) {
                    const Color c = read(x * across + i, y * down + j);
                    sum[0] += c.r, sum[1] += c.g, sum[2] += c.b, sum[3] += c.a;
                }
            }
            const int n = int(down * across);
            const Color c{u8(sum[0] / n), u8(sum[1] / n), u8(sum[2] / n), u8(sum[3] / n)};
            const u32 row = turn ? rows * scale - 1 - y : y, px = x / scale, py = row / scale;
            const u32 place = toTiled ? tiledPixel(px, py, columns) : py * columns + px;
            u8 bytes[4];
            pack(output, c, bytes);
            memory_.store(row % scale * scale + x % scale, to + place * kTargetBytes[output], bytes,
                          kTargetBytes[output]);
        }
    }
}

} // namespace pica
