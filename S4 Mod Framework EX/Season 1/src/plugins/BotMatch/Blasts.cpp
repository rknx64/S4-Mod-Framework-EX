#include <windows.h>
#include "Blasts.h"

static const DWORD BLAST_MANAGER = 0x010f55b4;  // the map's blast object manager
static const DWORD BROKEN_OBJECT_VT = 0x00f61a94;
static const int MAX_OBJECTS = 4096;
static const int MAX_PARTS = 256;

// Fills parts with up to max entries, returns the count or -1 when the manager is unreadable
static int ReadParts(BlastPart* parts, int max)
{
    int count = 0;
    __try
    {
        DWORD mgr = *(DWORD*)BLAST_MANAGER;
        if (!mgr) return -1;
        DWORD list = *(DWORD*)(mgr + 4);
        if (!list) return -1;
        DWORD* begin = *(DWORD**)(list + 4);
        DWORD* end = *(DWORD**)(list + 8);
        if (!begin || end < begin || end - begin > MAX_OBJECTS) return -1;
        for (DWORD* it = begin; it < end; it++)
        {
            DWORD obj = *it;
            // Crushable objects are a different class and have no parts
            if (!obj || *(DWORD*)obj != BROKEN_OBJECT_VT) continue;
            DWORD units = *(DWORD*)(obj + 0x60);
            if (!units) continue;
            DWORD* ub = *(DWORD**)(units + 4);
            DWORD* ue = *(DWORD**)(units + 8);
            if (!ub || ue < ub || ue - ub > MAX_PARTS) continue;
            for (DWORD* u = ub; u < ue && count < max; u++)
            {
                DWORD unit = *u;
                if (!unit) continue;
                parts[count].pos = { *(float*)(unit + 0x48), *(float*)(unit + 0x4c), *(float*)(unit + 0x50) };
                parts[count].broken = *(BYTE*)(unit + 0x60) != 0;
                count++;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -1;
    }
    return count;
}

bool BlastPartsRead(std::vector<BlastPart>& out)
{
    static BlastPart buf[8192];
    int n = ReadParts(buf, 8192);
    out.assign(buf, buf + (n > 0 ? n : 0));
    return n >= 0;
}
