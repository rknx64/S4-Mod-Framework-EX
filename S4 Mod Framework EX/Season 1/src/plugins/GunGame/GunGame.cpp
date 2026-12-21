// Gun Game: every kill moves the killer up to the next weapon in the server's tier list.
// Vital Shock kills knock the victim down a tier. The server keeps each player's tier as their score and sends it in every briefing
#include <windows.h>
#include <map>
#include <vector>
#include "S4PluginAPI.h"

namespace
{
    const S4PluginApi* api = nullptr;

#define GG_LOG(...) api->Log("GunGame", __VA_ARGS__)

    // Gun Game config sent by the server at the end of the briefing:
    // tier count, tier weapons, Vital Shock item, Vital Shock attack attribute, skill
    struct Config
    {
        std::vector<uint32_t> tiers;
        uint32_t vitalShockItem = 2000005;
        int32_t vitalShockAttrib = 53;
        uint32_t skillItem = 3000002;
    };

    Config g_cfg;
    bool g_haveCfg = false;

    // Each player's tier from the last briefing
    std::map<uint64_t, int> g_serverTier;
    bool g_serverTierDirty = false;

    uint64_t g_localId = 0;
    int g_tier = 0;
    bool g_applied = false;
    DWORD g_matchStartTick = 0;

    // Other players' tiers, tied to their in-game character so a player who leaves and rejoins starts fresh
    struct RemoteState { int tier; void* actor; bool applied; };
    std::map<uint64_t, RemoteState> g_remote;

    int ClampTier(int t)
    {
        int last = static_cast<int>(g_cfg.tiers.size()) - 1;
        if (last < 0) return 0;
        return t < 0 ? 0 : (t > last ? last : t);
    }

    int ServerTier(uint64_t id)
    {
        auto it = g_serverTier.find(id);
        return it == g_serverTier.end() ? 0 : ClampTier(it->second);
    }

    RemoteState& Track(uint64_t id, void* actor)
    {
        RemoteState& st = g_remote[id];
        if (st.actor != actor) st = { ServerTier(id), actor, false };
        return st;
    }

    void ResetMatch()
    {
        g_tier = 0;
        g_applied = false;
        g_matchStartTick = 0;
        g_remote.clear();
    }

    void ApplyTier(void* actor)
    {
        uint32_t item = g_cfg.tiers[g_tier];
        int ok = api->EquipWeapon(actor, 0, item, 1);
        GG_LOG("tier %d/%zu weapon %u -> %s", g_tier + 1, g_cfg.tiers.size(), item, ok ? "ok" : "FAILED");
    }

    // Other players get the same loadout: tier weapon in the first slot, Vital Shock in the second, third slot empty
    void ApplyRemote(void* actor, uint64_t id, int tier, bool first)
    {
        uint32_t item = g_cfg.tiers[tier];
        int v = api->EquipWeapon(actor, 1, g_cfg.vitalShockItem, 0);
        int w = api->EquipWeapon(actor, 0, item, 1);
        if (first) w = api->EquipWeapon(actor, 0, item, 1) && w;
        int c = api->ClearWeaponSlot(actor, 2);
        GG_LOG("remote %llu tier %d/%zu weapon %u -> secondary %s weapon %s clear %s", (unsigned long long)id,
               tier + 1, g_cfg.tiers.size(), item, v ? "ok" : "FAILED", w ? "ok" : "FAILED", c ? "ok" : "FAILED");
    }

    int Remotes(S4Player* out, int cap)
    {
        S4Player all[64];
        int n = api->EnumPlayers(all, 64), k = 0;
        for (int i = 0; i < n && k < cap; ++i)
            if (!all[i].isLocal && all[i].id != g_localId) out[k++] = all[i];
        return k;
    }

    void SyncAllRemotes()
    {
        S4Player p[64];
        int n = Remotes(p, 64);
        for (int i = 0; i < n; ++i)
        {
            RemoteState& st = Track(p[i].id, p[i].actor);
            ApplyRemote(p[i].actor, p[i].id, st.tier, !st.applied);
            st.applied = true;
        }
        GG_LOG("synced %d remote players", n);
    }

    void ApplyAll(void* actor)
    {
        g_applied = true;
        int s = api->EquipSkill(actor, 0, g_cfg.skillItem);
        int v = api->EquipWeapon(actor, 1, g_cfg.vitalShockItem, 0);
        GG_LOG("skill %u -> %s, secondary %u -> %s", g_cfg.skillItem, s ? "ok" : "FAILED",
               g_cfg.vitalShockItem, v ? "ok" : "FAILED");
        // The client sometimes ignores the first weapon select after a skill change, so it's done twice
        ApplyTier(actor);
        ApplyTier(actor);
        int c = api->ClearWeaponSlot(actor, 2);
        GG_LOG("third slot cleared -> %s", c ? "ok" : "FAILED");
        SyncAllRemotes();
    }

    void ApplyServerTiers(void* actor)
    {
        g_serverTierDirty = false;
        auto local = g_serverTier.find(g_localId);
        if (local != g_serverTier.end() && ClampTier(local->second) != g_tier)
        {
            g_tier = ClampTier(local->second);
            ApplyTier(actor);
        }

        S4Player p[64];
        int n = Remotes(p, 64);
        for (int i = 0; i < n; ++i)
        {
            auto it = g_serverTier.find(p[i].id);
            if (it == g_serverTier.end()) continue;
            RemoteState& st = Track(p[i].id, p[i].actor);
            int t = ClampTier(it->second);
            if (st.tier == t) continue;
            st.tier = t;
            if (st.applied) ApplyRemote(p[i].actor, p[i].id, t, false);
        }
    }

    bool ReadConfig(const uint8_t* trailer, uint32_t size)
    {
        if (!trailer || size < 4 || size % 4) return false;
        const int32_t* v = reinterpret_cast<const int32_t*>(trailer);
        int32_t count = v[0];
        if (count < 1 || static_cast<uint32_t>(count + 4) * 4 != size) return false;

        Config c;
        c.tiers.assign(v + 1, v + 1 + count);
        c.vitalShockItem = static_cast<uint32_t>(v[count + 1]);
        c.vitalShockAttrib = v[count + 2];
        c.skillItem = static_cast<uint32_t>(v[count + 3]);
        bool changed = !g_haveCfg || c.tiers != g_cfg.tiers || c.vitalShockItem != g_cfg.vitalShockItem ||
                       c.vitalShockAttrib != g_cfg.vitalShockAttrib || c.skillItem != g_cfg.skillItem;
        g_cfg = c;
        g_haveCfg = true;
        g_tier = ClampTier(g_tier);
        if (changed)
            GG_LOG("server config: %zu tiers, vs=%u vsAttrib=%d skill=%u", g_cfg.tiers.size(),
                   g_cfg.vitalShockItem, g_cfg.vitalShockAttrib, g_cfg.skillItem);
        return true;
    }

    // ---- Mode callbacks ----

    void S4CALL OnRoomEnter(uint32_t roomId)
    {
        GG_LOG("entered gun game room %u", roomId);
        g_serverTier.clear();
        g_serverTierDirty = false;
        ResetMatch();
    }

    void S4CALL OnRoomLeave()
    {
        g_serverTier.clear();
        ResetMatch();
    }

    void S4CALL OnBriefing(const S4BriefingPlayer* players, int32_t count, const uint8_t* trailer, uint32_t size)
    {
        if (trailer && !ReadConfig(trailer, size)) GG_LOG("bad config trailer (%u bytes)", size);
        if (count < 0 || !players) return;
        std::map<uint64_t, int> tiers;
        for (int32_t i = 0; i < count; ++i) tiers[players[i].id] = static_cast<int>(players[i].score);
        g_serverTier.swap(tiers);
        g_serverTierDirty = true;
    }

    void S4CALL OnMatchStart(void* actor)
    {
        ResetMatch();
        g_localId = api->LocalPlayerId();
        g_matchStartTick = GetTickCount();
        GG_LOG("match start, local %llu actor %p, server config %d", (unsigned long long)g_localId, actor,
               g_haveCfg ? 1 : 0);
    }

    void S4CALL OnTick(void* actor)
    {
        if (!actor) return;
        if (!g_applied)
        {
            // Wait for the client to finish loading the player's own weapons, otherwise it overwrites ours
            if (!g_haveCfg) return;
            DWORD waited = GetTickCount() - g_matchStartTick;
            if (!api->WeaponsReady(actor) && waited < 3000) return;
            g_tier = ServerTier(g_localId);
            GG_LOG("start at tier %d after %lu ms", g_tier + 1, waited);
            ApplyAll(actor);
            return;
        }
        if (g_serverTierDirty) ApplyServerTiers(actor);
    }

    // Players who join mid-match get their weapons once they've loaded in. Before our own loadout is set,
    // SyncAllRemotes does everyone at once instead
    void S4CALL OnPlayerReady(const S4Player* p)
    {
        if (p->isLocal || p->id == g_localId || !g_applied) return;
        RemoteState& st = Track(p->id, p->actor);
        if (st.applied) return;
        st.applied = true;
        GG_LOG("remote %llu appeared mid-match", (unsigned long long)p->id);
        ApplyRemote(p->actor, p->id, st.tier, true);
    }

    void S4CALL OnPlayerLeft(uint64_t id)
    {
        if (g_remote.erase(id)) GG_LOG("remote %llu left", (unsigned long long)id);
    }

    // Tiers here are still from before this kill. The server promotes the killer unless it was a Vital Shock
    // kill, which demotes the victim instead, and the match is won by a kill made on the last tier
    void S4CALL OnKill(uint64_t killer, uint64_t target, int32_t attrib)
    {
        if (!g_haveCfg || g_cfg.tiers.empty() || killer == target) return;
        bool demotion = attrib == g_cfg.vitalShockAttrib;

        if (!demotion && killer == g_localId)
        {
            auto it = g_serverTier.find(killer);
            int before = it == g_serverTier.end() ? 0 : it->second;
            if (before == static_cast<int>(g_cfg.tiers.size()) - 1)
            {
                GG_LOG("winning kill on %llu", (unsigned long long)target);
                api->PlayEffect(S4_EFFECT_KILLED_LEADER);
                api->ShowCenterMessage("YOU HAVE WON THE MATCH!");
            }
        }
        else if (demotion && target == g_localId)
        {
            int before = ServerTier(target);
            if (before <= 0) return;
            GG_LOG("demoted by %llu, tier %d -> %d", (unsigned long long)killer, before + 1, before);
            api->PlayEffect(S4_EFFECT_LEADER_DOWN);
            api->ShowCenterMessage("RANK DOWN!");
        }
    }

    void S4CALL OnMatchEnd()
    {
        GG_LOG("match end");
        ResetMatch();
    }
}

// Read by other plugins that need the standings: a player's tier from the last briefing (-1 when unknown),
// the number of tiers and the Vital Shock item that demotes
S4_PLUGIN_EXPORT int32_t S4CALL GunGame_Tier(uint64_t id)
{
    auto it = g_serverTier.find(id);
    return it == g_serverTier.end() ? -1 : ClampTier(it->second);
}

S4_PLUGIN_EXPORT int32_t S4CALL GunGame_TierCount()
{
    return static_cast<int32_t>(g_cfg.tiers.size());
}

S4_PLUGIN_EXPORT uint32_t S4CALL GunGame_VitalItem()
{
    return g_cfg.vitalShockItem;
}

S4_PLUGIN_EXPORT int32_t S4CALL S4Plugin_Register(const S4PluginApi* a)
{
    if (!a || a->version < 3 || a->size < sizeof(S4PluginApi)) return 0;
    api = a;

    S4ModeDesc d = {};
    d.size = sizeof(d);
    d.wireRule = 11;
    d.baseRule = S4_RULE_BATTLE_ROYAL;
    d.flags = S4_MODE_SERVER_SCORE;
    d.name = "Gun Game";
    d.label = "GG";
    d.trailerMagic = 0x31544747; // "GGT1", has to match the server's Gun Game briefing
    d.OnRoomEnter = OnRoomEnter;
    d.OnRoomLeave = OnRoomLeave;
    d.OnBriefing = OnBriefing;
    d.OnMatchStart = OnMatchStart;
    d.OnTick = OnTick;
    d.OnMatchEnd = OnMatchEnd;
    d.OnPlayerReady = OnPlayerReady;
    d.OnPlayerLeft = OnPlayerLeft;
    d.OnKill = OnKill;
    if (!api->RegisterMode(&d))
    {
        GG_LOG("mode registration failed");
        return 0;
    }
    GG_LOG("registered");
    return 1;
}
