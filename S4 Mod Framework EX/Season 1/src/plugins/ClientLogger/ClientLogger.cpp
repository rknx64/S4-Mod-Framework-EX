// Client Logger: writes everything the client reports or does to clientlog.txt. That covers its own log and console
// lines, chat/system lines, packets sent and received, sounds, effects, announcer lines, HUD messages, disconnects and
// shop purchases
#include <windows.h>
#include <intrin.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include <algorithm>
#include "S4PluginAPI.h"

#pragma intrinsic(_ReturnAddress)

// Used by the naked detours below, so they live outside the namespace
static void* g_origGameLog = nullptr;
static void* g_origConsole = nullptr;
static void __cdecl OnGameLogFmt(void* caller, const char* fmt, va_list ap);
static void __cdecl OnConsoleFmt(void* caller, const char* fmt, va_list ap);

namespace
{
    const S4PluginApi* api = nullptr;

    // ---- Game addresses ----

    constexpr uintptr_t ADDR_CHAT_LOBBY  = 0x0049C7B0;
    constexpr uintptr_t ADDR_CHAT_GAME   = 0x0049C8E0;
    constexpr uintptr_t ADDR_DISCONNECT  = 0x00AD33C0;
    constexpr uintptr_t ADDR_GAME_LOG    = 0x00B78A50;
    constexpr uintptr_t ADDR_CONSOLE     = 0x00B81040;
    constexpr uintptr_t ADDR_RMI_SEND    = 0x00B17840;
    constexpr uintptr_t ADDR_VIZ_RECV    = 0x00B243C0;
    constexpr uintptr_t ADDR_VIZ_THUNK   = 0x00B2DA20;
    constexpr uintptr_t ADDR_ANNOUNCER   = 0x007B95C0;
    constexpr uintptr_t ADDR_CENTER_A    = 0x0075ABA0;
    constexpr uintptr_t ADDR_CENTER_B    = 0x0075C0A0;
    constexpr uintptr_t ADDR_KILL_FEED   = 0x006D9140;
    constexpr uintptr_t ADDR_SOUND       = 0x00596330;
    constexpr uintptr_t ADDR_SEQUENCE    = 0x005907E0;
    constexpr uintptr_t ADDR_ITEMINFO_MGR = 0x010E1944;
    constexpr uintptr_t ADDR_ITEMINFO_GET = 0x00BE02F0;

    // Shop purchase request and the server's answer
    constexpr int RMI_BUY_REQ = 0xC366;
    constexpr int RMI_BUY_ACK = 0xEA87;

    // Server is always host 1, everyone else is a peer
    constexpr int SERVER_HOST_ID = 1;

    // Packet handlers for each message group the server and peers send
    constexpr int STUB_COUNT = 6;
    constexpr int STUB_P2P = 5;
    constexpr int STUB_GAME = 2;
    const uintptr_t kStubAddr[STUB_COUNT] = { 0x00A3AD60, 0x00A4C3A0, 0x00A997B0, 0x00AB9390, 0x00AF5C20, 0x00AF7950 };
    const char* const kStubName[STUB_COUNT] = { "Auth", "Chat", "GameServer", "GameRule", "Room", "P2P" };

    // ---- Config ----

    struct Config
    {
        int chat = 1, debugString = 1, gameLog = 1, console = 1, disconnect = 1;
        int send = 1, recv = 1, recvParams = 1, p2p = 0, proudInternal = 0;
        int hexDump = 1, hexDumpBytes = 64;
        int announcer = 1, centerMessage = 1, killFeed = 1, sound = 1, effect = 1;
        int callers = 1, rateLimit = 10;
        int shop = 1;
        int perTagFiles = 0;
        std::vector<std::string> tags, excludeTags;
    };

    Config g_cfg;

    const char kDefaultIni[] =
        "; Client Logger settings. 1 = on, 0 = off\r\n"
        "[Log]\r\n"
        "; Chat and system lines the client prints\r\n"
        "Chat=1\r\n"
        "; OutputDebugString text\r\n"
        "DebugString=1\r\n"
        "; The client's internal log lines, like [ ERROR ] messages\r\n"
        "GameLog=1\r\n"
        "; The client's dev console lines, like game state changes\r\n"
        "Console=1\r\n"
        "; Disconnects with their reason and call stack\r\n"
        "Disconnect=1\r\n"
        "; Packets sent\r\n"
        "Send=1\r\n"
        "; Packets received\r\n"
        "Recv=1\r\n"
        "; Decoded fields of received packets\r\n"
        "RecvParams=1\r\n"
        "; Packets to and from other players (very noisy)\r\n"
        "P2P=0\r\n"
        "; Network library internal packets (very noisy)\r\n"
        "ProudInternal=0\r\n"
        "; Raw packet bytes\r\n"
        "HexDump=1\r\n"
        "HexDumpBytes=64\r\n"
        "; Announcer effects and voice lines\r\n"
        "Announcer=1\r\n"
        "; Messages in the middle of the screen\r\n"
        "CenterMessage=1\r\n"
        "; Kill feed lines\r\n"
        "KillFeed=1\r\n"
        "; Every sound played\r\n"
        "Sound=1\r\n"
        "; Every effect sequence (.seq) played\r\n"
        "Effect=1\r\n"
        "; Items bought from the shop, with their item id and name, and the server's answer\r\n"
        "Shop=1\r\n"
        "; Adds the game address each call came from\r\n"
        "Callers=1\r\n"
        "; Most lines per second for the same thing (same packet, sound, message), 0 = no limit\r\n"
        "RateLimit=10\r\n"
        "\r\n"
        "[Plugins]\r\n"
        "; Lines the framework and game mode plugins log, like [GunGame] ...\r\n"
        "; Only log these names, comma separated. Empty = all\r\n"
        "Only=\r\n"
        "; Never log these names, comma separated\r\n"
        "Skip=\r\n"
        "; 1 = also write each one to its own file in logs\\, like logs\\GunGame.log\r\n"
        "SeparateFiles=0\r\n";

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return static_cast<char>(tolower(ch)); });
        return s;
    }

    std::vector<std::string> ReadList(const char* key, const char* path)
    {
        char buf[1024] = {};
        GetPrivateProfileStringA("Plugins", key, "", buf, sizeof(buf), path);
        std::vector<std::string> out;
        std::string item;
        for (const char* s = buf;; ++s)
        {
            if (*s == ',' || *s == 0)
            {
                size_t a = item.find_first_not_of(" \t"), b = item.find_last_not_of(" \t");
                if (a != std::string::npos) out.push_back(Lower(item.substr(a, b - a + 1)));
                item.clear();
                if (!*s) break;
            }
            else item += *s;
        }
        return out;
    }

    void LoadConfig()
    {
        std::string path = std::string(api->PluginDir()) + "ClientLogger.ini";
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            FILE* f = fopen(path.c_str(), "wb");
            if (f)
            {
                fwrite(kDefaultIni, 1, sizeof(kDefaultIni) - 1, f);
                fclose(f);
            }
        }
        const char* p = path.c_str();
        auto get = [p](const char* key, int def) { return static_cast<int>(GetPrivateProfileIntA("Log", key, def, p)); };
        g_cfg.chat          = get("Chat", 1);
        g_cfg.debugString   = get("DebugString", 1);
        g_cfg.gameLog       = get("GameLog", 1);
        g_cfg.console       = get("Console", 1);
        g_cfg.disconnect    = get("Disconnect", 1);
        g_cfg.send          = get("Send", 1);
        g_cfg.recv          = get("Recv", 1);
        g_cfg.recvParams    = get("RecvParams", 1);
        g_cfg.p2p           = get("P2P", 0);
        g_cfg.proudInternal = get("ProudInternal", 0);
        g_cfg.hexDump       = get("HexDump", 1);
        g_cfg.hexDumpBytes  = get("HexDumpBytes", 64);
        g_cfg.announcer     = get("Announcer", 1);
        g_cfg.centerMessage = get("CenterMessage", 1);
        g_cfg.killFeed      = get("KillFeed", 1);
        g_cfg.sound         = get("Sound", 1);
        g_cfg.effect        = get("Effect", 1);
        g_cfg.shop          = get("Shop", 1);
        g_cfg.callers       = get("Callers", 1);
        g_cfg.rateLimit     = get("RateLimit", 10);
        g_cfg.perTagFiles   = static_cast<int>(GetPrivateProfileIntA("Plugins", "SeparateFiles", 0, p));
        g_cfg.tags          = ReadList("Only", p);
        g_cfg.excludeTags   = ReadList("Skip", p);
        if (g_cfg.hexDumpBytes < 0) g_cfg.hexDumpBytes = 0;
        if (g_cfg.hexDumpBytes > 1024) g_cfg.hexDumpBytes = 1024;
        if (g_cfg.rateLimit < 0) g_cfg.rateLimit = 0;
    }

    // ---- Guarded memory access, kept free of C++ objects so __try is allowed ----

    void CopyA(const char* s, char* out, size_t cap)
    {
        if (!s) { strcpy_s(out, cap, "(null)"); return; }
        __try
        {
            size_t i = 0;
            for (; i + 1 < cap && s[i]; ++i) out[i] = s[i];
            out[i] = 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(out, cap, "(bad)"); }
    }

    bool CopyWRaw(const wchar_t* s, wchar_t* out, size_t cap)
    {
        __try
        {
            size_t i = 0;
            for (; i + 1 < cap && s[i]; ++i) out[i] = s[i];
            out[i] = 0;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; return false; }
    }

    void CopyW(const wchar_t* s, char* out, size_t cap)
    {
        if (!s) { strcpy_s(out, cap, "(null)"); return; }
        static thread_local wchar_t tmp[2048];
        if (!CopyWRaw(s, tmp, _countof(tmp))) { strcpy_s(out, cap, "(bad)"); return; }
        int n = WideCharToMultiByte(CP_UTF8, 0, tmp, -1, out, static_cast<int>(cap), nullptr, nullptr);
        if (n <= 0) out[0] = 0;
        out[cap - 1] = 0;
    }

    bool FormatRaw(char* out, size_t cap, const char* fmt, va_list ap)
    {
        __try
        {
            int n = vsnprintf(out, cap, fmt, ap);
            if (n < 0) out[0] = 0;
            out[cap - 1] = 0;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { out[0] = 0; return false; }
    }

    bool WriteByte(void* p, uint8_t v)
    {
        __try { *static_cast<volatile uint8_t*>(p) = v; return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    template <typename T> T Read(const void* p, T def = T())
    {
        T v = def;
        if (!p || !api->ReadMemory(p, &v, sizeof(T))) return def;
        return v;
    }

    void TrimNewlines(char* s)
    {
        size_t n = strlen(s);
        while (n && (s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
    }

    // ---- Output ----

    CRITICAL_SECTION g_fileLock;
    FILE* g_file = nullptr;
    std::string g_gameDir;
    std::unordered_map<std::string, FILE*>* g_tagFiles = nullptr;

    void WriteTo(FILE* f, const char* prefix, const char* line)
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(f, "[%02d:%02d:%02d.%03d] [t%lu] %s%s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                GetCurrentThreadId(), prefix, line);
        fflush(f);
    }

    void WriteFileLine(const char* line)
    {
        EnterCriticalSection(&g_fileLock);
        if (g_file) WriteTo(g_file, "", line);
        LeaveCriticalSection(&g_fileLock);
    }

    bool Listed(const std::vector<std::string>& list, const std::string& tag)
    {
        return std::find(list.begin(), list.end(), tag) != list.end();
    }

    // Framework and plugin Log lines
    void S4CALL OnPluginLog(const char* tag, const char* text)
    {
        if (!tag || !text) return;
        std::string low = Lower(tag);
        if (!g_cfg.tags.empty() && !Listed(g_cfg.tags, low)) return;
        if (Listed(g_cfg.excludeTags, low)) return;

        std::string prefix = std::string("[") + tag + "] ";
        EnterCriticalSection(&g_fileLock);
        if (g_file) WriteTo(g_file, prefix.c_str(), text);
        if (g_cfg.perTagFiles)
        {
            FILE*& f = (*g_tagFiles)[low];
            if (!f)
            {
                CreateDirectoryA((g_gameDir + "logs").c_str(), nullptr);
                f = fopen((g_gameDir + "logs\\" + tag + ".log").c_str(), "a");
            }
            if (f) WriteTo(f, "", text);
        }
        LeaveCriticalSection(&g_fileLock);
    }

    bool OpenLogFile()
    {
        InitializeCriticalSection(&g_fileLock);
        std::string dir(api->PluginDir());
        if (dir.size() > 1)
        {
            size_t p = dir.find_last_of("\\/", dir.size() - 2);
            dir = p == std::string::npos ? std::string() : dir.substr(0, p + 1);
        }
        g_gameDir = dir;
        g_tagFiles = new std::unordered_map<std::string, FILE*>();
        g_file = fopen((dir + "clientlog.txt").c_str(), "a");
        return g_file != nullptr;
    }

    struct Rate { DWORD start; uint32_t count; uint32_t suppressed; };

    SRWLOCK g_rateLock = SRWLOCK_INIT;
    std::unordered_map<std::string, Rate>* g_rates = nullptr;
    thread_local bool t_writing = false;

    // False if this key already had RateLimit lines in the last second. carried gets how many were dropped before this one
    bool Allow(const char* key, uint32_t* carried)
    {
        *carried = 0;
        if (g_cfg.rateLimit <= 0) return true;
        DWORD now = GetTickCount();
        AcquireSRWLockExclusive(&g_rateLock);
        Rate& r = (*g_rates)[key];
        if (r.count == 0 || now - r.start >= 1000)
        {
            r.start = now;
            r.count = 0;
        }
        bool ok = ++r.count <= static_cast<uint32_t>(g_cfg.rateLimit);
        if (ok) { *carried = r.suppressed; r.suppressed = 0; }
        else ++r.suppressed;
        ReleaseSRWLockExclusive(&g_rateLock);
        return ok;
    }

    void Emit(const char* key, void* caller, const char* fmt, ...)
    {
        if (t_writing) return;
        uint32_t carried = 0;
        if (key && !Allow(key, &carried)) return;

        static thread_local char line[8192];
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(line, sizeof(line), fmt, ap);
        va_end(ap);
        size_t len = n < 0 ? 0 : (static_cast<size_t>(n) < sizeof(line) ? static_cast<size_t>(n) : sizeof(line) - 1);
        line[len] = 0;
        if (caller && g_cfg.callers && len + 1 < sizeof(line))
        {
            int w = _snprintf_s(line + len, sizeof(line) - len, _TRUNCATE, " @%08X",
                                static_cast<unsigned>(reinterpret_cast<uintptr_t>(caller)));
            if (w > 0) len += w;
        }
        if (carried && len + 1 < sizeof(line))
            _snprintf_s(line + len, sizeof(line) - len, _TRUNCATE, " (+%u suppressed)", carried);

        t_writing = true;
        WriteFileLine(line);
        t_writing = false;
    }

    std::string KeyOf(const char* kind, const char* name)
    {
        std::string k(kind);
        k += ':';
        k += name;
        return k;
    }

    // Where a network message keeps its bytes
    bool MsgBytes(const void* msg, const uint8_t** data, int32_t* len)
    {
        *data = nullptr;
        *len = 0;
        if (!msg) return false;
        const uint8_t* m = static_cast<const uint8_t*>(msg);
        if (uintptr_t ext = Read<uintptr_t>(m + 0xC))
        {
            *data = reinterpret_cast<const uint8_t*>(ext);
            *len = Read<int32_t>(m + 0x10);
        }
        else if (uintptr_t arr = Read<uintptr_t>(m + 8))
        {
            uintptr_t buf = Read<uintptr_t>(reinterpret_cast<const void*>(arr));
            if (!buf) return false;
            *data = reinterpret_cast<const uint8_t*>(Read<uintptr_t>(reinterpret_cast<const void*>(buf + 8)));
            *len = Read<int32_t>(reinterpret_cast<const void*>(buf + 0xC));
        }
        return *data && *len >= 0 && *len <= (1 << 24);
    }

    // Raw bytes of a network message as " len=N hex=..."
    void HexOf(const void* msg, char* out, size_t cap)
    {
        out[0] = 0;
        if (!g_cfg.hexDump) return;
        const uint8_t* data = nullptr;
        int32_t len = 0;
        if (!MsgBytes(msg, &data, &len)) return;

        uint8_t bytes[1024];
        int shown = len < g_cfg.hexDumpBytes ? len : g_cfg.hexDumpBytes;
        if (shown > 0 && !api->ReadMemory(data, bytes, static_cast<uint32_t>(shown))) shown = 0;

        int w = _snprintf_s(out, cap, _TRUNCATE, " len=%d", len);
        size_t pos = w > 0 ? static_cast<size_t>(w) : 0;
        if (shown > 0 && pos + 6 < cap)
        {
            memcpy(out + pos, " hex=", 5);
            pos += 5;
            static const char hex[] = "0123456789ABCDEF";
            for (int i = 0; i < shown && pos + 4 < cap; ++i)
            {
                if (i) out[pos++] = ' ';
                out[pos++] = hex[bytes[i] >> 4];
                out[pos++] = hex[bytes[i] & 15];
            }
            out[pos] = 0;
            if (shown < len && pos + 5 < cap) strcat_s(out, cap, " ...");
        }
    }

    // ---- Shop ----

    using ItemInfoGetFn = void* (__fastcall*)(void* mgr, void* edx, uint32_t item);

    // The item's display name from the client's item table, kept free of C++ objects so __try is allowed
    void ItemName(uint32_t item, char* out, size_t cap)
    {
        strcpy_s(out, cap, "?");
        __try
        {
            void* mgr = *reinterpret_cast<void**>(ADDR_ITEMINFO_MGR);
            if (!mgr) return;
            const uint8_t* info = static_cast<const uint8_t*>(
                reinterpret_cast<ItemInfoGetFn>(ADDR_ITEMINFO_GET)(mgr, nullptr, item));
            if (!info)
            {
                strcpy_s(out, cap, "(not in the item table)");
                return;
            }
            const uint8_t* s = *reinterpret_cast<const uint8_t* const*>(info + 0xC);
            if (!s) return;
            // Short names sit in the string itself, longer ones behind a pointer
            uint32_t reserved = *reinterpret_cast<const uint32_t*>(s + 0x18);
            const char* text = reserved >= 16 ? *reinterpret_cast<const char* const*>(s + 4)
                                              : reinterpret_cast<const char*>(s + 4);
            size_t i = 0;
            for (; i + 1 < cap && text[i]; ++i) out[i] = text[i];
            out[i] = 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(out, cap, "(bad)"); }
    }

    const char* PriceName(uint32_t t)
    {
        switch (t)
        {
        case 1: return "PEN";
        case 2: return "AP";
        case 3: return "Premium";
        case 4: return "None";
        case 5: return "CP";
        }
        return "?";
    }

    const char* PeriodName(uint32_t t)
    {
        switch (t)
        {
        case 1: return "permanent";
        case 2: return "hours";
        case 3: return "days";
        case 4: return "units";
        }
        return "?";
    }

    const char* BuyResultName(uint8_t r)
    {
        switch (r)
        {
        case 0: return "DBError";
        case 1: return "NotEnoughMoney";
        case 2: return "UnknownItem";
        case 3: return "OK";
        }
        return "?";
    }

    // Each shop item is: item id, price type, period type, period, color, effect
    constexpr int SHOP_ITEM_BYTES = 19;

    struct ShopItem { uint32_t item, price, periodType; uint16_t period; uint8_t color; uint32_t effect; };

    ShopItem ReadShopItem(const uint8_t* p)
    {
        ShopItem s;
        memcpy(&s.item, p, 4);
        memcpy(&s.price, p + 4, 4);
        memcpy(&s.periodType, p + 8, 4);
        memcpy(&s.period, p + 12, 2);
        s.color = p[14];
        memcpy(&s.effect, p + 15, 4);
        return s;
    }

    void EmitShopItem(const char* what, const ShopItem& s, const char* tail)
    {
        char name[256];
        ItemName(s.item, name, sizeof(name));
        Emit(nullptr, nullptr, "shop %s item=%u '%s' price=%s period=%u %s color=%u effect=%u%s", what, s.item, name,
             PriceName(s.price), s.period, PeriodName(s.periodType), s.color, s.effect, tail);
    }

    // The request lists every item in the basket; the answer repeats one item with its result and new inventory ids
    void LogShop(bool ack, int rmiId, const void* msg)
    {
        const uint8_t* data = nullptr;
        int32_t len = 0;
        uint8_t buf[2048];
        if (!MsgBytes(msg, &data, &len) || len <= 0) return;
        int n = len < static_cast<int32_t>(sizeof(buf)) ? len : static_cast<int>(sizeof(buf));
        if (!api->ReadMemory(data, buf, static_cast<uint32_t>(n))) return;
        int pos = n >= 2 && (buf[0] | buf[1] << 8) == rmiId ? 2 : 0;
        int32_t count = 0;
        if (pos + 4 > n) return;
        memcpy(&count, buf + pos, 4);
        pos += 4;
        if (!ack)
        {
            if (count < 0 || pos + count * SHOP_ITEM_BYTES > n)
            {
                Emit(nullptr, nullptr, "shop buy: unreadable request, %d items in %d bytes", count, n);
                return;
            }
            for (int k = 0; k < count; ++k, pos += SHOP_ITEM_BYTES)
                EmitShopItem("buy", ReadShopItem(buf + pos), "");
            return;
        }
        if (count < 0 || pos + count * 8 + 1 + SHOP_ITEM_BYTES > n)
        {
            Emit(nullptr, nullptr, "shop answer: unreadable, %d ids in %d bytes", count, n);
            return;
        }
        char tail[256];
        int w = _snprintf_s(tail, sizeof(tail), _TRUNCATE, " result=%s ids=", BuyResultName(buf[pos + count * 8]));
        size_t at = w > 0 ? static_cast<size_t>(w) : 0;
        for (int k = 0; k < count && at + 1 < sizeof(tail); ++k)
        {
            uint64_t id;
            memcpy(&id, buf + pos + k * 8, 8);
            int c = _snprintf_s(tail + at, sizeof(tail) - at, _TRUNCATE, k ? ",%llu" : "%llu", id);
            if (c <= 0) break;
            at += c;
        }
        if (!count) strcat_s(tail, " (none)");
        EmitShopItem("answer", ReadShopItem(buf + pos + count * 8 + 1), tail);
    }

    // ---- Chat and system lines ----

    using ChatSinkFn = void (__stdcall*)(int level, unsigned a, unsigned b, const char* tag, const char* msg);
    ChatSinkFn g_origChatLobby = nullptr;
    ChatSinkFn g_origChatGame = nullptr;

    void LogChat(const char* where, int level, unsigned a, unsigned b, const char* tag, const char* msg, void* caller)
    {
        char t[128], m[1024];
        CopyA(tag, t, sizeof(t));
        CopyA(msg, m, sizeof(m));
        Emit("chat", caller, "chat %s level=%d a=%u b=%u tag='%s' msg='%s'", where, level, a, b, t, m);
    }

    void __stdcall HookChatLobby(int level, unsigned a, unsigned b, const char* tag, const char* msg)
    {
        LogChat("lobby", level, a, b, tag, msg, _ReturnAddress());
        g_origChatLobby(level, a, b, tag, msg);
    }

    void __stdcall HookChatGame(int level, unsigned a, unsigned b, const char* tag, const char* msg)
    {
        LogChat("game", level, a, b, tag, msg, _ReturnAddress());
        g_origChatGame(level, a, b, tag, msg);
    }

    // ---- OutputDebugString ----

    void (WINAPI* g_origOutputDebugStringA)(LPCSTR) = nullptr;

    void WINAPI HookOutputDebugStringA(LPCSTR s)
    {
        if (!t_writing)
        {
            char m[2048];
            CopyA(s, m, sizeof(m));
            TrimNewlines(m);
            Emit("debug", _ReturnAddress(), "debug '%s'", m);
        }
        g_origOutputDebugStringA(s);
    }

    // ---- Disconnects ----

    using DisconnectFn = void (__fastcall*)(void* self, void* edx, int a, int b, int* reason);
    DisconnectFn g_origDisconnect = nullptr;

    void __fastcall HookDisconnect(void* self, void* edx, int a, int b, int* reason)
    {
        int r = Read<int>(reason, -1);
        Emit(nullptr, _ReturnAddress(), "disconnect reason=%d a=%08X b=%08X", r, a, b);
        void* frames[24] = {};
        USHORT n = CaptureStackBackTrace(0, 24, frames, nullptr);
        for (USHORT i = 0; i < n; ++i)
        {
            char where[128] = {};
            api->DescribeAddress(frames[i], where, sizeof(where));
            Emit(nullptr, nullptr, "  frame %u: %s", i, where);
        }
        // 42 is the client's own hack check, the call stack shows which check fired
        if (r == 42) Emit(nullptr, nullptr, "disconnect: the client kicked itself for hacking (reason 42)");
        g_origDisconnect(self, edx, a, b, reason);
    }

    // ---- Packets ----

    // The handler reading a packet on this thread, so the receive notifier knows which group it came from
    thread_local int t_stub = -1;
    thread_local void* t_recvMsg = nullptr;

    using StubFn = bool (__fastcall*)(void* self, void* edx, void* msg, void* hostTag);
    StubFn g_stubOrig[STUB_COUNT] = {};

    using VizRecvFn = void (__fastcall*)(void* self, void* edx, int remote, int rmiId, const wchar_t* name,
                                         const wchar_t* params);
    VizRecvFn g_origVizRecv = nullptr;

    using RmiSendFn = bool (__fastcall*)(void* self, void* edx, const int* remotes, int count, void* ctx, void* msg,
                                         const wchar_t* name, int rmiId);
    RmiSendFn g_origRmiSend = nullptr;

    bool WantStub(int stub) { return stub != STUB_P2P || g_cfg.p2p; }

    void CheckVizOnce(void* stub)
    {
        static LONG done = 0;
        if (InterlockedExchange(&done, 1)) return;
        uintptr_t core = Read<uintptr_t>(static_cast<uint8_t*>(stub) + 8);
        uintptr_t vt = core ? Read<uintptr_t>(reinterpret_cast<void*>(core)) : 0;
        uintptr_t fn = vt ? Read<uintptr_t>(reinterpret_cast<void*>(vt + 0x38)) : 0;
        if (fn == ADDR_VIZ_THUNK || fn == ADDR_VIZ_RECV)
            Emit(nullptr, nullptr, "clientlogger: packet receive hook ok");
        else
            Emit(nullptr, nullptr, "clientlogger: WARNING packet receive notifier is %08X, received packets may not be logged",
                 static_cast<unsigned>(fn));
    }

    template <int I> bool __fastcall HookStub(void* self, void* edx, void* msg, void* hostTag)
    {
        // Makes the handler decode the packet's fields into text for the receive notifier
        if ((g_cfg.recvParams || (g_cfg.shop && I == STUB_GAME)) && WantStub(I))
            WriteByte(static_cast<uint8_t*>(self) + 0xD, 1);
        CheckVizOnce(self);
        int prevStub = t_stub;
        void* prevMsg = t_recvMsg;
        t_stub = I;
        t_recvMsg = msg;
        bool r = g_stubOrig[I](self, edx, msg, hostTag);
        t_stub = prevStub;
        t_recvMsg = prevMsg;
        return r;
    }

    template <int I> bool HookStubAt()
    {
        return api->HookFunction(reinterpret_cast<void*>(kStubAddr[I]), reinterpret_cast<void*>(&HookStub<I>),
                                 reinterpret_cast<void**>(&g_stubOrig[I])) != 0;
    }

    // Runs after a handler reads a packet and before it acts on it
    void __fastcall HookVizRecv(void* self, void* edx, int remote, int rmiId, const wchar_t* name, const wchar_t* params)
    {
        int stub = t_stub;
        bool peer = stub == STUB_P2P || remote != SERVER_HOST_ID;
        if (g_cfg.shop && !peer && rmiId == RMI_BUY_ACK) LogShop(true, rmiId, t_recvMsg);
        if (g_cfg.recv && (!peer || g_cfg.p2p))
        {
            static thread_local char n[256], p[2048], hex[4096];
            CopyW(name, n, sizeof(n));
            p[0] = 0;
            if (params && g_cfg.recvParams) CopyW(params, p, sizeof(p));
            HexOf(t_recvMsg, hex, sizeof(hex));
            Emit(KeyOf("recv", n).c_str(), nullptr, "recv %s %s id=%d from=%d%s%s%s", stub >= 0 ? kStubName[stub] : "?",
                 n, rmiId, remote, p[0] ? " " : "", p, hex);
        }
        g_origVizRecv(self, edx, remote, rmiId, name, params);
    }

    bool __fastcall HookRmiSend(void* self, void* edx, const int* remotes, int count, void* ctx, void* msg,
                                const wchar_t* name, int rmiId)
    {
        bool internal = Read<uint8_t>(static_cast<uint8_t*>(self) + 8) != 0;
        int first = count > 0 ? Read<int>(remotes) : 0;
        bool peer = count > 0 && first != SERVER_HOST_ID;
        if (g_cfg.shop && !internal && !peer && rmiId == RMI_BUY_REQ) LogShop(false, rmiId, msg);
        if (g_cfg.send && (!internal || g_cfg.proudInternal) && (!peer || g_cfg.p2p))
        {
            static thread_local char n[256], to[96], hex[4096];
            CopyW(name, n, sizeof(n));
            size_t pos = 0;
            to[0] = 0;
            for (int i = 0; i < count && i < 8 && pos + 1 < sizeof(to); ++i)
            {
                int w = _snprintf_s(to + pos, sizeof(to) - pos, _TRUNCATE, i ? ",%d" : "%d", Read<int>(remotes + i));
                if (w <= 0) break;
                pos += w;
            }
            HexOf(msg, hex, sizeof(hex));
            Emit(KeyOf("send", n).c_str(), _ReturnAddress(), "send %s id=%d to=%s%s%s", n, rmiId, to,
                 internal ? " internal" : "", hex);
        }
        return g_origRmiSend(self, edx, remotes, count, ctx, msg, name, rmiId);
    }

    // ---- HUD ----

    using AnnouncerFn = void* (__fastcall*)(void* self, void* edx, uint32_t id);
    AnnouncerFn g_origAnnouncer = nullptr;

    void* __fastcall HookAnnouncer(void* self, void* edx, uint32_t id)
    {
        char key[32];
        sprintf_s(key, "announcer:%u", id);
        Emit(key, _ReturnAddress(), "announcer id=0x%X", id);
        return g_origAnnouncer(self, edx, id);
    }

    using CenterFn = void* (__fastcall*)(void* self, void* edx, const char* text);
    CenterFn g_origCenter[2] = {};

    template <int I> void* __fastcall HookCenter(void* self, void* edx, const char* text)
    {
        char t[1024];
        CopyA(text, t, sizeof(t));
        Emit("center", _ReturnAddress(), "center%c '%s'", I ? 'B' : 'A', t);
        return g_origCenter[I](self, edx, text);
    }

    using KillFeedFn = void* (__fastcall*)(void* self, void* edx, int type, uint8_t flag, const char* text);
    KillFeedFn g_origKillFeed = nullptr;

    void* __fastcall HookKillFeed(void* self, void* edx, int type, uint8_t flag, const char* text)
    {
        char t[1024];
        CopyA(text, t, sizeof(t));
        Emit("killfeed", _ReturnAddress(), "killfeed type=%d flag=%u '%s'", type, flag, t);
        return g_origKillFeed(self, edx, type, flag, text);
    }

    // ---- Sounds and effects ----

    using SoundFn = void* (__fastcall*)(void* self, void* edx, const char* file, int type, char force, int* node,
                                        float range, uint8_t flag);
    SoundFn g_origSound = nullptr;

    void* __fastcall HookSound(void* self, void* edx, const char* file, int type, char force, int* node, float range,
                               uint8_t flag)
    {
        char f[512];
        CopyA(file, f, sizeof(f));
        Emit(KeyOf("sound", f).c_str(), _ReturnAddress(), "sound '%s' type=%d%s force=%d range=%.1f flag=%u", f, type,
             type == 1 ? " (3d)" : "", force, static_cast<double>(range), flag);
        return g_origSound(self, edx, file, type, force, node, range, flag);
    }

    using SequenceFn = void* (__fastcall*)(void* self, void* edx, const char* seq, const char* sound, const float* pos);
    SequenceFn g_origSequence = nullptr;

    void* __fastcall HookSequence(void* self, void* edx, const char* seq, const char* sound, const float* pos)
    {
        char s[512], snd[512], where[96] = {};
        CopyA(seq, s, sizeof(s));
        CopyA(sound, snd, sizeof(snd));
        float p[3];
        if (pos && api->ReadMemory(pos, p, sizeof(p)))
            sprintf_s(where, " pos=(%.1f, %.1f, %.1f)", p[0], p[1], p[2]);
        Emit(KeyOf("effect", s).c_str(), _ReturnAddress(), "effect '%s' sound='%s'%s", s, snd, where);
        return g_origSequence(self, edx, seq, sound, pos);
    }

    // ---- Install ----

    int g_hooked = 0, g_failed = 0;

    void CountHook(bool ok) { ok ? ++g_hooked : ++g_failed; }

    template <typename Fn> void Hook(int enabled, uintptr_t addr, Fn detour, Fn* original)
    {
        if (!enabled) return;
        CountHook(api->HookFunction(reinterpret_cast<void*>(addr), reinterpret_cast<void*>(detour),
                                    reinterpret_cast<void**>(original)) != 0);
    }

    void __cdecl InvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {}
}

// The game formats these lines itself, this formats them again from the same arguments

static void __cdecl OnGameLogFmt(void* caller, const char* fmt, va_list ap)
{
    if (t_writing || !fmt) return;
    static thread_local char text[4096];
    FormatRaw(text, sizeof(text), fmt, ap);
    TrimNewlines(text);
    char key[32];
    sprintf_s(key, "gamelog:%p", fmt);
    Emit(key, caller, "gamelog %s", text);
}

static void __cdecl OnConsoleFmt(void* caller, const char* fmt, va_list ap)
{
    if (t_writing || !fmt) return;
    static thread_local char text[4096];
    FormatRaw(text, sizeof(text), fmt, ap);
    TrimNewlines(text);
    char key[32];
    sprintf_s(key, "console:%p", fmt);
    Emit(key, caller, "console %s", text);
}

// Both take (object, fmt, ...) on the stack. These pass the caller, fmt and the arguments after it on, then
// jump to the real function with every register untouched
static __declspec(naked) void HookGameLog()
{
    __asm
    {
        push ebp
        mov ebp, esp
        pushad
        lea eax, [ebp + 10h]
        push eax
        push dword ptr [ebp + 0Ch]
        push dword ptr [ebp + 4]
        call OnGameLogFmt
        add esp, 0Ch
        popad
        pop ebp
        jmp dword ptr [g_origGameLog]
    }
}

static __declspec(naked) void HookConsole()
{
    __asm
    {
        push ebp
        mov ebp, esp
        pushad
        lea eax, [ebp + 10h]
        push eax
        push dword ptr [ebp + 0Ch]
        push dword ptr [ebp + 4]
        call OnConsoleFmt
        add esp, 0Ch
        popad
        pop ebp
        jmp dword ptr [g_origConsole]
    }
}

S4_PLUGIN_EXPORT int32_t S4CALL S4Plugin_Register(const S4PluginApi* a)
{
    if (!a || a->version < 4 || a->size < sizeof(S4PluginApi)) return 0;
    api = a;
    if (!OpenLogFile()) return 0;
    g_rates = new std::unordered_map<std::string, Rate>();
    _set_invalid_parameter_handler(&InvalidParameter);
    LoadConfig();
    api->SetLogSink(&OnPluginLog);

    using NakedFn = void (*)();
    Hook(g_cfg.chat, ADDR_CHAT_LOBBY, &HookChatLobby, &g_origChatLobby);
    Hook(g_cfg.chat, ADDR_CHAT_GAME, &HookChatGame, &g_origChatGame);
    Hook(g_cfg.debugString, reinterpret_cast<uintptr_t>(&OutputDebugStringA), &HookOutputDebugStringA,
         &g_origOutputDebugStringA);
    Hook(g_cfg.disconnect, ADDR_DISCONNECT, &HookDisconnect, &g_origDisconnect);
    Hook(g_cfg.gameLog, ADDR_GAME_LOG, static_cast<NakedFn>(&HookGameLog), reinterpret_cast<NakedFn*>(&g_origGameLog));
    Hook(g_cfg.console, ADDR_CONSOLE, static_cast<NakedFn>(&HookConsole), reinterpret_cast<NakedFn*>(&g_origConsole));
    Hook(g_cfg.send || g_cfg.shop, ADDR_RMI_SEND, &HookRmiSend, &g_origRmiSend);
    if (g_cfg.recv || g_cfg.shop)
    {
        Hook(1, ADDR_VIZ_RECV, &HookVizRecv, &g_origVizRecv);
        CountHook(HookStubAt<0>());
        CountHook(HookStubAt<1>());
        CountHook(HookStubAt<2>());
        CountHook(HookStubAt<3>());
        CountHook(HookStubAt<4>());
        CountHook(HookStubAt<5>());
    }
    Hook(g_cfg.announcer, ADDR_ANNOUNCER, &HookAnnouncer, &g_origAnnouncer);
    Hook(g_cfg.centerMessage, ADDR_CENTER_A, &HookCenter<0>, &g_origCenter[0]);
    Hook(g_cfg.centerMessage, ADDR_CENTER_B, &HookCenter<1>, &g_origCenter[1]);
    Hook(g_cfg.killFeed, ADDR_KILL_FEED, &HookKillFeed, &g_origKillFeed);
    Hook(g_cfg.sound, ADDR_SOUND, &HookSound, &g_origSound);
    Hook(g_cfg.effect, ADDR_SEQUENCE, &HookSequence, &g_origSequence);

    Emit(nullptr, nullptr, "clientlogger: %d hooks installed, %d failed (rate limit %d/s, hex %d bytes, p2p %d)",
         g_hooked, g_failed, g_cfg.rateLimit, g_cfg.hexDump ? g_cfg.hexDumpBytes : 0, g_cfg.p2p);
    return 1;
}
