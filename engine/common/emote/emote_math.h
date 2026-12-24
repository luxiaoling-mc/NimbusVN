#pragma once
// Shared E-mote math helpers: easing, tweens and the small vector type used by
// the physics simulation. Formerly duplicated between krkr's
// plugins/emoteplayer and artemis' emote_player.cpp.
#include <algorithm>
#include <cmath>

namespace nimbus::emote {

inline float emoteParameterTick(float value, float begin, float end, float division)
{
    if (!std::isfinite(value) || begin == end) return 0;
    // Apply the domain of each motion after pose, timeline and physics have
    // been composed. Additive motion may exceed an authored endpoint; a
    // negative tick would skip that node's transform and detach its children.
    return division * std::clamp((value - begin) / (end - begin), 0.0f, 1.0f);
}

// E-mote control times and the physics coefficients are expressed in 60 Hz frames.
inline double emoteEase(double t, double easing)
{
    t = std::clamp(t, 0.0, 1.0);
    const double exponent = easing >= 0 ? 1 + easing : 1 / (1 - easing);
    return std::pow(t, exponent);
}

struct EmoteTween
{
    double from = 0, to = 0, start = 0, duration = 0, easing = 0;
    double value(double tick) const
    {
        return duration > 0 ? from + (to - from) * emoteEase((tick - start) / duration, easing) : to;
    }
    void set(double current, double target, double tick, double time = 0, double ease = 0)
    {
        from = current; to = target; start = tick;
        duration = std::isfinite(time) ? std::max(0.0, time) : 0;
        easing = ease;
    }
    bool done(double tick) const { return tick >= start + duration; }
};

struct Vector3
{
    double x = 0, y = 0, z = 0;
    Vector3() = default;
    Vector3(double x, double y, double z = 0) : x(x), y(y), z(z) {}
    Vector3 operator+(const Vector3& b) const { return {x + b.x, y + b.y, z + b.z}; }
    Vector3 operator-(const Vector3& b) const { return {x - b.x, y - b.y, z - b.z}; }
    Vector3 operator*(double s) const { return {x * s, y * s, z * s}; }
    Vector3 operator/(double s) const { return {x / s, y / s, z / s}; }
    double magnitude() const { return std::sqrt(x * x + y * y + z * z); }
    Vector3 normalized() const { const auto m = magnitude(); return m > 0 ? *this / m : *this; }
    static Vector3 zero() { return {}; }
};

// Small float 4-component vector / column-major 4x4 matrix for the emote
// runtime transform chain (m[col * 4 + row]; same layout as GLM's mat4).
struct Vector4
{
    float x = 0, y = 0, z = 0, w = 0;
    Vector4() = default;
    Vector4(float x, float y, float z, float w) : x(x), y(y), z(z), w(w) {}
    Vector4 operator+(const Vector4& b) const { return {x + b.x, y + b.y, z + b.z, w + b.w}; }
    Vector4 operator-(const Vector4& b) const { return {x - b.x, y - b.y, z - b.z, w - b.w}; }
    Vector4& operator+=(const Vector4& b)
    {
        x += b.x; y += b.y; z += b.z; w += b.w;
        return *this;
    }
};

struct Matrix4
{
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    Matrix4() = default;
    // Column-major storage order (c0 = first column, ...), matching GLM's
    // 16-value mat4 constructor.
    Matrix4(float c0x, float c0y, float c0z, float c0w,
            float c1x, float c1y, float c1z, float c1w,
            float c2x, float c2y, float c2z, float c2w,
            float c3x, float c3y, float c3z, float c3w)
        : m{c0x, c0y, c0z, c0w, c1x, c1y, c1z, c1w,
            c2x, c2y, c2z, c2w, c3x, c3y, c3z, c3w} {}
    float* operator[](int col) { return &m[col * 4]; }
    const float* operator[](int col) const { return &m[col * 4]; }
    Matrix4 operator*(const Matrix4& b) const
    {
        Matrix4 r;
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row)
                r.m[col * 4 + row] = m[0 * 4 + row] * b.m[col * 4 + 0] +
                                     m[1 * 4 + row] * b.m[col * 4 + 1] +
                                     m[2 * 4 + row] * b.m[col * 4 + 2] +
                                     m[3 * 4 + row] * b.m[col * 4 + 3];
        return r;
    }
    Vector4 operator*(const Vector4& v) const
    {
        return {m[0] * v.x + m[4] * v.y + m[8] * v.z + m[12] * v.w,
                m[1] * v.x + m[5] * v.y + m[9] * v.z + m[13] * v.w,
                m[2] * v.x + m[6] * v.y + m[10] * v.z + m[14] * v.w,
                m[3] * v.x + m[7] * v.y + m[11] * v.z + m[15] * v.w};
    }
};

template <class T> inline T emote_radians(T degrees)
{
    return degrees * T(3.14159265358979323846264338327950288 / 180.0);
}
template <class T> inline T emote_degrees(T radians)
{
    return radians * T(180.0 / 3.14159265358979323846264338327950288);
}

// Builds a translation matrix and multiplies it with `m` (T * m, GLM's
// translate(m, v) convention).
inline Matrix4 emote_translate(const Matrix4& m, float x, float y, float z)
{
    Matrix4 r = m;
    r[3][0] = m[0][0] * x + m[1][0] * y + m[2][0] * z + m[3][0];
    r[3][1] = m[0][1] * x + m[1][1] * y + m[2][1] * z + m[3][1];
    r[3][2] = m[0][2] * x + m[1][2] * y + m[2][2] * z + m[3][2];
    r[3][3] = m[0][3] * x + m[1][3] * y + m[2][3] * z + m[3][3];
    return r;
}

// Builds a scale matrix and multiplies it with `m` (S * m, GLM's scale(m, v)).
inline Matrix4 emote_scale(const Matrix4& m, float x, float y, float z)
{
    Matrix4 r = m;
    for (int row = 0; row < 4; ++row)
    {
        r[0][row] = m[0][row] * x;
        r[1][row] = m[1][row] * y;
        r[2][row] = m[2][row] * z;
    }
    return r;
}

// Rotation about +Z for an angle in degrees (the mesh transform's unit).
inline Matrix4 emote_rotate_z(float degrees)
{
    const float r = emote_radians(degrees);
    const float c = std::cos(r), s = std::sin(r);
    return Matrix4(c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
}

// Orthographic projection matrix (GLM's ortho formula, reversed-z safe).
inline Matrix4 emote_ortho(float left, float right, float bottom, float top,
                           float zNear, float zFar)
{
    const float rl = right - left, tb = top - bottom, fn = zFar - zNear;
    Matrix4 m;
    m[0][0] = 2.0f / rl;
    m[1][1] = 2.0f / tb;
    m[2][2] = -2.0f / fn;
    m[3][0] = -(right + left) / rl;
    m[3][1] = -(top + bottom) / tb;
    m[3][2] = -(zFar + zNear) / fn;
    return m;
}

// Column-major 16-float copy (GLM's make_mat4).
inline Matrix4 emote_make_mat4(const float* v)
{
    Matrix4 m;
    for (int i = 0; i < 16; ++i) m.m[i] = v[i];
    return m;
}

} // namespace nimbus::emote
