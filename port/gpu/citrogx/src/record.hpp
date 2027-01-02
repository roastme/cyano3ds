// What the game drew in one step: a list of entries and the memory they point to.
#ifndef CITROGX_RECORD_HPP
#define CITROGX_RECORD_HPP

#include "citrogx/post.hpp"
#include "citrogx/render.hpp"

namespace citrogx {

enum class Kind : std::uint8_t {
    Camera,
    Viewport,
    Scissor,
    Mesh,
    Copies,
    Batch,
    Copy,
    Read,
    Silhouette,
    Mist,
    Post,
    Clear
};

struct Entry {
    Entry* next;
    Kind kind;
};
struct Eye { // A camera now and one step ago
    Matrix view, before;
    float projection[4][4], projectionBefore[4][4];
    bool moves; // The two belong together
    bool flat;
};
struct CameraEntry : Entry {
    const Eye* eye;
};
struct ViewportEntry : Entry {
    float x, y, width, height;
};
struct ScissorEntry : Entry {
    std::int16_t x, y, width, height;
};
struct MeshEntry : Entry {
    std::uint16_t shape;
    const Surface* surface;
    const Pose* pose;
    const native::Model* model;
    const void* vertices; // Optional replacement vertex buffer.
};
struct BatchEntry : Entry {
    std::uint8_t stride;
    Primitive primitive;
    std::uint16_t flags;
    const Surface* surface;
    const Pose* pose;
    const void* vertices;
    const std::uint16_t* indices; // Null: the vertices one after the other
    std::uint32_t count;
};

struct CopyEntry : Entry {
    Copy copy;
    bool keep;
    mutable bool looked, shown; // The painter tracks later reads.
    float x, y, width, height;
};
constexpr std::uint16_t kWholePicture =
    0xFFFF;                // As columns: the picture as it lies, for the GPU to show (keepPicture)
struct ReadEntry : Entry { // A color read or a range of depth columns.
    void* to;
    std::uint16_t first, columns;
};
struct SilhouetteEntry : Entry {
    std::uint8_t number;
}; // kSilhouettes: back to the picture
struct PostEntry : Entry {
    Post settings;
};
struct ClearEntry : Entry { // Color, far depth and no marks, for the whole screen.
    std::uint32_t rgba;
};

class Record {
public:
    void place(void* memory, std::size_t size) {
        base_ = static_cast<std::uint8_t*>(memory);
        end_ = base_ + size;
        empty();
    }
    void empty() {
        low_ = base_;
        high_ = end_;
        first = nullptr;
        last_ = &first;
        lost = 0;
        clear = 0;
        questions = 0;
    }
    // Records grow from the low end, vertices for the GPU from the high end.
    void* bytes(std::size_t size) {
        if (!size || size > SIZE_MAX - 7) {
            ++lost;
            return nullptr;
        }
        size = (size + 7) & ~std::size_t(7);
        if (size > std::size_t(high_ - low_)) {
            ++lost;
            return nullptr;
        }
        void* p = low_;
        low_ += size;
        return p;
    }
    void* vertexBytes(std::size_t size) {
        if (!size || size > SIZE_MAX - 31) {
            ++lost;
            return nullptr;
        }
        size = (size + 31) & ~std::size_t(31);
        if (size > std::size_t(high_ - low_)) {
            ++lost;
            return nullptr;
        }
        high_ -= size;
        return high_;
    }
    template <class E> E* add(Kind kind) {
        auto* e = static_cast<E*>(bytes(sizeof(E)));
        if (!e) {
            return nullptr;
        }
        e->next = nullptr;
        e->kind = kind;
        *last_ = e;
        last_ = &e->next;
        return e;
    }
    bool isLast(const Entry* e) const { return last_ == &e->next; }
    Entry** end() const { return last_; }
    void cut(Entry** at) {
        *at = nullptr;
        last_ = at;
    }
    const std::uint8_t* vertexStart() const { return high_; }
    std::size_t vertexSize() const { return std::size_t(end_ - high_); }
    std::size_t recordSize() const { return std::size_t(low_ - base_); }

    Entry* first{};
    std::uint32_t clear{};
    unsigned lost{};
    unsigned firstPicture{}, pictures{};
    unsigned firstQuestion{}, questions{}; // About the depth of the finished picture

private:
    std::uint8_t *base_{}, *end_{}, *low_{}, *high_{};
    Entry** last_{};
};

} // namespace citrogx

#endif // CITROGX_RECORD_HPP
