// Affine transforms use three rows and a translation column.
#ifndef CITROGX_MATRIX_HPP
#define CITROGX_MATRIX_HPP

#include "citrogx/render.hpp"

#include <cmath>

namespace citrogx {

constexpr Matrix kUnit{{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};

inline Matrix product(const Matrix& a, const Matrix& b) {
    Matrix r;
    for (int i = 0; i < 3; ++i) {
        const float x = a.m[i][0], y = a.m[i][1], z = a.m[i][2];
        for (int j = 0; j < 4; ++j) {
            r.m[i][j] = x * b.m[0][j] + y * b.m[1][j] + z * b.m[2][j];
        }
        r.m[i][3] += a.m[i][3];
    }
    return r;
}
inline Matrix middle(const Matrix& a, const Matrix& b) {
    Matrix r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.m[i][j] = (a.m[i][j] + b.m[i][j]) * 0.5f;
        }
    }
    return r;
}
// Restore orthogonal axes only for rigid poses with uniform scale.
// Preserve shear in weighted skin matrices.
inline Matrix middlePose(const Matrix& a, const Matrix& b) {
    Matrix r = middle(a, b);
    const auto dot = [](const Matrix& m, unsigned x, unsigned y) {
        return m.m[0][x] * m.m[0][y] + m.m[1][x] * m.m[1][y] + m.m[2][x] * m.m[2][y];
    };
    const float aa = dot(a, 0, 0), bb = dot(b, 0, 0);
    if (aa < 1e-10f || bb < 1e-10f) {
        return r;
    }
    const auto rigid = [&](const Matrix& m, float scale2) {
        const float limit = .0002f * scale2;
        return std::fabs(dot(m, 1, 1) - scale2) < limit && std::fabs(dot(m, 2, 2) - scale2) < limit &&
               std::fabs(dot(m, 0, 1)) < limit && std::fabs(dot(m, 0, 2)) < limit &&
               std::fabs(dot(m, 1, 2)) < limit;
    };
    if (!rigid(a, aa) || !rigid(b, bb)) {
        return r;
    }
    const float scale = .5f * (std::sqrt(aa) + std::sqrt(bb));
    const float xx = dot(r, 0, 0);
    if (xx < .01f * aa) {
        return a;
    }
    const float xy = dot(r, 0, 1) / xx;
    for (auto& row : r.m) {
        row[1] -= xy * row[0];
    }
    const float yy = dot(r, 1, 1);
    if (yy < .01f * aa) {
        return a;
    }
    const float nx = scale / std::sqrt(xx), ny = scale / std::sqrt(yy);
    for (auto& row : r.m) {
        row[0] *= nx;
        row[1] *= ny;
    }
    const float z[3]{r.m[1][0] * r.m[2][1] - r.m[2][0] * r.m[1][1],
                     r.m[2][0] * r.m[0][1] - r.m[0][0] * r.m[2][1],
                     r.m[0][0] * r.m[1][1] - r.m[1][0] * r.m[0][1]};
    const float d = z[0] * r.m[0][2] + z[1] * r.m[1][2] + z[2] * r.m[2][2];
    if (std::fabs(d) < .01f * scale * scale * scale) {
        return a;
    }
    const float nz = (d < 0 ? -1.f : 1.f) / scale;
    for (int i = 0; i < 3; ++i) {
        r.m[i][2] = z[i] * nz;
    }
    return r;
}
// Reject a singular matrix before writing the result.
inline bool inverse(const Matrix& a, Matrix& r) {
    const auto& m = a.m;
    const float c0 = m[1][1] * m[2][2] - m[1][2] * m[2][1], c1 = m[1][2] * m[2][0] - m[1][0] * m[2][2],
                c2 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    const float d = m[0][0] * c0 + m[0][1] * c1 + m[0][2] * c2;
    if (!(std::fabs(d) > 1e-20f)) {
        return false;
    }
    const float s = 1 / d;
    r.m[0][0] = c0 * s, r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * s,
    r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * s;
    r.m[1][0] = c1 * s, r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * s,
    r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * s;
    r.m[2][0] = c2 * s, r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * s,
    r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * s;
    for (int i = 0; i < 3; ++i) {
        r.m[i][3] = -(r.m[i][0] * m[0][3] + r.m[i][1] * m[1][3] + r.m[i][2] * m[2][3]);
    }
    return true;
}
inline void apply(const Matrix& a, const float* p, float* r) {
    for (int i = 0; i < 3; ++i) {
        r[i] = a.m[i][0] * p[0] + a.m[i][1] * p[1] + a.m[i][2] * p[2] + a.m[i][3];
    }
}

inline float length(const float* v) {
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// Interpolate camera positions in world space. Restore the axes in view space.
// A view can also scale the world, for example for a map. Keep that scale.
inline Matrix halfwayView(const Matrix& a, const Matrix& b) {
    Matrix r = middle(a, b);
    const auto unit = [](float* v) {
        const float length2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        if (!(length2 > 0.f) || !std::isfinite(length2)) {
            return false;
        }
        const float s = 1 / std::sqrt(length2);
        v[0] *= s, v[1] *= s, v[2] *= s;
        return true;
    };
    float *x = r.m[0], *y = r.m[1], *z = r.m[2];
    // Opposite axes can cancel at the midpoint. Use the current view.
    if (!unit(z)) {
        return b;
    }
    const float d = y[0] * z[0] + y[1] * z[1] + y[2] * z[2];
    for (int i = 0; i < 3; ++i) {
        y[i] -= d * z[i];
    }
    if (!unit(y)) {
        return b;
    }
    const float side = x[0] * (y[1] * z[2] - y[2] * z[1]) + x[1] * (y[2] * z[0] - y[0] * z[2]) +
                                   x[2] * (y[0] * z[1] - y[1] * z[0]) <
                               0
                           ? -1.f
                           : 1.f;
    x[0] = side * (y[1] * z[2] - y[2] * z[1]), x[1] = side * (y[2] * z[0] - y[0] * z[2]),
    x[2] = side * (y[0] * z[1] - y[1] * z[0]);
    for (int i = 0; i < 3; ++i) {
        const float scale = (length(a.m[i]) + length(b.m[i])) / 2;
        for (int j = 0; j < 3; ++j) {
            r.m[i][j] *= scale;
        }
    }
    Matrix ia, ib;
    if (!inverse(a, ia) || !inverse(b, ib)) {
        return b;
    }
    const float e[3]{(ia.m[0][3] + ib.m[0][3]) / 2, (ia.m[1][3] + ib.m[1][3]) / 2,
                     (ia.m[2][3] + ib.m[2][3]) / 2};
    for (int i = 0; i < 3; ++i) {
        r.m[i][3] = -(r.m[i][0] * e[0] + r.m[i][1] * e[1] + r.m[i][2] * e[2]);
    }
    return r;
}

} // namespace citrogx

#endif // CITROGX_MATRIX_HPP
