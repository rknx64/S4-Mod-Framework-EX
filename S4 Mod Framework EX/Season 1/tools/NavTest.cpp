// Offline check of the navmesh code: NavTest <gameDir> <scn path in the index>... [-o out.nav] [-p x y z x y z]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../plugins/BotMatch/Vfs.h"
#include "../plugins/BotMatch/Scn.h"
#include "../plugins/BotMatch/NavMesh.h"

int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: NavTest <gameDir> <scn>... [-o out.nav] [-p x y z x y z]\n"); return 1; }
    if (!VfsOpen(argv[1])) { printf("could not open the resource index\n"); return 1; }

    std::vector<Tri> tris, blasts;
    const char* outFile = 0;
    const char* dumpFile = 0;
    float pts[6];
    bool havePath = false;
    for (int i = 2; i < argc; i++)
    {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) { outFile = argv[++i]; continue; }
        if (!strcmp(argv[i], "-d") && i + 1 < argc) { dumpFile = argv[++i]; continue; }
        if (!strcmp(argv[i], "-p") && i + 6 < argc) { for (int k = 0; k < 6; k++) pts[k] = (float)atof(argv[++i]); havePath = true; continue; }
        std::vector<uint8_t> data;
        if (!VfsRead(argv[i], data)) { printf("%s: not found\n", argv[i]); continue; }
        size_t before = tris.size(), blastBefore = blasts.size();
        bool ok = ScnLoadCollision(data.data(), data.size(), tris, &blasts);
        printf("%s: %zu bytes, %zu collision, %zu destructible triangles%s\n", argv[i], data.size(), tris.size() - before, blasts.size() - blastBefore, ok ? "" : " (parse stopped early)");
    }

    NavMesh nav;
    clock_t t0 = clock();
    bool ok = nav.Build(tris, blasts);
    printf("build %s in %d ms: %d nodes, %d edges\n", ok ? "ok" : "failed", (int)((clock() - t0) * 1000 / CLOCKS_PER_SEC), nav.NodeCount(), nav.EdgeCount());
    if (!ok) return 1;

    int types[4] = { 0, 0, 0, 0 };
    int breaks = 0;
    for (int i = 0; i < nav.NodeCount(); i++)
    {
        int n;
        const NavEdge* e = nav.EdgesOf(i, n);
        for (int k = 0; k < n; k++) breaks += e[k].type == NAV_BREAK;
    }
    printf("break edges %d\n", breaks);
    if (outFile)
    {
        printf("save %d\n", nav.Save(outFile, 1));
        NavMesh again;
        bool loaded = again.Load(outFile, 1);
        printf("reload %d (%d nodes)\n", loaded, again.NodeCount());
    }
    if (dumpFile)
    {
        // One line per edge: from x y z, to x y z, type
        FILE* f = fopen(dumpFile, "w");
        for (int i = 0; f && i < nav.NodeCount(); i++)
        {
            int n;
            const NavEdge* e = nav.EdgesOf(i, n);
            const Vec3& a = nav.Node(i);
            if (!n) fprintf(f, "%f %f %f %f %f %f -1\n", a.x, a.y, a.z, a.x, a.y, a.z);
            for (int k = 0; k < n; k++)
            {
                const Vec3& b = nav.Node(e[k].to);
                fprintf(f, "%f %f %f %f %f %f %d\n", a.x, a.y, a.z, b.x, b.y, b.z, e[k].type);
            }
        }
        if (f) fclose(f);
    }
    if (havePath)
    {
        std::vector<NavPoint> path;
        t0 = clock();
        bool found = nav.FindPath({ pts[0], pts[1], pts[2] }, { pts[3], pts[4], pts[5] }, path);
        printf("path %s in %d ms, %zu points\n", found ? "found" : "NOT found", (int)((clock() - t0) * 1000 / CLOCKS_PER_SEC), path.size());
        for (const NavPoint& p : path) { printf("  %7.1f %7.1f %7.1f type %d\n", p.pos.x, p.pos.y, p.pos.z, p.type); types[p.type]++; }
        printf("walk %d jump %d fall %d break %d\n", types[0], types[1], types[2], types[3]);
    }
    return 0;
}
