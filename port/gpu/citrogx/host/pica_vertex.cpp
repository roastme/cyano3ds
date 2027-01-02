// Vertex fetch, vertex programs and primitive assembly.
#include "pica_parts.hpp"

namespace pica {

// Run the vertex program for one vertex. The flow stack follows the instruction set on 3dbrew.
void Gpu::run(const float (&input)[16][4], Vertex& out) {
    struct Frame {
        unsigned end, back, repeat, step, start;
    };
    Frame stack[16];
    unsigned depth = 0;
    float temporary[16][4]{}, output[16][4]{};
    int address[2]{}, loop = 0;
    bool flag[2]{};
    const u32 bools = registers_[Bools] & 0xFFFF;
    unsigned pc = registers_[VertexEntry] & 0xFFFF;

    const auto call = [&](unsigned start, unsigned length, unsigned back, unsigned repeat,
                          unsigned step) {
        if (depth < 16) {
            stack[depth++] = {start + length, back, repeat, step, start};
        }
        pc = start;
    };
    for (unsigned guard = 0; guard < 65536; ++guard) {
        while (depth && pc == stack[depth - 1].end) {
            Frame& f = stack[depth - 1];
            loop += int(f.step);
            if (f.repeat) {
                --f.repeat;
                pc = f.start;
                break;
            }
            pc = f.back;
            --depth;
        }
        const u32 word = code_[pc & 4095];
        const unsigned op = word >> 26;
        ++counters_.instructions;
        if (op == 0x22) {
            break;
        }

        if (op < 0x20 || op >= 0x2E) { // Arithmetic
            const bool mad = op >= 0x30, compare = op == 0x2E || op == 0x2F,
                       swapped = mad ? op < 0x38 : op >= 0x18 && op < 0x20;
            const u32 how = descriptors_[mad ? word & 31 : word & 127];
            const unsigned index = mad ? word >> 22 & 3 : word >> 19 & 3;
            const int offset = !index ? 0 : index == 3 ? loop : address[index - 1];
            const auto read = [&](unsigned number, unsigned which, bool indexed, float (&to)[4]) {
                const float* from;
                if (number < 16) {
                    from = input[number];
                } else if (number < 32) {
                    from = temporary[number - 16];
                } else {
                    static constexpr float ones[4]{1, 1, 1, 1};
                    const int row = int(number) - 32 + (indexed ? offset : 0);
                    from = row >= 0 && row < 96 ? uniforms_[row] : ones;
                }
                const unsigned base = 4 + 9 * which;
                const bool negative = how >> base & 1;
                for (unsigned c = 0; c < 4; ++c) {
                    const float v = from[how >> (base + 7 - 2 * c) & 3];
                    to[c] = negative ? -v : v;
                }
            };
            float a[4], b[4], c[4]{}, r[4]{};
            unsigned target;
            if (mad) {
                read(word >> 17 & 31, 0, false, a);
                read(swapped ? word >> 12 & 31 : word >> 10 & 127, 1, !swapped, b);
                read(swapped ? word >> 5 & 127 : word >> 5 & 31, 2, swapped, c);
                target = word >> 24 & 31;
                for (unsigned i = 0; i < 4; ++i) {
                    r[i] = shorten(multiply(a[i], b[i]) + c[i]);
                }
            } else {
                read(swapped ? word >> 14 & 31 : word >> 12 & 127, 0, !swapped, a);
                read(swapped ? word >> 7 & 127 : word >> 7 & 31, 1, swapped, b);
                target = word >> 21 & 31;
            }
            const auto splat = [&](float v) { std::fill(r, r + 4, shorten(v)); };
            const auto dot = [&](unsigned count) {
                float sum = 0;
                for (unsigned i = 0; i < count; ++i) {
                    sum = shorten(sum + multiply(a[i], b[i]));
                }
                return sum;
            };
            if (compare) {
                for (unsigned k = 0; k < 2; ++k) {
                    switch (word >> (k ? 21 : 24) & 7) {
                    case 0:
                        flag[k] = a[k] == b[k];
                        break;
                    case 1:
                        flag[k] = a[k] != b[k];
                        break;
                    case 2:
                        flag[k] = a[k] < b[k];
                        break;
                    case 3:
                        flag[k] = a[k] <= b[k];
                        break;
                    case 4:
                        flag[k] = a[k] > b[k];
                        break;
                    case 5:
                        flag[k] = a[k] >= b[k];
                        break;
                    default:
                        flag[k] = true;
                        break;
                    }
                }
                ++pc;
                continue;
            }
            if (!mad) {
                switch (op) {
                case 0x00:
                    for (unsigned i = 0; i < 4; ++i) {
                        r[i] = shorten(a[i] + b[i]);
                    }
                    break;
                case 0x01:
                    splat(dot(3));
                    break;
                case 0x02:
                    splat(dot(4));
                    break;
                case 0x03:
                case 0x18:
                    splat(dot(3) + b[3]);
                    break;
                case 0x04:
                case 0x19:
                    r[0] = 1, r[1] = multiply(a[1], b[1]), r[2] = a[2], r[3] = b[3];
                    break;
                case 0x05:
                    splat(std::exp2(a[0]));
                    break;
                case 0x06:
                    splat(std::log2(a[0]));
                    break;
                case 0x07:
                    r[0] = std::max(a[0], 0.f);
                    r[1] = std::clamp(a[1], -127.9961f, 127.9961f);
                    r[2] = 0;
                    r[3] = std::max(a[3], 0.f);
                    break;
                case 0x08:
                    for (unsigned i = 0; i < 4; ++i) {
                        r[i] = multiply(a[i], b[i]);
                    }
                    break;
                case 0x09:
                case 0x1A:
                    for (unsigned i = 0; i < 4; ++i) {
                        r[i] = a[i] >= b[i];
                    }
                    break;
                case 0x0A:
                case 0x1B:
                    for (unsigned i = 0; i < 4; ++i) {
                        r[i] = a[i] < b[i];
                    }
                    break;
                case 0x0B:
                    for (unsigned i = 0; i < 4; ++i) {
                        r[i] = std::floor(a[i]);
                    }
                    break;
                case 0x0C:
                    for (unsigned i = 0; i < 4; ++i) {
                        r[i] = a[i] > b[i] ? a[i] : b[i];
                    }
                    break;
                case 0x0D:
                    for (unsigned i = 0; i < 4; ++i) {
                        r[i] = a[i] < b[i] ? a[i] : b[i];
                    }
                    break;
                case 0x0E:
                    splat(1 / a[0]);
                    break;
                case 0x0F:
                    splat(1 / std::sqrt(a[0]));
                    break;
                case 0x12:
                    for (unsigned i = 0; i < 2; ++i) {
                        if (how >> (3 - i) & 1) {
                            address[i] = int(a[i]);
                        }
                    }
                    break;
                case 0x13:
                    std::copy(a, a + 4, r);
                    break;
                default:
                    lacks("a vertex program instruction");
                    break;
                }
            }
            if (op != 0x12) {
                float* to = target < 16 ? output[target] : temporary[target - 16];
                for (unsigned i = 0; i < 4; ++i) {
                    if (how >> (3 - i) & 1) {
                        to[i] = r[i];
                    }
                }
            }
            ++pc;
            continue;
        }

        // Flow control
        const unsigned length = word & 255, to = word >> 10 & 0xFFF, id = word >> 22 & 15;
        const auto condition = [&] {
            const bool x = flag[0] == bool(word >> 25 & 1), y = flag[1] == bool(word >> 24 & 1);
            switch (word >> 22 & 3) {
            case 0:
                return x || y;
            case 1:
                return x && y;
            case 2:
                return x;
            default:
                return y;
            }
        };
        const bool set = bools >> id & 1;
        switch (op) {
        case 0x20:
        case 0x23: // Leave the innermost loop.
            if (op == 0x20 || condition()) {
                while (depth && !stack[depth - 1].step && !stack[depth - 1].repeat) {
                    --depth;
                }
                if (depth) {
                    pc = stack[--depth].back;
                }
            } else {
                ++pc;
            }
            break;
        case 0x24:
            call(to, length, pc + 1, 0, 0);
            break;
        case 0x25:
            condition() ? call(to, length, pc + 1, 0, 0) : void(++pc);
            break;
        case 0x26:
            set ? call(to, length, pc + 1, 0, 0) : void(++pc);
            break;
        case 0x27:
        case 0x28:
            if (op == 0x27 ? set : condition()) {
                call(pc + 1, to - pc - 1, to + length, 0, 0);
            } else {
                call(to, length, to + length, 0, 0);
            }
            break;
        case 0x29: {
            const u32 loopWord = registers_[Integers + (id & 3)];
            loop = int(loopWord >> 8 & 255);
            call(pc + 1, to - pc, to + 1, loopWord & 255, loopWord >> 16 & 255);
            break;
        }
        case 0x2C:
            pc = condition() ? to : pc + 1;
            break;
        case 0x2D:
            pc = set == !(length & 1) ? to : pc + 1;
            break;
        case 0x21:
            ++pc;
            break;
        default:
            lacks("a vertex program instruction");
            ++pc;
            break;
        }
    }

    std::fill(out.slot, out.slot + Slots, 0.f);
    const u32 mask = registers_[OutputMask];
    const unsigned count = registers_[OutputCount] & 7;
    for (unsigned r = 0, n = 0; r < 16 && n < count; ++r) {
        if (!(mask >> r & 1)) {
            continue;
        }
        const u32 map = registers_[OutputMap + n++];
        for (unsigned c = 0; c < 4; ++c) {
            const unsigned slot = map >> 8 * c & 31;
            if (slot < Slots) {
                out.slot[slot] = output[r][c];
            }
        }
    }
    for (unsigned c = 0; c < 4; ++c) {
        out.slot[Primary + c] = std::min(std::fabs(out.slot[Primary + c]), 1.f);
    }
}

void Gpu::draw(bool indexed) {
    ++counters_.draws;
    if (registers_[Lighting0] & 1) {
        lacks("fragment lighting");
    }
    if (registers_[GeometryStage] & 3) {
        lacks("a geometry program");
    }
    checkImages();
    if (onDraw && !onDraw(*this)) {
        return;
    }
    const u32 base = registers_[VertexBase] << 3, count = registers_[VertexCount];
    const std::uint64_t formats =
        registers_[VertexFormatLow] | std::uint64_t(registers_[VertexFormatHigh]) << 32;
    const u32 fixedMask = registers_[VertexFormatHigh] >> 16 & 0xFFF;
    const unsigned attributes = (registers_[VertexFormatHigh] >> 28) + 1;
    const std::uint64_t order = registers_[VertexOrder] | std::uint64_t(registers_[VertexOrder + 1])
                                                              << 32;
    const u32 indexConfig = registers_[IndexConfig];
    const u8* indices = nullptr;
    if (indexed) {
        indices = memory_.find(base + (indexConfig & 0x0FFFFFFF), count * (indexConfig >> 31 ? 2 : 1));
        if (!indices) {
            lacks("an index buffer outside the mapped memory");
            return;
        }
    }

    std::unordered_map<u32, Vertex> done;
    for (u32 n = 0; n < count; ++n) {
        u32 number = registers_[FirstVertex] + n;
        if (indexed) {
            number = indexConfig >> 31 ? indices[2 * n] | indices[2 * n + 1] << 8 : indices[n];
            if (const auto kept = done.find(number); kept != done.end()) {
                assemble(kept->second);
                continue;
            }
        }
        float attribute[16][4];
        for (unsigned a = 0; a < 16; ++a) {
            const float none[4]{0, 0, 0, 1};
            std::copy(fixedMask >> a & 1 ? fixed_[a] : none,
                      (fixedMask >> a & 1 ? fixed_[a] : none) + 4, attribute[a]);
        }
        for (unsigned b = 0; b < 12; ++b) {
            const u32 low = registers_[VertexBuffers + 3 * b + 1],
                      high = registers_[VertexBuffers + 3 * b + 2];
            const unsigned parts = high >> 28, stride = high >> 16 & 255;
            if (!parts) {
                continue;
            }
            u32 at = base + registers_[VertexBuffers + 3 * b] + number * stride;
            const std::uint64_t list = low | std::uint64_t(high & 0xFFFF) << 32;
            for (unsigned p = 0; p < parts; ++p) {
                const unsigned what = unsigned(list >> 4 * p) & 15;
                if (what >= 12) {
                    at = ((at + 3) & ~3u) + 4 * (what - 11);
                    continue;
                }
                const unsigned format = unsigned(formats >> 4 * what) & 15, kind = format & 3,
                               size = (format >> 2) + 1,
                               unit = kind == 3   ? 4
                                      : kind == 2 ? 2
                                                  : 1;
                at = (at + unit - 1) & ~(unit - 1);
                const u8* from = memory_.find(at, size * unit);
                if (!from) {
                    lacks("a vertex buffer outside the mapped memory");
                    return;
                }
                for (unsigned c = 0; c < size; ++c, from += unit) {
                    float v;
                    if (kind == 3) {
                        std::memcpy(&v, from, 4);
                        v = shorten(v);
                    } else if (kind == 2) {
                        v = std::int16_t(from[0] | from[1] << 8);
                    } else {
                        v = kind ? float(from[0]) : float(std::int8_t(from[0]));
                    }
                    attribute[what][c] = v;
                }
                for (unsigned c = size; c < 4; ++c) {
                    attribute[what][c] = c == 3 ? 1.f : 0.f;
                }
                at += size * unit;
            }
        }
        float input[16][4]{};
        for (unsigned a = 0; a < attributes; ++a) {
            std::copy(attribute[a], attribute[a] + 4, input[order >> 4 * a & 15]);
        }
        Vertex v;
        ++counters_.vertices;
        run(input, v);
        if (indexed) {
            done.emplace(number, v);
        }
        assemble(v);
    }
}

// Submit one attribute of an immediate draw.
void Gpu::immediate(const float (&attribute)[4]) {
    pending_.push_back({attribute[0], attribute[1], attribute[2], attribute[3]});
    const unsigned attributes = (registers_[AttributeCount] & 15) + 1;
    if (pending_.size() < attributes) {
        return;
    }
    const std::uint64_t order = registers_[VertexOrder] | std::uint64_t(registers_[VertexOrder + 1])
                                                              << 32;
    float input[16][4]{};
    for (unsigned a = 0; a < attributes; ++a) {
        std::copy(pending_[a].begin(), pending_[a].end(), input[order >> 4 * a & 15]);
    }
    pending_.clear();
    Vertex v;
    ++counters_.vertices;
    run(input, v);
    assemble(v);
}

void Gpu::assemble(const Vertex& v) {
    const unsigned kind = registers_[PrimitiveConfig] >> 8 & 3;
    if (held_ < 2) {
        strip_[held_++] = v;
        return;
    }
    if (kind == 1 && odd_) {
        triangle(strip_[1], strip_[0], v);
    } else {
        triangle(strip_[0], strip_[1], v);
    }
    if (kind == 1) {
        strip_[0] = strip_[1], strip_[1] = v;
        odd_ = !odd_;
    } else if (kind == 2) {
        strip_[1] = v;
    } else {
        held_ = 0;
    }
}

} // namespace pica
