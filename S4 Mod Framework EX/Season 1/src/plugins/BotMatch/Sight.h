// Line of sight over the map's collision triangles, kept in a flat grid for quick ray tests
#pragma once
#include <stdint.h>
#include <vector>
#include "Scn.h"

class Sight
{
public:
    void Build(const std::vector<Tri>& tris);
    int TriCount() const { return (int)tris_.size(); }

    // True when map collision lies between the two points
    bool Blocked(const Vec3& a, const Vec3& b) const;

private:
    std::vector<Tri> tris_;
    std::vector<uint32_t> first_;   // first_[c]..first_[c+1] index into list_ for cell c
    std::vector<uint32_t> list_;
    mutable std::vector<uint32_t> seen_;
    mutable uint32_t stamp_ = 0;
    float minX_ = 0, minZ_ = 0, cell_ = 1;
    int w_ = 0, h_ = 0;
};
