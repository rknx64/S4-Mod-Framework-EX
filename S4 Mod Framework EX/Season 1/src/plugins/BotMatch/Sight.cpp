#include <math.h>
#include <float.h>
#include "Sight.h"

static const float CELL = 400.0f;
static const int MAX_CELLS = 512;

static Vec3 Sub(const Vec3& a, const Vec3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static Vec3 Cross(const Vec3& a, const Vec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

void Sight::Build(const std::vector<Tri>& tris)
{
    tris_ = tris;
    first_.clear();
    list_.clear();
    w_ = h_ = 0;
    if (tris_.empty()) return;
    float minX = FLT_MAX, minZ = FLT_MAX, maxX = -FLT_MAX, maxZ = -FLT_MAX;
    for (const Tri& t : tris_)
        for (const Vec3* v : { &t.a, &t.b, &t.c })
        {
            if (v->x < minX) minX = v->x;
            if (v->x > maxX) maxX = v->x;
            if (v->z < minZ) minZ = v->z;
            if (v->z > maxZ) maxZ = v->z;
        }
    cell_ = CELL;
    float span = (maxX - minX) > (maxZ - minZ) ? (maxX - minX) : (maxZ - minZ);
    if (span / cell_ > MAX_CELLS) cell_ = span / MAX_CELLS;
    minX_ = minX;
    minZ_ = minZ;
    w_ = (int)((maxX - minX) / cell_) + 1;
    h_ = (int)((maxZ - minZ) / cell_) + 1;

    std::vector<uint32_t> count((size_t)w_ * h_ + 1, 0);
    auto range = [&](const Tri& t, int& x0, int& z0, int& x1, int& z1)
    {
        float lx = fminf(t.a.x, fminf(t.b.x, t.c.x)), hx = fmaxf(t.a.x, fmaxf(t.b.x, t.c.x));
        float lz = fminf(t.a.z, fminf(t.b.z, t.c.z)), hz = fmaxf(t.a.z, fmaxf(t.b.z, t.c.z));
        x0 = (int)((lx - minX_) / cell_); x1 = (int)((hx - minX_) / cell_);
        z0 = (int)((lz - minZ_) / cell_); z1 = (int)((hz - minZ_) / cell_);
        if (x1 >= w_) x1 = w_ - 1;
        if (z1 >= h_) z1 = h_ - 1;
    };
    for (const Tri& t : tris_)
    {
        int x0, z0, x1, z1;
        range(t, x0, z0, x1, z1);
        for (int z = z0; z <= z1; z++) for (int x = x0; x <= x1; x++) count[z * w_ + x]++;
    }
    first_.assign((size_t)w_ * h_ + 1, 0);
    for (size_t c = 0; c < (size_t)w_ * h_; c++) first_[c + 1] = first_[c] + count[c];
    list_.resize(first_.back());
    std::vector<uint32_t> fill(first_.begin(), first_.end() - 1);
    for (uint32_t i = 0; i < tris_.size(); i++)
    {
        int x0, z0, x1, z1;
        range(tris_[i], x0, z0, x1, z1);
        for (int z = z0; z <= z1; z++) for (int x = x0; x <= x1; x++) list_[fill[z * w_ + x]++] = i;
    }
    seen_.assign(tris_.size(), 0);
    stamp_ = 0;
}

// Segment a..b against a triangle, both sides count
static bool Hits(const Tri& t, const Vec3& a, const Vec3& d)
{
    Vec3 e1 = Sub(t.b, t.a), e2 = Sub(t.c, t.a);
    Vec3 p = Cross(d, e2);
    float det = Dot(e1, p);
    if (fabsf(det) < 1e-6f) return false;
    float inv = 1.0f / det;
    Vec3 s = Sub(a, t.a);
    float u = Dot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) return false;
    Vec3 q = Cross(s, e1);
    float v = Dot(d, q) * inv;
    if (v < 0.0f || u + v > 1.0f) return false;
    float k = Dot(e2, q) * inv;
    return k > 0.0f && k < 1.0f;
}

bool Sight::Blocked(const Vec3& a, const Vec3& b) const
{
    if (!w_) return false;
    if (++stamp_ == 0) { seen_.assign(seen_.size(), 0); stamp_ = 1; }
    Vec3 d = Sub(b, a);
    float x0 = (a.x - minX_) / cell_, z0 = (a.z - minZ_) / cell_;
    float dx = d.x / cell_, dz = d.z / cell_;
    int cx = (int)floorf(x0), cz = (int)floorf(z0);
    int ex = (int)floorf(x0 + dx), ez = (int)floorf(z0 + dz);
    int sx = dx > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
    float tdx = dx != 0 ? fabsf(1.0f / dx) : FLT_MAX, tdz = dz != 0 ? fabsf(1.0f / dz) : FLT_MAX;
    float tx = dx > 0 ? (cx + 1 - x0) / dx : dx < 0 ? (x0 - cx) / -dx : FLT_MAX;
    float tz = dz > 0 ? (cz + 1 - z0) / dz : dz < 0 ? (z0 - cz) / -dz : FLT_MAX;
    int steps = abs(ex - cx) + abs(ez - cz) + 1;
    for (int n = 0; n < steps; n++)
    {
        if (cx >= 0 && cz >= 0 && cx < w_ && cz < h_)
        {
            size_t c = (size_t)cz * w_ + cx;
            for (uint32_t k = first_[c]; k < first_[c + 1]; k++)
            {
                uint32_t i = list_[k];
                if (seen_[i] == stamp_) continue;
                seen_[i] = stamp_;
                if (Hits(tris_[i], a, d)) return true;
            }
        }
        if (tx < tz) { tx += tdx; cx += sx; }
        else { tz += tdz; cz += sz; }
    }
    return false;
}
