// Starting point for a new game mode plugin. Copy this folder into plugins\, rename it, and build.
// The server needs a custom mode with the same id (wireRule) or rooms of this mode can't be made
#include <windows.h>
#include <map>
#include "S4PluginAPI.h"

namespace
{
    const S4PluginApi* api = nullptr;

#define HM_LOG(...) api->Log("HelloMode", __VA_ARGS__)

    std::map<uint64_t, int32_t> g_kills;

    void S4CALL OnRoomEnter(uint32_t roomId)
    {
        HM_LOG("entered room %u", roomId);
        g_kills.clear();
    }

    void S4CALL OnMatchStart(void*)
    {
        g_kills.clear();
    }

    // Safe point to change someone's loadout, e.g. api->EquipWeapon(p->actor, 0, itemId, p->isLocal)
    void S4CALL OnPlayerReady(const S4Player* p)
    {
        HM_LOG("player %llu ready%s", (unsigned long long)p->id, p->isLocal ? " (you)" : "");
    }

    // Shows 10 points per kill on the scoreboard. Only changes what's displayed, the server keeps the real score
    void S4CALL OnKill(uint64_t killer, uint64_t target, int32_t)
    {
        HM_LOG("%llu killed %llu", (unsigned long long)killer, (unsigned long long)target);
        api->SetScoreOverride(killer, ++g_kills[killer] * 10);
    }

    // Hooking a game function looks like this. The detour has to match the real function's calling convention
    //
    //   using SomeFn = int (__fastcall*)(void* self, void* edx, int arg);
    //   SomeFn g_origSome = nullptr;
    //
    //   int __fastcall HookSome(void* self, void* edx, int arg)
    //   {
    //       if (api->ActiveMode() != 15) return g_origSome(self, edx, arg);
    //       ...
    //   }
    //
    //   api->HookFunction(reinterpret_cast<void*>(0x00123456), &HookSome, reinterpret_cast<void**>(&g_origSome));
    //
    // And a patch that's only applied in this mode's rooms:
    //
    //   static const uint8_t before[] = { 0x74, 0x10 };  // je
    //   static const uint8_t after[]  = { 0xEB, 0x10 };  // jmp
    //   api->PatchBytes(reinterpret_cast<void*>(0x00123456), before, after, sizeof(after), 15);
}

S4_PLUGIN_EXPORT int32_t S4CALL S4Plugin_Register(const S4PluginApi* a)
{
    if (!a || a->version < 2 || a->size < sizeof(S4PluginApi)) return 0;
    api = a;

    S4ModeDesc d = {};
    d.size = sizeof(d);
    d.wireRule = 15;
    d.baseRule = S4_RULE_DEATHMATCH;
    d.name = "Hello Mode";
    d.label = "HM";
    d.OnRoomEnter = OnRoomEnter;
    d.OnMatchStart = OnMatchStart;
    d.OnPlayerReady = OnPlayerReady;
    d.OnKill = OnKill;
    return api->RegisterMode(&d) ? 1 : 0;
}
