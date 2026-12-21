// Live state of the map's destructible objects, read from the game's blast object manager
#pragma once
#include <vector>
#include "NavMesh.h"

struct BlastPart
{
    Vec3 pos;       // the part's position
    bool broken;    // destroyed and not respawned yet
};

// Every part of every breakable object on the map. False when the manager is not there. Game thread only.
bool BlastPartsRead(std::vector<BlastPart>& out);
