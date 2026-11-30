// DuelHeadshot - RDR2 ScriptHookRDR2 plugin
// Hüftschuss mit Revolver -> Auto-Aim zielt auf den Kopf statt auf den Torso.
//
// Build: Visual Studio 2019/2022, x64, "Dynamic Library (.dll)", C++17,
// ScriptHookRDR2 SDK (inc\ + lib\ScriptHookRDR2.lib) einbinden,
// Ausgabe-Endung auf .asi ändern. Siehe README.txt.

#include "main.h"
#include "natives.h"
#include "types.h"

namespace MISC = GAMEPLAY;
namespace PAD  = CONTROLS;
namespace TASK = AI;

#include <windows.h>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Konfiguration (DuelHeadshot.ini)
// ---------------------------------------------------------------------------
struct Config
{
    bool  enabled         = true;
    int   toggleKey       = 0x79;     // F10
    float maxDistance     = 25.0f;    // Meter
    float coneAngleDeg    = 35.0f;    // max. Winkel zur Kamerarichtung
    int   shotIntervalMs  = 350;      // Mindestabstand zwischen Schüssen
    int   headBoneId      = 21030;    // SKEL_Head
    float headOffsetZ     = 0.0f;     // Feinjustierung (+ = höher)
    bool  requireLOS      = true;     // nur Ziele mit freier Sichtlinie
    bool  onlyHostile     = false;    // nur Peds, die im Kampf mit dir sind
    bool  skipWhenMounted = true;     // nicht auf dem Pferd aktiv
    std::vector<std::string> weapons;
};

static Config g_cfg;
static std::string g_iniPath;
static HMODULE g_module = nullptr;

static void BuildIniPath()
{
    char path[MAX_PATH] = {};
    GetModuleFileNameA(g_module, path, MAX_PATH);
    std::string p(path);
    size_t dot = p.find_last_of('.');
    g_iniPath = (dot == std::string::npos ? p : p.substr(0, dot)) + ".ini";
}

static std::string ReadStr(const char* sec, const char* key, const char* def)
{
    char buf[1024] = {};
    GetPrivateProfileStringA(sec, key, def, buf, sizeof(buf), g_iniPath.c_str());
    return std::string(buf);
}

static float ReadFloat(const char* sec, const char* key, float def)
{
    std::string s = ReadStr(sec, key, "");
    return s.empty() ? def : (float)atof(s.c_str());
}

static int ReadInt(const char* sec, const char* key, int def)
{
    std::string s = ReadStr(sec, key, "");
    return s.empty() ? def : (int)strtol(s.c_str(), nullptr, 0); // dez. oder 0x..
}

static std::string Trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

static void LoadConfig()
{
    BuildIniPath();
    g_cfg.enabled         = ReadInt("General", "Enabled", 1) != 0;
    g_cfg.toggleKey       = ReadInt("General", "ToggleKey", 0x79);
    g_cfg.maxDistance     = ReadFloat("Targeting", "MaxDistance", 25.0f);
    g_cfg.coneAngleDeg    = ReadFloat("Targeting", "ConeAngle", 35.0f);
    g_cfg.requireLOS      = ReadInt("Targeting", "RequireLineOfSight", 1) != 0;
    g_cfg.onlyHostile     = ReadInt("Targeting", "OnlyHostile", 0) != 0;
    g_cfg.skipWhenMounted = ReadInt("Targeting", "DisableOnHorse", 1) != 0;
    g_cfg.shotIntervalMs  = ReadInt("Shooting", "ShotIntervalMs", 350);
    g_cfg.headBoneId      = ReadInt("Shooting", "HeadBoneId", 21030);
    g_cfg.headOffsetZ     = ReadFloat("Shooting", "HeadOffsetZ", 0.0f);

    g_cfg.weapons.clear();
    std::string list = ReadStr("Weapons", "List",
        "WEAPON_REVOLVER_CATTLEMAN,WEAPON_REVOLVER_SCHOFIELD,WEAPON_REVOLVER_LEMAT,"
        "WEAPON_REVOLVER_DOUBLEACTION,WEAPON_REVOLVER_NAVY");
    size_t start = 0;
    while (start <= list.size())
    {
        size_t comma = list.find(',', start);
        std::string item = Trim(list.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (!item.empty()) g_cfg.weapons.push_back(item);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
}

// ---------------------------------------------------------------------------
// Hilfsfunktionen
// ---------------------------------------------------------------------------
static const float DEG2RAD = 0.01745329251f;
static const Hash INPUT_ATTACK = 0x07CE1E61;
static const Hash INPUT_AIM    = 0xF84FA74F;

static float Len(float x, float y, float z) { return sqrtf(x * x + y * y + z * z); }

static bool HoldingRevolver(Ped player, const std::vector<Hash>& hashes)
{
    Hash current = 0;
    if (!WEAPON::GET_CURRENT_PED_WEAPON(player, &current, 0, 0, 0))
        return false;
    for (Hash h : hashes)
        if (h == current) return true;
    return false;
}

// Sucht das beste Ziel (kleinster Winkel zur Kamerarichtung) und gibt dessen Kopfposition zurück.
static bool FindHeadTarget(Ped player, float& outX, float& outY, float& outZ)
{
    Vector3 camPos = CAM::GET_GAMEPLAY_CAM_COORD();
    Vector3 camRot = CAM::GET_GAMEPLAY_CAM_ROT(2);
    float rx = camRot.x * DEG2RAD;
    float rz = camRot.z * DEG2RAD;
    float dx = -sinf(rz) * cosf(rx);
    float dy =  cosf(rz) * cosf(rx);
    float dz =  sinf(rx);

    Vector3 pPos = ENTITY::GET_ENTITY_COORDS(player, true, true);

    static Ped peds[256];
    int count = worldGetAllPeds(peds, 256);

    float bestAngle = g_cfg.coneAngleDeg;
    bool found = false;

    for (int i = 0; i < count; i++)
    {
        Ped ped = peds[i];
        if (ped == player) continue;
        if (!ENTITY::DOES_ENTITY_EXIST(ped) || ENTITY::IS_ENTITY_DEAD(ped)) continue;
        if (!PED::IS_PED_HUMAN(ped)) continue;
        if (g_cfg.onlyHostile && !PED::IS_PED_IN_COMBAT(ped, player)) continue;

        Vector3 pos = ENTITY::GET_ENTITY_COORDS(ped, true, true);
        float dist = Len(pos.x - pPos.x, pos.y - pPos.y, pos.z - pPos.z);
        if (dist > g_cfg.maxDistance) continue;

        Vector3 head = PED::GET_PED_BONE_COORDS(ped, g_cfg.headBoneId, 0.0f, 0.0f, 0.0f);
        head.z += g_cfg.headOffsetZ;

        float vx = head.x - camPos.x, vy = head.y - camPos.y, vz = head.z - camPos.z;
        float vlen = Len(vx, vy, vz);
        if (vlen < 0.01f) continue;

        float cosA = (vx * dx + vy * dy + vz * dz) / vlen;
        if (cosA > 1.0f) cosA = 1.0f;
        if (cosA < -1.0f) cosA = -1.0f;
        float angle = acosf(cosA) / DEG2RAD;
        if (angle > bestAngle) continue;

        if (g_cfg.requireLOS && !ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY(player, ped, 17))
            continue;

        bestAngle = angle;
        outX = head.x; outY = head.y; outZ = head.z;
        found = true;
    }
    return found;
}

// ---------------------------------------------------------------------------
// Hauptschleife
// ---------------------------------------------------------------------------
static void ScriptMain()
{
    LoadConfig();

    std::vector<Hash> weaponHashes;
    bool hashesBuilt = false;
    ULONGLONG lastShot = 0;
    bool toggleHeld = false;

    while (true)
    {
        if (!hashesBuilt)
        {
            weaponHashes.clear();
            for (const auto& name : g_cfg.weapons)
                weaponHashes.push_back(MISC::GET_HASH_KEY(const_cast<char*>(name.c_str())));
            hashesBuilt = true;
        }

        // Ein/Aus per Taste
        bool keyDown = (GetAsyncKeyState(g_cfg.toggleKey) & 0x8000) != 0;
        if (keyDown && !toggleHeld) g_cfg.enabled = !g_cfg.enabled;
        toggleHeld = keyDown;

        if (g_cfg.enabled)
        {
            Ped player = PLAYER::PLAYER_PED_ID();

            if (ENTITY::DOES_ENTITY_EXIST(player) && !ENTITY::IS_ENTITY_DEAD(player)
                && !(g_cfg.skipWhenMounted && PED::IS_PED_ON_MOUNT(player))
                && HoldingRevolver(player, weaponHashes)
                && !PAD::IS_CONTROL_PRESSED(0, INPUT_AIM)) // nur Hüftschuss, kein Zielen
            {
                float tx, ty, tz;
                if (PAD::IS_DISABLED_CONTROL_PRESSED(0, INPUT_ATTACK) ||
                    PAD::IS_CONTROL_PRESSED(0, INPUT_ATTACK))
                {
                    if (FindHeadTarget(player, tx, ty, tz))
                    {
                        // Vanilla-Schuss unterdrücken, eigenen Kopfschuss auslösen
                        PAD::DISABLE_CONTROL_ACTION(0, INPUT_ATTACK, true);

                        ULONGLONG now = GetTickCount64();
                        if (now - lastShot >= (ULONGLONG)g_cfg.shotIntervalMs)
                        {
                            Hash curWeapon = 0;
                                WEAPON::GET_CURRENT_PED_WEAPON(player, &curWeapon, 0, 0, 0);
                                
                                Vector3 pp = ENTITY::GET_ENTITY_COORDS(player, true, true);
                                float ox = pp.x, oy = pp.y, oz = pp.z + 0.4f;
                                float vx = tx - ox, vy = ty - oy, vz = tz - oz;
                                float vl = sqrtf(vx * vx + vy * vy + vz * vz);
                                if (vl > 0.01f)
                                {
                                    ox += vx / vl * 0.6f;
                                    oy += vy / vl * 0.6f;
                                    oz += vz / vl * 0.6f;
                                }
                                
                                MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS(ox, oy, oz, tx, ty, tz,
                                    500, true, curWeapon, player, true, false, 1000.0f, false);
                            lastShot = now;
                        }
                    }
                }
            }
        }

        WAIT(0);
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    switch (reason)
    {
    case DLL_PROCESS_ATTACH:
        g_module = hModule;
        scriptRegister(hModule, ScriptMain);
        break;
    case DLL_PROCESS_DETACH:
        scriptUnregister(hModule);
        break;
    }
    return TRUE;
}
