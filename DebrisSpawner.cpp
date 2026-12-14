// DebrisSpawner: dockable Radiant pane for BO3 Mod Tools that spawns zombie debris, doors, window barriers,
// traversals, and zombie spawners with automatic numbering, zone flag detection, presets, audit, and resize tools.
// Everything is created with one ImportMapText, so one Ctrl+Z removes the whole spawned setup.
#define MODTOOLS_PLUGIN_IMPL
#include "modtools_plugin.hpp"
#include "PrefabsData.hpp"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    // ---------- small helpers ----------------------------------------------------------------------------------------
    struct Box { float mn[3], mx[3]; };

    std::string Num(double v)    // 259.5 -> "259.5", 11000 -> "11000"
    {
        char b[64]; snprintf(b, sizeof b, "%.3f", v);
        std::string s = b;
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
        return s.empty() || s == "-0" ? "0" : s;
    }

    bool ParseNum(const std::string& text, double& out)
    {
        size_t a = text.find_first_not_of(" \t"), b = text.find_last_not_of(" \t");
        if (a == std::string::npos) return false;
        std::string t = text.substr(a, b - a + 1);
        char* end = nullptr; double v = strtod(t.c_str(), &end);
        if (end != t.c_str() + t.size() || !std::isfinite(v)) return false;
        out = v; return true;
    }

    std::string Trimmed(const std::string& s)
    {
        size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }

    std::vector<std::string> SplitCsv(const std::string& s)
    {
        std::vector<std::string> out;
        std::string cur;
        for (char c : s)
        {
            if (c == ',') { std::string t = Trimmed(cur); if (!t.empty()) out.push_back(t); cur.clear(); }
            else cur += c;
        }
        std::string t = Trimmed(cur);
        if (!t.empty()) out.push_back(t);
        return out;
    }

    void CopyToClipboard(const std::string& text)
    {
        if (text.empty() || !OpenClipboard(nullptr)) return;
        EmptyClipboard();
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1);
        if (hMem)
        {
            void* p = GlobalLock(hMem);
            if (p) { memcpy(p, text.c_str(), text.size() + 1); GlobalUnlock(hMem); }
            SetClipboardData(CF_TEXT, hMem);
        }
        CloseClipboard();
    }

    std::mt19937_64& Rng()
    {
        static std::mt19937_64 rng((uint64_t)GetTickCount64() * 2654435761ull ^ (uint64_t)(uintptr_t)&rng);
        return rng;
    }

    std::string NewGuid()
    {
        uint64_t a = Rng()(), b = Rng()();
        char g[48];
        snprintf(g, sizeof g, "{%08X-%04X-%04X-%04X-%012llX}", (unsigned)(a >> 32), (unsigned)((a >> 16) & 0xFFFF),
                 (unsigned)(0x4000 | (a & 0x0FFF)), (unsigned)(0x8000 | ((b >> 48) & 0x3FFF)), (unsigned long long)(b & 0xFFFFFFFFFFFFull));
        return g;
    }

    // "debris22" -> prefix "debris", number 22. false when the text does not end in digits.
    bool SplitNumber(const std::string& s, std::string& prefix, int& number)
    {
        size_t i = s.size();
        while (i > 0 && isdigit((unsigned char)s[i - 1])) --i;
        if (i == s.size() || s.size() - i > 6) return false;
        prefix = s.substr(0, i); number = atoi(s.c_str() + i);
        return true;
    }

    // ---------- .map text for doors & embedded prefabs ---------------------------------------------------------------
    std::string BoxBrush(const Box& b, const char* material, bool detail)
    {
        std::string t = "// brush 0\n{\n guid \"" + NewGuid() + "\"\n";
        if (detail) t += "  contents detail;\n";
        for (int axis = 0; axis < 3; ++axis)
            for (int side = 0; side < 2; ++side)
            {
                int u = (axis + 1) % 3, v = (axis + 2) % 3;
                float a = side ? b.mx[axis] : b.mn[axis];
                float p[3][3];
                float us[3] = { b.mn[u], b.mx[u], b.mx[u] }, vs[3] = { b.mn[v], b.mn[v], b.mx[v] };
                for (int i = 0; i < 3; ++i) { p[i][axis] = a; p[i][u] = us[i]; p[i][v] = vs[i]; }
                float e1[3], e2[3], n[3];
                for (int i = 0; i < 3; ++i) { e1[i] = p[1][i] - p[0][i]; e2[i] = p[2][i] - p[0][i]; }
                n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
                float outward = side ? 1.0f : -1.0f;
                if (n[axis] * outward > 0) for (int i = 0; i < 3; ++i) std::swap(p[1][i], p[2][i]);
                t += " ";
                for (int i = 0; i < 3; ++i) t += "( " + Num(p[i][0]) + " " + Num(p[i][1]) + " " + Num(p[i][2]) + " ) ";
                t += std::string(material) + " 64 64 0 0 0 0 lightmap_gray 16384 16384 0 0 0 0\n";
            }
        return t + "}\n";
    }

    typedef std::vector<std::pair<std::string, std::string>> Keys;

    std::string Entity(const Keys& keys, const std::string& brush = std::string())
    {
        std::string t = "{\nguid \"" + NewGuid() + "\"\n";
        for (const auto& k : keys) t += "\"" + k.first + "\" \"" + k.second + "\"\n";
        return t + brush + "}\n";
    }

    const Keys kLighting = { { "lightingstate1", "1" }, { "lightingstate2", "1" }, { "lightingstate3", "1" }, { "lightingstate4", "1" } };

    enum DoorType
    {
        DOOR_DEBRIS = 0,
        DOOR_SLIDE = 1,
        DOOR_SWING = 2,
        DOOR_ELECTRIC = 3,
        DOOR_DOUBLE_DEBRIS = 4
    };

    struct DoorSpec
    {
        DoorType type = DOOR_DEBRIS;
        std::vector<std::string> models;
        double baseScale = 1.0;
        std::string cost, flag, targetName, structName, sound, fxId;
        bool randomizePile = false;
        float base[3];
        float moveVec[3];
        float yaw;
        Box trigger, trigger2, clip;
    };

    std::string DoorText(const DoorSpec& d)
    {
        std::string out;
        std::string mdlAngles = "0 " + Num(d.yaw) + " 0";
        std::string strctAngles = "0 " + Num(fmod(d.yaw + 180.0, 360.0)) + " 0";
        std::string vecStr = Num(d.moveVec[0]) + " " + Num(d.moveVec[1]) + " " + Num(d.moveVec[2]);
        std::string so = Num(d.base[0] + d.moveVec[0]) + " " + Num(d.base[1] + d.moveVec[1]) + " " + Num(d.base[2] + d.moveVec[2]);

        auto AddTrigger = [&](const Box& box) {
            bool isDoor = (d.type == DOOR_SLIDE || d.type == DOOR_SWING || d.type == DOOR_ELECTRIC);
            Keys trig = {
                { "classname", "trigger_use_touch" },
                { "target", d.targetName },
                { "targetname", isDoor ? "zombie_door" : "zombie_debris" },
                { "_color", "0.3 0.5 0.8" },
                { "cursorhint", "HINT_ACTIVATE" }
            };
            if (!d.flag.empty()) trig.push_back({ "script_flag", d.flag });
            if (d.type == DOOR_ELECTRIC) trig.push_back({ "script_noteworthy", "electric_door" });
            else trig.push_back({ "zombie_cost", d.cost });
            if (!d.sound.empty()) trig.push_back({ "script_sound", d.sound });
            if (!d.fxId.empty()) trig.push_back({ "script_fxid", d.fxId });
            out += Entity(trig, BoxBrush(box, "trigger", false));
        };

        AddTrigger(d.trigger);
        if (d.type == DOOR_DOUBLE_DEBRIS) AddTrigger(d.trigger2);

        Keys clip = { { "classname", "script_brushmodel" }, { "DYNAMICPATH", "1" }, { "targetname", d.targetName }, { "_color", "0 0.5 0.8" } };
        if (d.type == DOOR_SLIDE || d.type == DOOR_ELECTRIC) clip.push_back({ "script_vector", vecStr });
        else if (d.type == DOOR_SWING) clip.push_back({ "script_angles", vecStr });
        clip.insert(clip.end(), kLighting.begin(), kLighting.end());
        clip.push_back({ "shadow_casting", "1" }); clip.push_back({ "spawnflags", "1" });
        out += Entity(clip, BoxBrush(d.clip, "clip", true));

        bool hasStruct = (d.type == DOOR_DEBRIS || d.type == DOOR_DOUBLE_DEBRIS);
        std::uniform_real_distribution<double> uYaw(0.0, 360.0), uTilt(-12.0, 12.0), uScale(0.85, 1.15);
        for (size_t i = 0; i < d.models.size(); ++i)
        {
            float ox = 0.0f, oy = 0.0f, oz = 0.0f;
            if (d.models.size() > 1 && i > 0)
            {
                float angle = (float)(i - 1) * 2.0943951f;
                ox = cosf(angle) * 18.0f;
                oy = sinf(angle) * 18.0f;
                oz = (float)((i % 2) * 8);
            }
            std::string mo = Num(d.base[0] + ox) + " " + Num(d.base[1] + oy) + " " + Num(d.base[2] + oz);
            std::string ma = mdlAngles;
            double sc = d.baseScale;
            if (d.randomizePile && d.models.size() > 1)
            {
                ma = Num(uTilt(Rng())) + " " + Num(uYaw(Rng())) + " " + Num(uTilt(Rng()));
                sc = std::max(0.1, d.baseScale * uScale(Rng()));
            }
            else if (d.models.size() > 1 && i > 0)
            {
                ma = "0 " + Num(fmod(d.yaw + (double)(i * 25), 360.0)) + " 0";
            }

            Keys model = {
                { "classname", "script_model" },
                { "angles", ma },
                { "model", d.models[i] },
                { "modelscale", Num(sc) },
                { "origin", mo },
                { "targetname", d.targetName },
                { "_color", "1 0 0" },
                { "client_server", "ServerSide" }
            };
            if (hasStruct) model.push_back({ "target", d.structName });
            if (d.type == DOOR_SLIDE || d.type == DOOR_ELECTRIC) model.push_back({ "script_vector", vecStr });
            else if (d.type == DOOR_SWING) model.push_back({ "script_angles", vecStr });
            model.insert(model.end(), kLighting.begin(), kLighting.end());
            model.push_back({ "shadow_casting", "1" });
            out += Entity(model);
        }

        if (hasStruct)
        {
            Keys strct = { { "classname", "script_struct" }, { "angles", strctAngles }, { "origin", so }, { "targetname", d.structName }, { "_color", "1 0 0" } };
            out += Entity(strct);
        }
        return out;
    }

    void TransformPoint(double x, double y, double z, double cx, double cy, double c, double s, const float dst[3], double& ox, double& oy, double& oz)
    {
        double lx = x - cx, ly = y - cy;
        ox = dst[0] + lx * c - ly * s;
        oy = dst[1] + lx * s + ly * c;
        oz = dst[2] + z;
    }

    // Translates, rotates around Z, re-GUIDs, and renames internal auto1/auto2/auto3 links on an embedded prefab.
    void TransformPrefabText(const char* raw, double cx, double cy, const float dst[3], double yawDeg, const std::string& prefix, std::string& out)
    {
        if (!raw || !*raw) return;
        const double rad = yawDeg * 3.14159265358979323846 / 180.0;
        const double cs = cos(rad), sn = sin(rad);

        std::istringstream iss(raw);
        std::string line;
        while (std::getline(iss, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string trim = Trimmed(line);
            if (trim.compare(0, 5, "guid ") == 0)
            {
                out += "guid \"" + NewGuid() + "\"\n";
                continue;
            }
            if (!trim.empty() && trim[0] == '(')
            {
                std::istringstream ls(trim);
                bool ok = true;
                std::string rebuilt = " ";
                for (int i = 0; i < 3; ++i)
                {
                    std::string lp, rp; double x = 0, y = 0, z = 0;
                    if (!(ls >> lp >> x >> y >> z >> rp) || lp != "(" || rp != ")") { ok = false; break; }
                    double ox, oy, oz;
                    TransformPoint(x, y, z, cx, cy, cs, sn, dst, ox, oy, oz);
                    rebuilt += "( " + Num(ox) + " " + Num(oy) + " " + Num(oz) + " ) ";
                }
                if (ok)
                {
                    std::string rest;
                    std::getline(ls, rest);
                    out += rebuilt + Trimmed(rest) + "\n";
                    continue;
                }
            }
            std::string k, v;
            if (rp::detail::SplitKeyLine(trim, k, v))
            {
                if (k == "origin")
                {
                    std::istringstream os(v); double x = 0, y = 0, z = 0;
                    if (os >> x >> y >> z)
                    {
                        double ox, oy, oz;
                        TransformPoint(x, y, z, cx, cy, cs, sn, dst, ox, oy, oz);
                        out += "\"origin\" \"" + Num(ox) + " " + Num(oy) + " " + Num(oz) + "\"\n";
                        continue;
                    }
                }
                else if (k == "angles")
                {
                    std::istringstream as(v); double p = 0, y = 0, r = 0;
                    if (as >> p >> y >> r)
                    {
                        double ny = fmod(y + yawDeg, 360.0);
                        if (ny < 0) ny += 360.0;
                        out += "\"angles\" \"" + Num(p) + " " + Num(ny) + " " + Num(r) + "\"\n";
                        continue;
                    }
                }
                else if ((k == "target" || k == "targetname") && v.compare(0, 4, "auto") == 0)
                {
                    out += "\"" + k + "\" \"" + prefix + "_" + v + "\"\n";
                    continue;
                }
            }
            out += line + "\n";
        }
    }

    std::string ReplaceBrushes(const std::string& entityText, const std::string& brush)
    {
        std::string out;
        rp::detail::ForEachLine(entityText, [&](const std::string& line, const std::string& raw, int depth) {
            if (depth == 0 && line == "{") out += "{\n";
            else if (depth == 1 && line != "{" && line != "}" && line.compare(0, 2, "//") != 0) out += raw + "\n";
        });
        return out + brush + "}\n";
    }

    // ---------- reading the map's gsc: zm_zonemgr::add_adjacent_zone( "zone_a", "zone_b", "flag" ) ----------------------------
    struct ZonePair { std::string from, to, flag; };

    std::vector<ZonePair> ParseZonePairs(const std::string& src)
    {
        std::string t; t.reserve(src.size());
        for (size_t i = 0; i < src.size();)
        {
            char c = src[i];
            if (c == '"')
            {
                size_t j = i + 1;
                while (j < src.size() && src[j] != '"' && src[j] != '\n') { if (src[j] == '\\') ++j; ++j; }
                t.append(src, i, std::min(j + 1, src.size()) - i); i = j + 1;
            }
            else if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') { while (i < src.size() && src[i] != '\n') ++i; }
            else if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') { size_t e = src.find("*/", i + 2); i = e == std::string::npos ? src.size() : e + 2; t += ' '; }
            else { t += c; ++i; }
        }
        std::vector<ZonePair> out;
        const std::string key = "add_adjacent_zone";
        for (size_t p = t.find(key); p != std::string::npos; p = t.find(key, p + key.size()))
        {
            size_t i = p + key.size();
            auto skip = [&] { while (i < t.size() && isspace((unsigned char)t[i])) ++i; };
            skip(); if (i >= t.size() || t[i] != '(') continue; ++i;
            std::string a[3]; bool ok = true;
            for (int k = 0; k < 3 && ok; ++k)
            {
                skip();
                if (i >= t.size() || t[i] != '"') { ok = false; break; }
                size_t e = t.find('"', i + 1);
                if (e == std::string::npos) { ok = false; break; }
                a[k] = t.substr(i + 1, e - i - 1); i = e + 1; skip();
                if (k < 2) { if (i >= t.size() || t[i] != ',') { ok = false; break; } ++i; }
            }
            if (ok && !a[2].empty()) out.push_back({ a[0], a[1], a[2] });
        }
        return out;
    }

    bool FindUsermap(const std::wstring& path, std::wstring& root, std::string& name)
    {
        std::wstring low = path; for (auto& c : low) c = (wchar_t)towlower(c);
        for (size_t at = low.find(L"usermaps"); at != std::wstring::npos; at = low.find(L"usermaps", at + 8))
        {
            bool startOk = at == 0 || low[at - 1] == L'\\' || low[at - 1] == L'/';
            size_t after = at + 8;
            if (!startOk || after >= low.size() || (low[after] != L'\\' && low[after] != L'/')) continue;
            size_t s = after + 1, e = low.find_first_of(L"\\/", s);
            if (e == std::wstring::npos || e == s) return false;
            name.clear();
            for (size_t i = s; i < e; ++i) { if (path[i] > 127) return false; name += (char)path[i]; }
            root = path.substr(0, e);
            return true;
        }
        return false;
    }

    std::string ReadAll(const std::filesystem::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        if (!f) return std::string();
        std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return s.size() > (16u << 20) ? std::string() : s;
    }

    std::vector<ZonePair> LoadZonePairs(const std::string& customGsc, std::string& note)
    {
        namespace fs = std::filesystem;
        std::vector<ZonePair> pairs;
        try
        {
            if (!customGsc.empty())
            {
                fs::path cp(customGsc);
                std::error_code ec;
                if (fs::is_regular_file(cp, ec))
                {
                    pairs = ParseZonePairs(ReadAll(cp));
                    note = pairs.empty() ? "no add_adjacent_zone found in custom GSC" : cp.filename().string();
                    return pairs;
                }
                if (fs::is_directory(cp, ec))
                {
                    int files = 0;
                    for (fs::recursive_directory_iterator it(cp, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && files < 300; it.increment(ec))
                    {
                        if (!it->is_regular_file(ec) || it->path().extension() != L".gsc") continue;
                        ++files;
                        std::vector<ZonePair> more = ParseZonePairs(ReadAll(it->path()));
                        pairs.insert(pairs.end(), more.begin(), more.end());
                    }
                    note = pairs.empty() ? "no add_adjacent_zone found in custom GSC folder" : "custom GSC folder";
                    return pairs;
                }
            }

            std::wstring mapPath = rp::CurrentMapPath(), root; std::string name;
            if (mapPath.empty()) { note = "no map path yet (save the map once)"; return pairs; }
            if (!FindUsermap(mapPath, root, name)) { note = "map outside usermaps (set Custom GSC in Advanced)"; return pairs; }
            fs::path dir = fs::path(root) / L"scripts" / L"zm";
            pairs = ParseZonePairs(ReadAll(dir / fs::path(name + ".gsc")));
            if (!pairs.empty()) { note = name + ".gsc"; return pairs; }
            std::error_code ec; int files = 0;
            for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end && files < 300; it.increment(ec))
            {
                if (!it->is_regular_file(ec) || it->path().extension() != L".gsc") continue;
                ++files;
                std::vector<ZonePair> more = ParseZonePairs(ReadAll(it->path()));
                pairs.insert(pairs.end(), more.begin(), more.end());
            }
            note = pairs.empty() ? "no add_adjacent_zone found under scripts\\zm" : "scripts\\zm\\*.gsc";
        }
        catch (...) { note = "could not read the gsc files"; pairs.clear(); }
        return pairs;
    }

    // ---------- scanning the map for existing doors & zombie spawners ------------------------------------------------
    struct ScannedDoor { int num; std::string target, flag, guid; };

    struct SpawnerZone
    {
        std::string targetname, noteworthy, scriptString, scriptInt, color, radius, height;
        int count = 0;
    };

    struct ScanResult
    {
        int count = 0, highest = 0, barrierCount = 0;
        std::string trigPrefix, structPrefix, lastModel, lastScale, lastCost, lastFlag;
        std::set<std::string> usedTargets, usedFlags;
        std::vector<ScannedDoor> doors;
        std::vector<SpawnerZone> spawnerZones;
    };

    ScanResult ScanMap()
    {
        struct Trig { int num; std::string target, flag, cost, prefix, guid; };
        struct Mdl { std::string model, scale, target; };
        std::vector<Trig> trigs; std::map<std::string, Mdl> models;
        std::map<std::string, SpawnerZone> spMap;
        ScanResult r;
        r.trigPrefix = rp::ConfigGet("setup", "trigPrefix", "debris"); if (r.trigPrefix.empty()) r.trigPrefix = "debris";
        r.structPrefix = rp::ConfigGet("setup", "structPrefix", "debris_"); if (r.structPrefix.empty()) r.structPrefix = "debris_";
        ModToolsEntity world = rp::host->WorldEntity(rp::self);
        rp::ForEachEntity([&](ModToolsEntity e) {
            if (e == world) return;
            rp::KeyValues kv = rp::GetKeys(e);
            std::string cls = rp::FindKey(kv, "classname"), tn = rp::FindKey(kv, "targetname");
            if (cls == "trigger_use_touch" && (tn == "zombie_debris" || tn == "zombie_door"))
            {
                Trig t;
                t.target = rp::FindKey(kv, "target");
                t.flag = rp::FindKey(kv, "script_flag");
                t.cost = rp::FindKey(kv, "zombie_cost");
                t.guid = rp::EntityGuid(e);
                if (SplitNumber(t.target, t.prefix, t.num)) trigs.push_back(t);
            }
            else if (cls == "script_model" && !tn.empty())
            {
                if (models.find(tn) == models.end())
                    models[tn] = { rp::FindKey(kv, "model"), rp::FindKey(kv, "modelscale"), rp::FindKey(kv, "target") };
            }
            else if (cls.compare(0, 9, "zbarrier_") == 0)
            {
                r.barrierCount++;
            }
            else if (cls == "script_struct" && !tn.empty())
            {
                std::string nw = rp::FindKey(kv, "script_noteworthy");
                bool isSpawner = (tn.size() > 9 && tn.compare(tn.size() - 9, 9, "_spawners") == 0) ||
                                 nw == "riser_location" || nw == "spawn_location" || nw == "dog_location" || nw == "custom_spawner_location";
                if (isSpawner)
                {
                    SpawnerZone& z = spMap[tn];
                    z.targetname = tn;
                    z.count++;
                    if (z.noteworthy.empty()) z.noteworthy = nw;
                    if (z.scriptString.empty()) z.scriptString = rp::FindKey(kv, "script_string");
                    if (z.scriptInt.empty()) z.scriptInt = rp::FindKey(kv, "script_int");
                    if (z.color.empty()) z.color = rp::FindKey(kv, "_color");
                    if (z.radius.empty()) z.radius = rp::FindKey(kv, "radius");
                    if (z.height.empty()) z.height = rp::FindKey(kv, "height");
                }
            }
        });
        std::sort(trigs.begin(), trigs.end(), [](const Trig& a, const Trig& b) { return a.num < b.num; });
        for (const Trig& t : trigs)
        {
            r.usedTargets.insert(t.target);
            if (!t.flag.empty()) r.usedFlags.insert(t.flag);
            r.doors.push_back({ t.num, t.target, t.flag, t.guid });
            ++r.count;
        }
        const Trig* last = trigs.empty() ? nullptr : &trigs.back();
        if (last)
        {
            r.highest = last->num; r.trigPrefix = last->prefix; r.lastCost = last->cost; r.lastFlag = last->flag;
            auto m = models.find(last->target);
            if (m != models.end())
            {
                r.lastModel = m->second.model; r.lastScale = m->second.scale;
                std::string p; int n;
                if (SplitNumber(m->second.target, p, n)) r.structPrefix = p;
            }
        }
        for (const auto& kv : spMap) r.spawnerZones.push_back(kv.second);
        return r;
    }

    typedef std::vector<std::pair<std::string, std::string>> FlagChoices;
    FlagChoices BuildFlagChoices(const ScanResult& s, const std::vector<ZonePair>& pairs, const std::string& tpl)
    {
        FlagChoices items;
        for (const ZonePair& z : pairs)
            if (!s.usedFlags.count(z.flag)) { items.push_back({ "gsc, next unused: " + z.flag + "  (" + z.from + " -> " + z.to + ")", z.flag }); break; }
        std::string p; int num;
        if (SplitNumber(s.lastFlag, p, num)) { std::string f = p + std::to_string(num + 1); items.push_back({ "map pattern +1: " + f, f }); }
        if (!tpl.empty())
        {
            std::string f = tpl; size_t at = f.find("{n}");
            if (at != std::string::npos) f.replace(at, 3, std::to_string(s.highest + 2));
            items.push_back({ "template: " + f, f });
        }
        std::set<std::string> seen;
        for (const ZonePair& z : pairs)
            if (seen.insert(z.flag).second) items.push_back({ z.from + " -> " + z.to + "  (" + z.flag + ")" + (s.usedFlags.count(z.flag) ? "  [used]" : ""), z.flag });
        for (const std::string& f : s.usedFlags)
            if (seen.insert(f).second) items.push_back({ "map flag: " + f, f });
        return items;
    }

    // ---------- the pane ----------------------------------------------------------------------------------------------
    struct TextField { const char* key; ModToolsWidget w; };
    ModToolsPane   g_pane = nullptr;
    ModToolsWidget g_tabs = nullptr;
    ModToolsWidget g_doorType = nullptr, g_flagCombo = nullptr, g_sameFlag = nullptr, g_autoCost = nullptr;
    ModToolsWidget g_randPile = nullptr, g_snapCombo = nullptr;
    ModToolsWidget g_barMode = nullptr, g_barCombo = nullptr, g_travCombo = nullptr;
    ModToolsWidget g_spZoneCombo = nullptr, g_spTypeCombo = nullptr;
    ModToolsWidget g_barPlace = nullptr, g_barOrient = nullptr, g_barSnap = nullptr;
    ModToolsWidget g_dlg = nullptr, g_setupTpl = nullptr, g_setupTrig = nullptr, g_setupStruct = nullptr;
    ModToolsWidget g_auditDlg = nullptr, g_auditLabel = nullptr;
    ModToolsWidget g_status = nullptr, g_info = nullptr, g_place = nullptr, g_orient = nullptr;
    ModToolsWidget g_presetCombo = nullptr, g_presetName = nullptr, g_doorListCombo = nullptr, g_copyGscBtn = nullptr;
    std::vector<std::string> g_flagChoices, g_flagLabels, g_doorGuids, g_lastSpawnedGuids;
    std::vector<SpawnerZone> g_spawnerZones;
    std::string g_lastMissingFlag;
    float g_lastSpawnBase[3] = { 0, 0, 0 };
    bool g_hasLastBase = false;
    int g_barUniqueSeq = 1;
    std::vector<TextField> g_fields;

    ModToolsWidget Field(const char* key) { for (auto& f : g_fields) if (!strcmp(f.key, key)) return f.w; return nullptr; }
    std::string Text(const char* key) { return Trimmed(rp::EditText(Field(key))); }
    void SetStatus(const std::string& s) { rp::host->ui->SetLabelText(g_status, s.c_str()); }

    bool Read(const char* key, double def, double& out)
    {
        std::string t = Text(key);
        if (t.empty()) { out = def; return true; }
        if (ParseNum(t, out)) return true;
        SetStatus(std::string("'") + t + "' is not a number (field: " + key + ").");
        return false;
    }

    void SaveAutoSettings()
    {
        for (const TextField& f : g_fields)
            if (strncmp(f.key, "grow", 4) && strcmp(f.key, "number") && strcmp(f.key, "flag"))
                rp::ConfigSet("last", f.key, rp::EditText(f.w));
        rp::ConfigSet("last", "doorType", std::to_string(rp::host->ui->ComboCurrent(g_doorType)));
        rp::ConfigSet("last", "placement", std::to_string(rp::host->ui->ComboCurrent(g_place)));
        rp::ConfigSet("last", "orientation", std::to_string(rp::host->ui->ComboCurrent(g_orient)));
        rp::ConfigSet("last", "snap", std::to_string(rp::host->ui->ComboCurrent(g_snapCombo)));
        rp::ConfigSet("last", "sameFlag", rp::host->ui->IsChecked(g_sameFlag) ? "1" : "0");
        rp::ConfigSet("last", "autoCost", rp::host->ui->IsChecked(g_autoCost) ? "1" : "0");
        rp::ConfigSet("last", "randPile", rp::host->ui->IsChecked(g_randPile) ? "1" : "0");
        rp::ConfigSet("last", "barMode", std::to_string(rp::host->ui->ComboCurrent(g_barMode)));
        rp::ConfigSet("last", "barIdx", std::to_string(rp::host->ui->ComboCurrent(g_barCombo)));
        rp::ConfigSet("last", "travIdx", std::to_string(rp::host->ui->ComboCurrent(g_travCombo)));
        rp::ConfigSet("last", "spType", std::to_string(rp::host->ui->ComboCurrent(g_spTypeCombo)));
        rp::ConfigSet("last", "barPlace", std::to_string(rp::host->ui->ComboCurrent(g_barPlace)));
        rp::ConfigSet("last", "barOrient", std::to_string(rp::host->ui->ComboCurrent(g_barOrient)));
        rp::ConfigSet("last", "barSnap", std::to_string(rp::host->ui->ComboCurrent(g_barSnap)));
    }

    void LoadAutoSettings()
    {
        if (rp::ConfigGetInt("last", "saved", 0) == 0) return;
        for (const TextField& f : g_fields)
        {
            if (!strncmp(f.key, "grow", 4) || !strcmp(f.key, "number") || !strcmp(f.key, "flag")) continue;
            std::string v = rp::ConfigGet("last", f.key, "\x01");
            if (v != "\x01") rp::host->ui->SetEditText(f.w, v.c_str());
        }
        rp::host->ui->ComboSetCurrent(g_doorType, rp::ConfigGetInt("last", "doorType", 0));
        rp::host->ui->ComboSetCurrent(g_place, rp::ConfigGetInt("last", "placement", 1));
        rp::host->ui->ComboSetCurrent(g_orient, rp::ConfigGetInt("last", "orientation", 0));
        rp::host->ui->ComboSetCurrent(g_snapCombo, rp::ConfigGetInt("last", "snap", 0));
        rp::host->ui->SetChecked(g_sameFlag, rp::ConfigGetInt("last", "sameFlag", 0) ? 1 : 0);
        rp::host->ui->SetChecked(g_autoCost, rp::ConfigGetInt("last", "autoCost", 0) ? 1 : 0);
        rp::host->ui->SetChecked(g_randPile, rp::ConfigGetInt("last", "randPile", 0) ? 1 : 0);
        rp::host->ui->ComboSetCurrent(g_barMode, rp::ConfigGetInt("last", "barMode", 0));
        rp::host->ui->ComboSetCurrent(g_barCombo, rp::ConfigGetInt("last", "barIdx", 0));
        rp::host->ui->ComboSetCurrent(g_travCombo, rp::ConfigGetInt("last", "travIdx", 0));
        rp::host->ui->ComboSetCurrent(g_spTypeCombo, rp::ConfigGetInt("last", "spType", 0));
        rp::host->ui->ComboSetCurrent(g_barPlace, rp::ConfigGetInt("last", "barPlace", 1));
        rp::host->ui->ComboSetCurrent(g_barOrient, rp::ConfigGetInt("last", "barOrient", 0));
        rp::host->ui->ComboSetCurrent(g_barSnap, rp::ConfigGetInt("last", "barSnap", 0));
    }

    void FillFlagCombo(const ScanResult& s, const std::vector<ZonePair>& pairs)
    {
        const ModToolsUiApi* ui = rp::host->ui;
        int prevPick = ui->ComboCurrent(g_flagCombo);
        std::string prevFlag = (prevPick >= 1 && prevPick <= (int)g_flagChoices.size()) ? g_flagChoices[prevPick - 1] : std::string();
        std::string prevLabel = (prevPick >= 1 && prevPick <= (int)g_flagLabels.size()) ? g_flagLabels[prevPick - 1] : std::string();

        FlagChoices items = BuildFlagChoices(s, pairs, Text("flagTpl"));
        ui->ComboClear(g_flagCombo);
        ui->ComboAdd(g_flagCombo, items.empty() ? "No flags detected yet (type one above)" : "Pick a flag...");
        g_flagChoices.clear(); g_flagLabels.clear();
        for (const auto& it : items)
        {
            ui->ComboAdd(g_flagCombo, it.first.c_str());
            g_flagLabels.push_back(it.first);
            g_flagChoices.push_back(it.second);
        }

        int newPick = 0;
        if (prevPick > 0)
        {
            const std::string autoPrefixes[] = { "gsc, next unused: ", "map pattern +1: ", "template: " };
            std::string matchedPrefix;
            for (const std::string& p : autoPrefixes)
                if (prevLabel.compare(0, p.size(), p) == 0) { matchedPrefix = p; break; }

            if (!matchedPrefix.empty())
            {
                for (size_t i = 0; i < g_flagLabels.size(); ++i)
                    if (g_flagLabels[i].compare(0, matchedPrefix.size(), matchedPrefix) == 0) { newPick = (int)i + 1; break; }
            }
            if (newPick == 0 && !prevFlag.empty())
            {
                for (size_t i = 0; i < g_flagChoices.size(); ++i)
                    if (g_flagChoices[i] == prevFlag) { newPick = (int)i + 1; break; }
            }
        }
        ui->ComboSetCurrent(g_flagCombo, newPick);
        ui->SetEnabled(g_flagCombo, items.empty() ? 0 : 1);
    }

    void FillSpawnerCombo(const ScanResult& s)
    {
        const ModToolsUiApi* ui = rp::host->ui;
        int prev = ui->ComboCurrent(g_spZoneCombo);
        std::string prevName = (prev >= 0 && prev < (int)g_spawnerZones.size()) ? g_spawnerZones[prev].targetname : std::string();
        g_spawnerZones = s.spawnerZones;
        ui->ComboClear(g_spZoneCombo);
        int sel = 0;
        for (size_t i = 0; i < g_spawnerZones.size(); ++i)
        {
            const SpawnerZone& z = g_spawnerZones[i];
            std::string lbl = z.targetname + " (" + std::to_string(z.count) + (z.noteworthy.empty() ? "" : ", " + z.noteworthy) + ")";
            ui->ComboAdd(g_spZoneCombo, lbl.c_str());
            if (z.targetname == prevName) sel = (int)i;
        }
        ui->ComboAdd(g_spZoneCombo, g_spawnerZones.empty() ? "No spawners in map (type zone below, default: start_zone_spawners)" : "Custom (use Zone box below)");
        ui->ComboSetCurrent(g_spZoneCombo, g_spawnerZones.empty() ? 0 : sel);
    }

    void FillDoorInspector(const ScanResult& s)
    {
        const ModToolsUiApi* ui = rp::host->ui;
        ui->ComboClear(g_doorListCombo);
        g_doorGuids.clear();
        if (s.doors.empty())
        {
            ui->ComboAdd(g_doorListCombo, "No doors in map");
            ui->ComboSetCurrent(g_doorListCombo, 0);
            ui->SetEnabled(g_doorListCombo, 0);
            return;
        }
        for (const ScannedDoor& d : s.doors)
        {
            std::string lbl = d.target + (d.flag.empty() ? "" : "  [" + d.flag + "]");
            ui->ComboAdd(g_doorListCombo, lbl.c_str());
            g_doorGuids.push_back(d.guid);
        }
        ui->ComboSetCurrent(g_doorListCombo, (int)g_doorGuids.size() - 1);
        ui->SetEnabled(g_doorListCombo, 1);
    }

    bool NeedsSetup(const ScanResult& s, const std::vector<ZonePair>& pairs)
    {
        return s.count == 0 && pairs.empty() && rp::ConfigGetInt("setup", "done", 0) == 0;
    }
    void ShowSetup()
    {
        if (g_dlg) rp::host->ui->SetVisible(g_dlg, 1);
    }

    void OnScan(void*)
    {
        if (!rp::host->WorldEntity(rp::self)) { SetStatus("Open a map first."); return; }
        ScanResult s = ScanMap();
        std::string gscNote; std::vector<ZonePair> pairs = LoadZonePairs(Text("customGsc"), gscNote);
        FillFlagCombo(s, pairs);
        FillSpawnerCombo(s);
        FillDoorInspector(s);

        if (!s.lastModel.empty())
            rp::host->ui->SetPlaceholder(Field("model"), ("blank = copy last (" + s.lastModel + "); comma-separate for pile").c_str());
        else
            rp::host->ui->SetPlaceholder(Field("model"), "model name(s), comma-separated for pile");

        std::string t;
        if (!s.count) t = "No debris/doors found. Next: " + s.trigPrefix + "1.";
        else t = std::to_string(s.count) + " door(s), highest " + s.trigPrefix + std::to_string(s.highest) + " (next: " + s.trigPrefix + std::to_string(s.highest + 1) + ").";
        t += " Barriers: " + std::to_string(s.barrierCount) + ", spawner zones: " + std::to_string(s.spawnerZones.size()) + ".";
        t += pairs.empty() ? " GSC: none (" + gscNote + ")." : " GSC: " + std::to_string(pairs.size()) + " link(s) from " + gscNote + ".";
        rp::host->ui->SetLabelText(g_info, t.c_str());
        if (NeedsSetup(s, pairs)) { ShowSetup(); SetStatus("First-time setup: fill in the setup window and press Save."); }
    }

    void OnCostStep(int delta)
    {
        double c = 1000.0;
        if (!Read("cost", 1000.0, c)) return;
        c = std::max(0.0, std::floor(c) + (double)delta);
        rp::host->ui->SetEditText(Field("cost"), Num(c).c_str());
    }
    void OnCostDown(void*) { OnCostStep(-500); }
    void OnCostUp(void*)   { OnCostStep(+500); }

    void OnPickFromSelection(void*)
    {
        std::vector<std::string> guids = rp::SelectedEntityGuids();
        if (guids.empty()) { SetStatus("Select a script_model in Radiant first."); return; }
        std::vector<ModToolsEntity> ents = rp::FindEntitiesByGuid(guids);
        for (ModToolsEntity e : ents)
        {
            if (!e) continue;
            rp::KeyValues kv = rp::GetKeys(e);
            if (rp::FindKey(kv, "classname") != "script_model") continue;
            std::string mdl = rp::FindKey(kv, "model");
            std::string scl = rp::FindKey(kv, "modelscale");
            std::string ang = rp::FindKey(kv, "angles");
            if (!mdl.empty()) rp::host->ui->SetEditText(Field("model"), mdl.c_str());
            if (!scl.empty()) rp::host->ui->SetEditText(Field("scale"), scl.c_str());
            if (!ang.empty())
            {
                std::istringstream iss(ang); double p = 0, y = 0;
                if (iss >> p >> y) rp::host->ui->SetEditText(Field("yaw"), Num(y).c_str());
            }
            SetStatus("Copied model '" + mdl + "' from selection.");
            return;
        }
        SetStatus("No script_model found in current selection.");
    }

    void OnFitToGap(void*)
    {
        std::vector<ModToolsSelectedBrush> sel = rp::GetSelection();
        if (sel.size() < 2) { SetStatus("Select the 2 wall/frame brushes on either side of the doorway first."); return; }

        float minMaxX = 1e30f, maxMinX = -1e30f;
        float minMaxY = 1e30f, maxMinY = -1e30f;
        float floorZ = -1e30f, ceilZ = 1e30f;
        float allMn[3] = { 1e30f, 1e30f, 1e30f }, allMx[3] = { -1e30f, -1e30f, -1e30f };
        for (const auto& s : sel)
        {
            minMaxX = std::min(minMaxX, s.maxs[0]); maxMinX = std::max(maxMinX, s.mins[0]);
            minMaxY = std::min(minMaxY, s.maxs[1]); maxMinY = std::max(maxMinY, s.mins[1]);
            floorZ = std::max(floorZ, s.mins[2]);  ceilZ = std::min(ceilZ, s.maxs[2]);
            for (int i = 0; i < 3; ++i) { allMn[i] = std::min(allMn[i], s.mins[i]); allMx[i] = std::max(allMx[i], s.maxs[i]); }
        }
        float gapX = maxMinX - minMaxX;
        float gapY = maxMinY - minMaxY;
        if (gapX < 4.0f && gapY < 4.0f) { SetStatus("Could not find a doorway gap between the selected brushes."); return; }

        bool alongY = (gapY > gapX);
        double width = (double)(alongY ? gapY : gapX);
        double height = (ceilZ - floorZ >= 16.0f) ? (double)(ceilZ - floorZ) : (double)(allMx[2] - allMn[2]);
        double clipLen = 31.0;

        rp::host->ui->ComboSetCurrent(g_orient, alongY ? 1 : 0);
        rp::host->ui->ComboSetCurrent(g_place, 2);
        rp::host->ui->SetEditText(Field("clipW"), Num(width).c_str());
        rp::host->ui->SetEditText(Field("clipL"), Num(clipLen).c_str());
        rp::host->ui->SetEditText(Field("clipH"), Num(height).c_str());
        rp::host->ui->SetEditText(Field("trigW"), Num(width + 55.0).c_str());
        rp::host->ui->SetEditText(Field("trigL"), Num(clipLen + 192.0).c_str());
        rp::host->ui->SetEditText(Field("trigH"), Num(height + 32.0).c_str());
        SetStatus("Fitted to " + Num(width) + " x " + Num(height) + " doorway (" + (alongY ? "Along Y" : "Along X") + "). Keep walls selected and click Spawn!");
    }

    void OnSetFlyUpHere(void*)
    {
        float target[3] = { 0, 0, 0 };
        std::vector<ModToolsSelectedBrush> sel = rp::GetSelection();
        if (!sel.empty())
        {
            float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
            for (const auto& s : sel) for (int i = 0; i < 3; ++i) { mn[i] = std::min(mn[i], s.mins[i]); mx[i] = std::max(mx[i], s.maxs[i]); }
            for (int i = 0; i < 3; ++i) target[i] = (mn[i] + mx[i]) * 0.5f;
        }
        else
        {
            float a[3];
            if (!rp::host->GetCamera(rp::self, target, a)) { SetStatus("Open a map first."); return; }
        }
        if (!g_hasLastBase)
        {
            rp::host->ui->SetEditText(Field("moveZ"), Num(std::max(64.0, (double)target[2])).c_str());
            SetStatus("No door spawned yet this session—updated Move Z. Spawn a door first for exact X/Y/Z offset.");
            return;
        }
        rp::host->ui->SetEditText(Field("moveX"), Num(target[0] - g_lastSpawnBase[0]).c_str());
        rp::host->ui->SetEditText(Field("moveY"), Num(target[1] - g_lastSpawnBase[1]).c_str());
        rp::host->ui->SetEditText(Field("moveZ"), Num(target[2] - g_lastSpawnBase[2]).c_str());
        SetStatus("Set Move X/Y/Z from current " + std::string(sel.empty() ? "camera" : "selection") + " relative to last spawned door.");
    }

    bool ComputePlacementPoint(int mode, const char* distKey, int snapIdx, float out[3], std::string& note)
    {
        if (mode == 2)
        {
            std::vector<ModToolsSelectedBrush> sel = rp::GetSelection();
            if (sel.empty()) { SetStatus("Select a brush or entity first (placement is 'At selection')."); return false; }
            float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
            for (const auto& s : sel) for (int i = 0; i < 3; ++i) { mn[i] = std::min(mn[i], s.mins[i]); mx[i] = std::max(mx[i], s.maxs[i]); }
            out[0] = (mn[0] + mx[0]) * 0.5f; out[1] = (mn[1] + mx[1]) * 0.5f; out[2] = mn[2];
        }
        else
        {
            float o[3], a[3];
            if (!rp::host->GetCamera(rp::self, o, a)) { SetStatus("No camera yet: open a map first."); return false; }
            double dist; if (!Read(distKey, 256, dist)) return false;
            const float d2r = 3.14159265f / 180.0f, p = a[0] * d2r, y = a[1] * d2r;
            out[0] = o[0] + (float)dist * cosf(p) * cosf(y); out[1] = o[1] + (float)dist * cosf(p) * sinf(y); out[2] = o[2] - (float)dist * sinf(p);
            if (mode == 1)
            {
                float best = -1e30f;
                if (rp::Has(&rp::host->BrushBounds) && rp::host->BrushBounds)
                    rp::ForEachEntityBrush(rp::host->WorldEntity(rp::self), [&](ModToolsBrush b) {
                        float mn[3], mx[3];
                        if (rp::BrushBounds(b, mn, mx) && out[0] >= mn[0] && out[0] <= mx[0] && out[1] >= mn[1] && out[1] <= mx[1] && mx[2] <= out[2] + 16 && mx[2] > best) best = mx[2];
                    });
                if (best > -1e29f) out[2] = best; else note = " (no floor brush found under point, used camera height)";
            }
        }
        static const float kGridSizes[] = { 0.0f, 8.0f, 16.0f, 32.0f, 64.0f };
        float g = (snapIdx >= 0 && snapIdx < 5) ? kGridSizes[snapIdx] : 0.0f;
        if (g > 0.0f) for (int i = 0; i < 3; ++i) out[i] = roundf(out[i] / g) * g;
        return true;
    }

    void OnSpawnDoor(void*)
    {
        if (!rp::host->WorldEntity(rp::self)) { SetStatus("Open a map first."); return; }
        if (!rp::detail::ImportKeepsLinks()) { SetStatus("This MTPlugins host is older than 1.1.0 and drops target keys on import. Update MTPlugins."); return; }
        ScanResult s = ScanMap();
        std::string gscNote; std::vector<ZonePair> pairs = LoadZonePairs(Text("customGsc"), gscNote);
        if (NeedsSetup(s, pairs)) { ShowSetup(); SetStatus("First-time setup: fill in the setup window and press Save, then spawn again."); return; }

        DoorSpec d = {};
        int dt = rp::host->ui->ComboCurrent(g_doorType);
        d.type = (dt >= 0 && dt <= 4) ? (DoorType)dt : DOOR_DEBRIS;

        std::string rawModel = Text("model");
        if (rawModel.empty()) rawModel = s.lastModel;
        d.models = SplitCsv(rawModel);
        if (d.models.empty()) { SetStatus("Type a model name (or select a script_model and click 'Pick from selection')."); return; }

        d.flag = Text("flag");
        if (d.flag.empty() && rp::host->ui->IsChecked(g_sameFlag))
        {
            if (s.lastFlag.empty()) { SetStatus("There is no earlier door with a flag to copy."); return; }
            d.flag = s.lastFlag;
        }
        if (d.flag.empty())
        {
            int pick = rp::host->ui->ComboCurrent(g_flagCombo);
            if (pick >= 1 && pick <= (int)g_flagChoices.size()) d.flag = g_flagChoices[pick - 1];
        }
        if (d.flag.empty()) { SetStatus("Pick a zone flag in the dropdown, tick 'Same flag as last door', or type one."); return; }

        double scale, cost, mx, my, mz, yaw, number;
        if (!Read("scale", s.lastScale.empty() ? 1 : atof(s.lastScale.c_str()), scale) ||
            !Read("cost", s.lastCost.empty() ? 1000 : atof(s.lastCost.c_str()), cost) ||
            !Read("moveX", 0, mx) || !Read("moveY", 0, my) || !Read("moveZ", 376, mz) ||
            !Read("yaw", 0, yaw) || !Read("number", s.highest + 1, number)) return;
        if (scale <= 0 || cost < 0 || number < 1 || number != floor(number)) { SetStatus("Scale must be above 0, cost 0 or more, number a whole number from 1."); return; }

        d.sound = Text("sound"); d.fxId = Text("fxId");
        d.randomizePile = rp::host->ui->IsChecked(g_randPile) != 0;
        for (const std::string& m : d.models) if (!rp::detail::CleanText(m)) { SetStatus("No quotes or line breaks in model names."); return; }
        for (const std::string& t : { d.flag, d.sound, d.fxId }) if (!rp::detail::CleanText(t)) { SetStatus("No quotes or line breaks in flag, sound, or FX."); return; }

        int n = (int)number;
        d.targetName = s.trigPrefix + std::to_string(n);
        d.structName = s.structPrefix + std::to_string(n);
        if (s.usedTargets.count(d.targetName)) { SetStatus(d.targetName + " already exists in the map. Clear the number field to use the next free one."); return; }
        d.baseScale = scale; d.cost = Num(std::floor(cost));
        d.moveVec[0] = (float)mx; d.moveVec[1] = (float)my; d.moveVec[2] = (float)mz;

        double tw, tl, th, cw, cl, ch;
        if (!Read("trigW", 259.5, tw) || !Read("trigL", 287.25, tl) || !Read("trigH", 452, th) ||
            !Read("clipW", 204.3, cw) || !Read("clipL", 31, cl) || !Read("clipH", 251, ch)) return;
        if (tw <= 0 || tl <= 0 || th <= 0 || cw <= 0 || cl <= 0 || ch <= 0) { SetStatus("Sizes must be above 0."); return; }

        std::string note;
        if (!ComputePlacementPoint(rp::host->ui->ComboCurrent(g_place), "distance", rp::host->ui->ComboCurrent(g_snapCombo), d.base, note)) return;
        bool alongY = rp::host->ui->ComboCurrent(g_orient) == 1;
        d.yaw = (float)(yaw + (alongY ? 90.0 : 0.0));

        auto MakeBox = [&](Box& b, double W, double L, double H, float ox, float oy) {
            double hx = (alongY ? L : W) * 0.5, hy = (alongY ? W : L) * 0.5;
            b.mn[0] = d.base[0] + ox - (float)hx; b.mx[0] = d.base[0] + ox + (float)hx;
            b.mn[1] = d.base[1] + oy - (float)hy; b.mx[1] = d.base[1] + oy + (float)hy;
            b.mn[2] = d.base[2];                  b.mx[2] = d.base[2] + (float)H;
        };

        MakeBox(d.clip, cw, cl, ch, 0.0f, 0.0f);
        if (d.type == DOOR_DOUBLE_DEBRIS)
        {
            float offset = (float)((cl + tl) * 0.5);
            MakeBox(d.trigger, tw, tl, th, alongY ? offset : 0.0f, alongY ? 0.0f : offset);
            MakeBox(d.trigger2, tw, tl, th, alongY ? -offset : 0.0f, alongY ? 0.0f : -offset);
        }
        else
        {
            MakeBox(d.trigger, tw, tl, th, 0.0f, 0.0f);
        }

        if (!rp::ImportEntities(DoorText(d), ("Spawn " + d.targetName).c_str())) { SetStatus("Radiant refused the import, see RadiantPlugins.log."); return; }
        g_lastSpawnedGuids = rp::SelectedEntityGuids();
        for (int i = 0; i < 3; ++i) g_lastSpawnBase[i] = d.base[i];
        g_hasLastBase = true;

        if (rp::host->ui->IsChecked(g_autoCost) && d.type != DOOR_ELECTRIC)
            rp::host->ui->SetEditText(Field("cost"), Num(std::floor(cost) + 500.0).c_str());

        bool flagInGsc = pairs.empty();
        for (const ZonePair& z : pairs) if (z.flag == d.flag) { flagInGsc = true; break; }
        if (!d.flag.empty() && !flagInGsc)
        {
            g_lastMissingFlag = d.flag;
            if (g_copyGscBtn) rp::host->ui->SetEnabled(g_copyGscBtn, 1);
            note += " (flag '" + d.flag + "' not in GSC yet - click 'Copy GSC line')";
        }
        else
        {
            g_lastMissingFlag.clear();
            if (g_copyGscBtn) rp::host->ui->SetEnabled(g_copyGscBtn, 0);
        }

        rp::ConfigSet("last", "saved", "1");
        SaveAutoSettings();
        SetStatus("Spawned " + d.targetName + ", flag " + d.flag + note + ". Ctrl+Z removes the whole door.");
        OnScan(nullptr);
    }

    void OnSpawnBarrierCombo(void*)
    {
        if (!rp::host->WorldEntity(rp::self)) { SetStatus("Open a map first."); return; }
        if (!rp::detail::ImportKeepsLinks()) { SetStatus("This MTPlugins host is older than 1.1.0 and drops target keys on import. Update MTPlugins."); return; }

        int mode = rp::host->ui->ComboCurrent(g_barMode);
        // 0: Barrier + Traversal + Spawner, 1: Barrier + Spawner, 2: Barrier only,
        // 3: Traversal + Spawner, 4: Traversal only, 5: Spawner only
        bool doBarrier = (mode == 0 || mode == 1 || mode == 2);
        bool doTrav    = (mode == 0 || mode == 3 || mode == 4);
        bool doSpawner = (mode == 0 || mode == 1 || mode == 3 || mode == 5);

        float base[3] = { 0, 0, 0 };
        std::string note;
        if (!ComputePlacementPoint(rp::host->ui->ComboCurrent(g_barPlace), "barDist", rp::host->ui->ComboCurrent(g_barSnap), base, note)) return;

        double extraYaw = 0.0;
        if (!Read("barYaw", 0.0, extraYaw)) return;
        bool alongY = rp::host->ui->ComboCurrent(g_barOrient) == 1;
        double yawDeg = extraYaw + (alongY ? 90.0 : 0.0);

        std::string worldBrushes, entities;
        std::string uid = "bt" + std::to_string(g_barUniqueSeq++);

        if (doBarrier)
        {
            int bi = rp::host->ui->ComboCurrent(g_barCombo);
            if (bi < 0 || bi >= kBarrierCount) bi = 0;
            const EmbeddedPrefab& p = kBarriers[bi];
            TransformPrefabText(p.brushes, p.cx, p.cy, base, yawDeg, uid + "b", worldBrushes);
            TransformPrefabText(p.entities, p.cx, p.cy, base, yawDeg, uid + "b", entities);
        }

        if (doTrav)
        {
            int ti = rp::host->ui->ComboCurrent(g_travCombo);
            if (ti < 0 || ti >= kTraversalCount) ti = 0;
            const EmbeddedPrefab& p = kTraversals[ti];
            // Traversals run along +X in their prefab; when paired with a barrier (which enters from +Y toward -Y),
            // rotate traversal by -90 deg so +X aligns with -Y.
            double travYaw = doBarrier ? (yawDeg - 90.0) : yawDeg;
            TransformPrefabText(p.brushes, p.cx, p.cy, base, travYaw, uid + "t", worldBrushes);
            TransformPrefabText(p.entities, p.cx, p.cy, base, travYaw, uid + "t", entities);
        }

        if (doSpawner)
        {
            std::string zoneName = Text("spZone");
            SpawnerZone tmpl;
            int zIdx = rp::host->ui->ComboCurrent(g_spZoneCombo);
            if (zIdx >= 0 && zIdx < (int)g_spawnerZones.size())
            {
                tmpl = g_spawnerZones[zIdx];
                if (zoneName.empty()) zoneName = tmpl.targetname;
            }
            if (zoneName.empty()) zoneName = "start_zone_spawners";
            if (!rp::detail::CleanText(zoneName)) { SetStatus("No quotes or line breaks in spawner zone name."); return; }

            int stIdx = rp::host->ui->ComboCurrent(g_spTypeCombo);
            std::string nw = tmpl.noteworthy.empty() ? "riser_location" : tmpl.noteworthy;
            if (stIdx == 1) nw = "riser_location";
            else if (stIdx == 2) nw = "spawn_location";
            else if (stIdx == 3) nw = "dog_location";

            std::string sstr = tmpl.scriptString.empty() ? "find_flesh" : tmpl.scriptString;
            std::string col = tmpl.color.empty() ? "1 0 0" : tmpl.color;

            // Place spawner 112 units outside (along rotated +Y) if paired with barrier/traversal, else at base
            double distOut = (doBarrier || doTrav) ? 112.0 : 0.0;
            double rad = yawDeg * 3.14159265358979323846 / 180.0;
            float sx = base[0] + (float)(-sin(rad) * distOut);
            float sy = base[1] + (float)(cos(rad) * distOut);
            float sz = base[2];
            double faceYaw = fmod(270.0 + yawDeg + 360.0, 360.0);

            Keys sp = {
                { "classname", "script_struct" },
                { "angles", "0 " + Num(faceYaw) + " 0" },
                { "origin", Num(sx) + " " + Num(sy) + " " + Num(sz) },
                { "script_noteworthy", nw },
                { "script_string", sstr },
                { "targetname", zoneName },
                { "_color", col }
            };
            if (!tmpl.scriptInt.empty()) sp.push_back({ "script_int", tmpl.scriptInt });
            if (!tmpl.radius.empty()) sp.push_back({ "radius", tmpl.radius });
            if (!tmpl.height.empty()) sp.push_back({ "height", tmpl.height });
            entities += Entity(sp);
        }

        std::string fullText = "{\n\"classname\" \"worldspawn\"\n" + worldBrushes + "}\n" + entities;
        rp::host->DeselectAll(rp::self);
        if (!rp::host->ImportMapText(rp::self, fullText.c_str(), "Spawn Barrier / Traversal"))
        {
            SetStatus("Radiant refused the import, see RadiantPlugins.log.");
            return;
        }
        g_lastSpawnedGuids = rp::SelectedEntityGuids();
        rp::ConfigSet("last", "saved", "1");
        SaveAutoSettings();

        std::string what;
        if (doBarrier) what += "barrier";
        if (doTrav) { if (!what.empty()) what += " + "; what += "traversal"; }
        if (doSpawner) { if (!what.empty()) what += " + "; what += "spawner"; }
        SetStatus("Spawned " + what + note + ". Ctrl+Z removes everything.");
        OnScan(nullptr);
    }

    void OnPrimarySpawn(void*)
    {
        int tab = g_tabs ? rp::host->ui->TabCurrent(g_tabs) : 0;
        if (tab == 1) OnSpawnBarrierCombo(nullptr);
        else OnSpawnDoor(nullptr);
    }

    void OnSelectDoor(void*)
    {
        int i = rp::host->ui->ComboCurrent(g_doorListCombo);
        if (i < 0 || i >= (int)g_doorGuids.size() || !rp::Has(&rp::host->SelectEntityByGuid) || !rp::host->SelectEntityByGuid)
        {
            SetStatus("No door selected or host cannot select by GUID.");
            return;
        }
        rp::host->DeselectAll(rp::self);
        rp::host->SelectEntityByGuid(rp::self, g_doorGuids[i].c_str());
        SetStatus("Selected door trigger in Radiant.");
    }

    void OnCopyDoorSettings(void*)
    {
        int idx = rp::host->ui->ComboCurrent(g_doorListCombo);
        if (idx < 0 || idx >= (int)g_doorGuids.size()) { SetStatus("No door selected in Door Inspector."); return; }
        std::vector<ModToolsEntity> trigs = rp::FindEntitiesByGuid({ g_doorGuids[idx] });
        if (trigs.empty() || !trigs[0]) { SetStatus("Could not find that door in the map."); return; }

        rp::KeyValues tkv = rp::GetKeys(trigs[0]);
        std::string target = rp::FindKey(tkv, "target");
        std::string cost = rp::FindKey(tkv, "zombie_cost");
        std::string flag = rp::FindKey(tkv, "script_flag");
        std::string snd = rp::FindKey(tkv, "script_sound");
        std::string fx = rp::FindKey(tkv, "script_fxid");

        auto MeasureEntity = [&](ModToolsEntity e, Box& out) -> bool {
            if (!rp::Has(&rp::host->BrushBounds) || !rp::host->BrushBounds) return false;
            out = { { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
            rp::ForEachEntityBrush(e, [&](ModToolsBrush br) {
                float mn[3], mx[3];
                if (rp::BrushBounds(br, mn, mx)) for (int i = 0; i < 3; ++i) { out.mn[i] = std::min(out.mn[i], mn[i]); out.mx[i] = std::max(out.mx[i], mx[i]); }
            });
            return out.mn[0] <= out.mx[0];
        };

        Box tb = {}, cb = {}; bool hasTb = MeasureEntity(trigs[0], tb), hasCb = false;
        std::string mdl, scl, yawStr;
        ModToolsEntity world = rp::host->WorldEntity(rp::self);
        rp::ForEachEntity([&](ModToolsEntity e) {
            if (e == world) return;
            rp::KeyValues kv = rp::GetKeys(e);
            if (rp::FindKey(kv, "targetname") != target) return;
            std::string cls = rp::FindKey(kv, "classname");
            if (cls == "script_model" && mdl.empty())
            {
                mdl = rp::FindKey(kv, "model");
                scl = rp::FindKey(kv, "modelscale");
                std::string ang = rp::FindKey(kv, "angles");
                std::istringstream iss(ang); double p = 0, y = 0;
                if (iss >> p >> y) yawStr = Num(y);
            }
            else if (cls == "script_brushmodel" && !hasCb)
            {
                hasCb = MeasureEntity(e, cb);
            }
        });

        const ModToolsUiApi* ui = rp::host->ui;
        if (!mdl.empty()) ui->SetEditText(Field("model"), mdl.c_str());
        if (!scl.empty()) ui->SetEditText(Field("scale"), scl.c_str());
        if (!cost.empty()) ui->SetEditText(Field("cost"), cost.c_str());
        if (!flag.empty()) ui->SetEditText(Field("flag"), flag.c_str());
        ui->SetEditText(Field("sound"), snd.c_str());
        ui->SetEditText(Field("fxId"), fx.c_str());
        if (!yawStr.empty()) ui->SetEditText(Field("yaw"), yawStr.c_str());
        bool alongY = ui->ComboCurrent(g_orient) == 1;
        if (hasTb)
        {
            double w = tb.mx[0] - tb.mn[0], l = tb.mx[1] - tb.mn[1], h = tb.mx[2] - tb.mn[2];
            ui->SetEditText(Field("trigW"), Num(alongY ? l : w).c_str());
            ui->SetEditText(Field("trigL"), Num(alongY ? w : l).c_str());
            ui->SetEditText(Field("trigH"), Num(h).c_str());
        }
        if (hasCb)
        {
            double w = cb.mx[0] - cb.mn[0], l = cb.mx[1] - cb.mn[1], h = cb.mx[2] - cb.mn[2];
            ui->SetEditText(Field("clipW"), Num(alongY ? l : w).c_str());
            ui->SetEditText(Field("clipL"), Num(alongY ? w : l).c_str());
            ui->SetEditText(Field("clipH"), Num(h).c_str());
        }
        SetStatus("Loaded settings from " + target + ".");
    }

    void OnAuditDoors(void*)
    {
        if (!rp::host->WorldEntity(rp::self)) { SetStatus("Open a map first."); return; }
        std::string gscNote; std::vector<ZonePair> pairs = LoadZonePairs(Text("customGsc"), gscNote);
        std::set<std::string> gscFlags;
        for (const ZonePair& z : pairs) gscFlags.insert(z.flag);

        struct TrigInfo { std::string target, tn, nw, flag; Box box; bool hasBox; };
        std::vector<TrigInfo> trigs;
        std::map<std::string, int> clipCount, dynClipCount, modelCount, structCount;
        std::map<std::string, Box> clipBoxes;

        auto Measure = [&](ModToolsEntity e, Box& out) -> bool {
            if (!rp::Has(&rp::host->BrushBounds) || !rp::host->BrushBounds) return false;
            out = { { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
            rp::ForEachEntityBrush(e, [&](ModToolsBrush br) {
                float mn[3], mx[3];
                if (rp::BrushBounds(br, mn, mx)) for (int i = 0; i < 3; ++i) { out.mn[i] = std::min(out.mn[i], mn[i]); out.mx[i] = std::max(out.mx[i], mx[i]); }
            });
            return out.mn[0] <= out.mx[0];
        };

        ModToolsEntity world = rp::host->WorldEntity(rp::self);
        rp::ForEachEntity([&](ModToolsEntity e) {
            if (e == world) return;
            rp::KeyValues kv = rp::GetKeys(e);
            std::string cls = rp::FindKey(kv, "classname"), tn = rp::FindKey(kv, "targetname");
            if (cls == "trigger_use_touch" && (tn == "zombie_debris" || tn == "zombie_door"))
            {
                TrigInfo ti; ti.target = rp::FindKey(kv, "target"); ti.tn = tn;
                ti.nw = rp::FindKey(kv, "script_noteworthy"); ti.flag = rp::FindKey(kv, "script_flag");
                ti.hasBox = Measure(e, ti.box);
                trigs.push_back(ti);
            }
            else if (cls == "script_brushmodel" && !tn.empty())
            {
                clipCount[tn]++;
                if (rp::FindKey(kv, "DYNAMICPATH") == "1") dynClipCount[tn]++;
                Box cb = {};
                if (Measure(e, cb) && clipBoxes.find(tn) == clipBoxes.end()) clipBoxes[tn] = cb;
            }
            else if (cls == "script_model" && !tn.empty())
            {
                modelCount[tn]++;
                std::string st = rp::FindKey(kv, "target");
                if (!st.empty()) structCount[tn]++;
            }
        });

        std::vector<std::string> issues;
        for (const TrigInfo& t : trigs)
        {
            std::string name = t.target.empty() ? "(no target)" : t.target;
            if (t.target.empty()) { issues.push_back("A " + t.tn + " trigger has no 'target' key."); continue; }
            if (t.flag.empty() && t.nw != "electric_door") issues.push_back(name + ": missing script_flag.");
            else if (!t.flag.empty() && !gscFlags.empty() && !gscFlags.count(t.flag))
                issues.push_back(name + ": flag '" + t.flag + "' not found in GSC.");
            if (clipCount[t.target] == 0) issues.push_back(name + ": no script_brushmodel clip found.");
            else if (dynClipCount[t.target] == 0) issues.push_back(name + ": clip is missing DYNAMICPATH = 1.");
            if (modelCount[t.target] == 0) issues.push_back(name + ": no script_model found.");
            if (t.tn == "zombie_debris" && structCount[t.target] == 0) issues.push_back(name + ": model has no target script_struct.");
            if (t.hasBox && clipBoxes.count(t.target))
            {
                const Box& cb = clipBoxes[t.target];
                if ((cb.mx[0] - cb.mn[0]) >= (t.box.mx[0] - t.box.mn[0]) && (cb.mx[1] - cb.mn[1]) >= (t.box.mx[1] - t.box.mn[1]))
                    issues.push_back(name + ": clip is >= trigger (players may not reach prompt).");
            }
        }

        std::string report;
        if (trigs.empty()) report = "No zombie_debris or zombie_door triggers found in this map.";
        else if (issues.empty()) report = "All " + std::to_string(trigs.size()) + " door(s) passed! No issues found.";
        else
        {
            report = "Found " + std::to_string(issues.size()) + " issue(s) across " + std::to_string(trigs.size()) + " door(s):\n\n";
            size_t cap = std::min<size_t>(issues.size(), 25);
            for (size_t i = 0; i < cap; ++i) report += "- " + issues[i] + "\n";
            if (issues.size() > cap) report += "...and " + std::to_string(issues.size() - cap) + " more.";
        }

        if (g_auditDlg && g_auditLabel)
        {
            rp::host->ui->SetLabelText(g_auditLabel, report.c_str());
            rp::host->ui->SetVisible(g_auditDlg, 1);
        }
        SetStatus(issues.empty() ? report : "Audit found " + std::to_string(issues.size()) + " issue(s).");
    }

    void OnSelectLastSpawned(void*)
    {
        if (g_lastSpawnedGuids.empty() || !rp::Has(&rp::host->SelectEntityByGuid) || !rp::host->SelectEntityByGuid)
        {
            SetStatus("Nothing spawned in this session yet.");
            return;
        }
        rp::host->DeselectAll(rp::self);
        for (const std::string& g : g_lastSpawnedGuids) rp::host->SelectEntityByGuid(rp::self, g.c_str());
        SetStatus("Re-selected last spawned entities.");
    }

    void OnCopyGscLine(void*)
    {
        if (g_lastMissingFlag.empty()) { SetStatus("No missing flag to copy."); return; }
        std::string line = "zm_zonemgr::add_adjacent_zone( \"zone_a\", \"zone_b\", \"" + g_lastMissingFlag + "\" );";
        CopyToClipboard(line);
        SetStatus("Copied to clipboard: " + line);
    }

    void OnResize(void*)
    {
        double dw, dl, dh;
        if (!Read("growW", 0, dw) || !Read("growL", 0, dl) || !Read("growH", 0, dh)) return;
        if (!rp::Has(&rp::host->BrushBounds) || !rp::host->BrushBounds) { SetStatus("This MTPlugins host cannot read brush bounds. Update MTPlugins."); return; }
        std::vector<std::string> guids = rp::SelectedEntityGuids();
        if (guids.empty()) { SetStatus("Select the trigger and/or clip first."); return; }
        int changed = 0, skipped = 0;
        for (const std::string& g : guids)
        {
            ModToolsEntity e = rp::FindEntitiesByGuid({ g })[0];
            std::string text;
            if (!e || !rp::WriteEntityText(e, text)) { ++skipped; continue; }
            std::string cls = rp::FindKey(rp::ParseKeys(text), "classname");
            bool trig = cls == "trigger_use_touch";
            if (!trig && cls != "script_brushmodel") { ++skipped; continue; }
            Box b = { { 1e30f, 1e30f, 1e30f }, { -1e30f, -1e30f, -1e30f } };
            rp::ForEachEntityBrush(e, [&](ModToolsBrush br) {
                float mn[3], mx[3];
                if (rp::BrushBounds(br, mn, mx)) for (int i = 0; i < 3; ++i) { b.mn[i] = std::min(b.mn[i], mn[i]); b.mx[i] = std::max(b.mx[i], mx[i]); }
            });
            if (b.mn[0] > b.mx[0]) { ++skipped; continue; }
            b.mn[0] -= (float)dw * 0.5f; b.mx[0] += (float)dw * 0.5f; b.mn[1] -= (float)dl * 0.5f; b.mx[1] += (float)dl * 0.5f; b.mx[2] += (float)dh;
            if (b.mx[0] - b.mn[0] < 1 || b.mx[1] - b.mn[1] < 1 || b.mx[2] - b.mn[2] < 1) { ++skipped; continue; }
            std::vector<std::string> oldBrush = rp::BrushGuidsInText(text);
            std::string brush = BoxBrush(b, trig ? "trigger" : "clip", !trig);
            if (!oldBrush.empty() && oldBrush[0].size() == 38) { size_t p = brush.find("guid \""); brush.replace(p + 6, 38, oldBrush[0].substr(0, 38)); }
            if (rp::ReplaceEntity(e, ReplaceBrushes(text, brush), "Resize debris").empty()) ++skipped; else ++changed;
        }
        SetStatus("Resized " + std::to_string(changed) + " entity(ies)" + (skipped ? ", skipped " + std::to_string(skipped) + " (wrong class, too small, or see RadiantPlugins.log)." : "."));
    }

    // ---------- presets (DebrisSpawner.ini next to the DLL) -------------------------------------------------------------
    std::vector<std::string> PresetNames()
    {
        std::vector<std::string> v; std::string all = rp::ConfigGet("presets", "names", ""), cur;
        for (char c : all + ",") { if (c == ',') { if (!cur.empty()) v.push_back(cur); cur.clear(); } else cur += c; }
        return v;
    }
    void RefreshPresetCombo(const std::string& select)
    {
        rp::host->ui->ComboClear(g_presetCombo);
        std::vector<std::string> names = PresetNames();
        for (size_t i = 0; i < names.size(); ++i) { rp::host->ui->ComboAdd(g_presetCombo, names[i].c_str()); if (names[i] == select) rp::host->ui->ComboSetCurrent(g_presetCombo, (int)i); }
    }
    std::string CurrentPresetName()
    {
        int i = rp::host->ui->ComboCurrent(g_presetCombo); std::vector<std::string> names = PresetNames();
        return i >= 0 && i < (int)names.size() ? names[i] : std::string();
    }

    void OnSavePreset(void*)
    {
        std::string name = Trimmed(rp::EditText(g_presetName));
        if (name.empty()) { SetStatus("Type a preset name first."); return; }
        for (char c : name) if (!isalnum((unsigned char)c) && c != '_' && c != '-') { SetStatus("Preset names: letters, digits, _ and - only."); return; }
        std::string sec = "preset_" + name;
        for (const TextField& f : g_fields) if (strncmp(f.key, "grow", 4)) rp::ConfigSet(sec.c_str(), f.key, rp::EditText(f.w));
        rp::ConfigSet(sec.c_str(), "doorType", std::to_string(rp::host->ui->ComboCurrent(g_doorType)));
        rp::ConfigSet(sec.c_str(), "placement", std::to_string(rp::host->ui->ComboCurrent(g_place)));
        rp::ConfigSet(sec.c_str(), "orientation", std::to_string(rp::host->ui->ComboCurrent(g_orient)));
        rp::ConfigSet(sec.c_str(), "snap", std::to_string(rp::host->ui->ComboCurrent(g_snapCombo)));
        rp::ConfigSet(sec.c_str(), "sameFlag", rp::host->ui->IsChecked(g_sameFlag) ? "1" : "0");
        rp::ConfigSet(sec.c_str(), "autoCost", rp::host->ui->IsChecked(g_autoCost) ? "1" : "0");
        rp::ConfigSet(sec.c_str(), "randPile", rp::host->ui->IsChecked(g_randPile) ? "1" : "0");
        std::vector<std::string> names = PresetNames();
        if (std::find(names.begin(), names.end(), name) == names.end())
        {
            std::string all; for (const auto& n : names) all += n + ",";
            rp::ConfigSet("presets", "names", all + name);
        }
        RefreshPresetCombo(name);
        SetStatus("Saved preset '" + name + "'.");
    }

    void OnLoadPreset(void*)
    {
        std::string name = CurrentPresetName();
        if (name.empty()) { SetStatus("No preset selected."); return; }
        std::string sec = "preset_" + name;
        for (const TextField& f : g_fields)
            if (strncmp(f.key, "grow", 4)) { std::string v = rp::ConfigGet(sec.c_str(), f.key, "\x01"); if (v != "\x01") rp::host->ui->SetEditText(f.w, v.c_str()); }
        rp::host->ui->ComboSetCurrent(g_doorType, rp::ConfigGetInt(sec.c_str(), "doorType", 0));
        rp::host->ui->ComboSetCurrent(g_place, rp::ConfigGetInt(sec.c_str(), "placement", 1));
        rp::host->ui->ComboSetCurrent(g_orient, rp::ConfigGetInt(sec.c_str(), "orientation", 0));
        rp::host->ui->ComboSetCurrent(g_snapCombo, rp::ConfigGetInt(sec.c_str(), "snap", 0));
        rp::host->ui->SetChecked(g_sameFlag, rp::ConfigGetInt(sec.c_str(), "sameFlag", 0) ? 1 : 0);
        rp::host->ui->SetChecked(g_autoCost, rp::ConfigGetInt(sec.c_str(), "autoCost", 0) ? 1 : 0);
        rp::host->ui->SetChecked(g_randPile, rp::ConfigGetInt(sec.c_str(), "randPile", 0) ? 1 : 0);
        rp::host->ui->SetEditText(g_presetName, name.c_str());
        SetStatus("Loaded preset '" + name + "'.");
    }

    void OnDeletePreset(void*)
    {
        std::string name = CurrentPresetName();
        if (name.empty()) { SetStatus("No preset selected."); return; }
        std::vector<std::string> names = PresetNames();
        names.erase(std::remove(names.begin(), names.end(), name), names.end());
        std::string all;
        for (size_t i = 0; i < names.size(); ++i) { if (i) all += ","; all += names[i]; }
        rp::ConfigSet("presets", "names", all);
        RefreshPresetCombo("");
        SetStatus("Deleted preset '" + name + "'.");
    }

    void OnResetDefaults(void*)
    {
        const ModToolsUiApi* ui = rp::host->ui;
        ui->ComboSetCurrent(g_doorType, 0);
        ui->SetEditText(Field("model"), "");
        ui->SetChecked(g_randPile, 0);
        ui->SetEditText(Field("scale"), "");
        ui->SetEditText(Field("cost"), "1000");
        ui->SetChecked(g_autoCost, 0);
        ui->SetEditText(Field("flag"), "");
        ui->SetChecked(g_sameFlag, 0);
        ui->ComboSetCurrent(g_flagCombo, 0);
        ui->SetEditText(Field("number"), "");
        ui->SetEditText(Field("moveX"), "0");
        ui->SetEditText(Field("moveY"), "0");
        ui->SetEditText(Field("moveZ"), "376");
        ui->SetEditText(Field("yaw"), "0");
        ui->SetEditText(Field("sound"), "");
        ui->SetEditText(Field("fxId"), "");
        ui->ComboSetCurrent(g_place, 1);
        ui->SetEditText(Field("distance"), "256");
        ui->ComboSetCurrent(g_orient, 0);
        ui->ComboSetCurrent(g_snapCombo, 0);
        ui->SetEditText(Field("trigW"), "259.5");
        ui->SetEditText(Field("trigL"), "287.25");
        ui->SetEditText(Field("trigH"), "452");
        ui->SetEditText(Field("clipW"), "204.3");
        ui->SetEditText(Field("clipL"), "31");
        ui->SetEditText(Field("clipH"), "251");
        ui->ComboSetCurrent(g_barMode, 0);
        ui->SetEditText(Field("spZone"), "");
        ui->ComboSetCurrent(g_spTypeCombo, 0);
        ui->ComboSetCurrent(g_barPlace, 1);
        ui->SetEditText(Field("barDist"), "256");
        ui->ComboSetCurrent(g_barOrient, 0);
        ui->SetEditText(Field("barYaw"), "0");
        ui->ComboSetCurrent(g_barSnap, 0);
        SetStatus("Reset fields to defaults.");
    }

    // ---------- building the pane ---------------------------------------------------------------------------------------
    ModToolsWidget AddRow(ModToolsWidget grid, int row, ModToolsWidget root, const char* key, const char* label, const char* def, const char* hint)
    {
        const ModToolsUiApi* ui = rp::host->ui;
        ModToolsWidget edit = ui->LineEdit(def, root);
        ui->SetPlaceholder(edit, hint);
        ui->SetToolTip(edit, hint);
        ui->GridAddWidget(grid, ui->Label(label, root), row, 0);
        ui->GridAddWidget(grid, edit, row, 1);
        g_fields.push_back({ key, edit });
        return edit;
    }

    ModToolsWidget AddCombo(ModToolsWidget grid, int row, ModToolsWidget root, const char* label, std::vector<const char*> items, int current)
    {
        const ModToolsUiApi* ui = rp::host->ui;
        ModToolsWidget c = ui->ComboBox(root);
        for (const char* i : items) ui->ComboAdd(c, i);
        ui->ComboSetCurrent(c, current);
        ui->GridAddWidget(grid, ui->Label(label, root), row, 0);
        ui->GridAddWidget(grid, c, row, 1);
        return c;
    }

    void OnSaveSetup(void*)
    {
        std::string tpl = Trimmed(rp::EditText(g_setupTpl)), trig = Trimmed(rp::EditText(g_setupTrig)), strc = Trimmed(rp::EditText(g_setupStruct));
        for (const std::string& t : { tpl, trig, strc }) if (!rp::detail::CleanText(t)) { SetStatus("No quotes or line breaks in the setup fields."); return; }
        if (trig.empty()) trig = "debris";
        if (strc.empty()) strc = "debris_";
        rp::ConfigSet("setup", "flagTpl", tpl); rp::ConfigSet("setup", "trigPrefix", trig); rp::ConfigSet("setup", "structPrefix", strc); rp::ConfigSet("setup", "done", "1");
        rp::host->ui->SetEditText(Field("flagTpl"), tpl.c_str());
        if (g_dlg) rp::host->ui->SetVisible(g_dlg, 0);
        SetStatus("Setup saved. Press Scan map, then pick a flag and spawn.");
        OnScan(nullptr);
    }

    int OnLoad(void)
    {
        if (!rp::host->ui || !rp::HasUi(&rp::host->ui->ScrollArea)) { rp::Log("this host is too old for the widgets used here (update MTPlugins)"); return 0; }
        const ModToolsUiApi* ui = rp::host->ui;
        ModToolsWidget root = ui->Widget(nullptr);
        ModToolsWidget box = ui->VBox(root);
        ui->LayoutMargins(box, 8, 8, 8, 8);
        if (rp::HasUi(&ui->LayoutSpacing) && ui->LayoutSpacing) ui->LayoutSpacing(box, 6);

        // --- Pinned Top: Map Status & Quick Actions ---
        g_info = ui->Label("Press 'Scan map' to detect existing doors, barriers, and spawners.", root);
        ui->SetWordWrap(g_info, 1);
        ui->BoxAddWidget(box, g_info, 0);
        ModToolsWidget gTopBtns = ui->Grid(); ui->GridColumnStretch(gTopBtns, 0, 1); ui->GridColumnStretch(gTopBtns, 1, 1);
        ModToolsWidget scan = ui->PushButton("Scan map", root);
        ModToolsWidget audit = ui->PushButton("Audit doors", root);
        ui->GridAddWidget(gTopBtns, scan, 0, 0); ui->GridAddWidget(gTopBtns, audit, 0, 1);
        ui->BoxAddLayout(box, gTopBtns, 0);

        // --- Tabbed Content (Doors | Barriers & Trav | Advanced | Manage) ---
        g_tabs = (rp::HasUi(&ui->TabWidget) && ui->TabWidget) ? ui->TabWidget(root) : nullptr;
        ModToolsWidget tabSpawn = g_tabs ? ui->Widget(g_tabs) : root;
        ModToolsWidget tabBar   = g_tabs ? ui->Widget(g_tabs) : root;
        ModToolsWidget tabAdv   = g_tabs ? ui->Widget(g_tabs) : root;
        ModToolsWidget tabMgmt  = g_tabs ? ui->Widget(g_tabs) : root;
        ModToolsWidget boxSpawn = g_tabs ? ui->VBox(tabSpawn) : box;
        ModToolsWidget boxBar   = g_tabs ? ui->VBox(tabBar)   : box;
        ModToolsWidget boxAdv   = g_tabs ? ui->VBox(tabAdv)   : box;
        ModToolsWidget boxMgmt  = g_tabs ? ui->VBox(tabMgmt)  : box;
        if (g_tabs)
        {
            for (ModToolsWidget b : { boxSpawn, boxBar, boxAdv, boxMgmt })
            {
                ui->LayoutMargins(b, 8, 8, 8, 8);
                if (rp::HasUi(&ui->LayoutSpacing) && ui->LayoutSpacing) ui->LayoutSpacing(b, 6);
            }
        }

        // TAB 1: DOORS / DEBRIS
        ui->BoxAddWidget(boxSpawn, ui->Label("<b>Door Setup</b> (blank = copy last door)", tabSpawn), 0);
        ModToolsWidget g1 = ui->Grid(); ui->GridColumnStretch(g1, 1, 1);
        g_doorType = AddCombo(g1, 0, tabSpawn, "Door type", {
            "Flying debris (zombie_debris)",
            "Sliding door (zombie_door)",
            "Swinging door (zombie_door)",
            "Power door (electric_door)",
            "Double-sided debris"
        }, 0);
        AddRow(g1, 1, tabSpawn, "model", "Model(s)", "", "model name(s), comma-separated for a debris pile");
        ModToolsWidget gMdlOpts = ui->Grid(); ui->GridColumnStretch(gMdlOpts, 0, 1);
        ModToolsWidget pickSel = ui->PushButton("Pick from selection", tabSpawn);
        g_randPile = ui->CheckBox("Randomize pile", tabSpawn);
        ui->SetToolTip(g_randPile, "Randomize yaw, slight tilt, and scale on multi-model debris piles.");
        ui->GridAddWidget(gMdlOpts, pickSel, 0, 0); ui->GridAddWidget(gMdlOpts, g_randPile, 0, 1);
        ui->GridAddLayout(g1, gMdlOpts, 2, 1);
        AddRow(g1, 3, tabSpawn, "scale", "Model scale", "", "blank = last debris' modelscale, or 1");

        ui->GridAddWidget(g1, ui->Label("Cost", tabSpawn), 4, 0);
        ModToolsWidget gCost = ui->Grid(); ui->GridColumnStretch(gCost, 1, 1);
        ModToolsWidget costDown = ui->PushButton("<", tabSpawn);
        if (rp::HasUi(&ui->SetMaximumWidth) && ui->SetMaximumWidth) ui->SetMaximumWidth(costDown, 28);
        ModToolsWidget costEdit = ui->LineEdit("1000", tabSpawn);
        ui->SetPlaceholder(costEdit, "zombie_cost");
        ModToolsWidget costUp = ui->PushButton(">", tabSpawn);
        if (rp::HasUi(&ui->SetMaximumWidth) && ui->SetMaximumWidth) ui->SetMaximumWidth(costUp, 28);
        g_autoCost = ui->CheckBox("Auto +500", tabSpawn);
        ui->SetToolTip(g_autoCost, "Automatically add 500 to Cost after each door you spawn.");
        ui->GridAddWidget(gCost, costDown, 0, 0);
        ui->GridAddWidget(gCost, costEdit, 0, 1);
        ui->GridAddWidget(gCost, costUp, 0, 2);
        ui->GridAddWidget(gCost, g_autoCost, 0, 3);
        g_fields.push_back({ "cost", costEdit });
        ui->GridAddLayout(g1, gCost, 4, 1);

        AddRow(g1, 5, tabSpawn, "flag", "Zone flag", "", "typed flag; overrides dropdown & checkbox");
        g_flagCombo = AddCombo(g1, 6, tabSpawn, "Flag choices", { "Pick a flag..." }, 0);
        ui->SetToolTip(g_flagCombo, "Suggestions from the map's GSC, existing doors, and template.");
        g_sameFlag = ui->CheckBox("Same flag as last door", tabSpawn);
        ui->SetToolTip(g_sameFlag, "Keep using the flag of the highest-numbered door in the map.");
        ui->GridAddWidget(g1, g_sameFlag, 7, 1);
        AddRow(g1, 8, tabSpawn, "number", "Door number", "", "blank = next free number (debris1, debris2, ...)");
        ui->BoxAddLayout(boxSpawn, g1, 0);

        ui->BoxAddWidget(boxSpawn, ui->Label("<b>Placement & Sizes</b>", tabSpawn), 0);
        ModToolsWidget g2 = ui->Grid(); ui->GridColumnStretch(g2, 1, 1);
        g_place = AddCombo(g2, 0, tabSpawn, "Spawn", { "In front of camera", "Nearest floor in front of camera", "At selected brush / entity" }, 1);
        AddRow(g2, 1, tabSpawn, "distance", "Distance", "256", "units in front of camera");
        g_orient = AddCombo(g2, 2, tabSpawn, "Door runs", { "Along X (wide side X)", "Along Y (wide side Y)" }, 0);
        g_snapCombo = AddCombo(g2, 3, tabSpawn, "Grid snap", { "Off", "8 units", "16 units", "32 units", "64 units" }, 0);
        ui->BoxAddLayout(boxSpawn, g2, 0);
        ModToolsWidget fitGapBtn = ui->PushButton("Fit to selected doorway gap (2 walls)", tabSpawn);
        ui->BoxAddWidget(boxSpawn, fitGapBtn, 0);

        ModToolsWidget g3 = ui->Grid(); ui->GridColumnStretch(g3, 1, 1); ui->GridColumnStretch(g3, 2, 1); ui->GridColumnStretch(g3, 3, 1);
        const char* labels[2] = { "Trigger", "Clip" };
        const char* keys[2][3] = { { "trigW", "trigL", "trigH" }, { "clipW", "clipL", "clipH" } };
        const char* defs[2][3] = { { "259.5", "287.25", "452" }, { "204.3", "31", "251" } };
        for (int r = 0; r < 2; ++r)
        {
            ui->GridAddWidget(g3, ui->Label(labels[r], tabSpawn), r, 0);
            for (int c = 0; c < 3; ++c)
            {
                ModToolsWidget e = ui->LineEdit(defs[r][c], tabSpawn);
                ui->SetToolTip(e, c == 0 ? "width" : c == 1 ? "length" : "height");
                ui->GridAddWidget(g3, e, r, c + 1);
                g_fields.push_back({ keys[r][c], e });
            }
        }
        ui->BoxAddLayout(boxSpawn, g3, 0);
        if (g_tabs) ui->BoxAddStretch(boxSpawn, 1);

        // TAB 2: BARRIERS & TRAVERSALS
        ui->BoxAddWidget(boxBar, ui->Label("<b>Barrier & Traversal Combo</b>", tabBar), 0);
        ModToolsWidget gb = ui->Grid(); ui->GridColumnStretch(gb, 1, 1);
        g_barMode = AddCombo(gb, 0, tabBar, "Combo", {
            "Barrier + Traversal + Zombie Spawner",
            "Barrier + Zombie Spawner",
            "Barrier only",
            "Traversal + Zombie Spawner",
            "Traversal only",
            "Zombie Spawner only"
        }, 0);

        std::vector<const char*> barNames;
        for (int i = 0; i < kBarrierCount; ++i) barNames.push_back(kBarriers[i].name);
        g_barCombo = AddCombo(gb, 1, tabBar, "Barrier", barNames, 0);

        std::vector<const char*> travNames;
        for (int i = 0; i < kTraversalCount; ++i) travNames.push_back(kTraversals[i].name);
        g_travCombo = AddCombo(gb, 2, tabBar, "Traversal", travNames, 0);
        ui->BoxAddLayout(boxBar, gb, 0);

        ui->BoxAddWidget(boxBar, ui->Label("<b>Zombie Spawner</b> (copies existing zone spawners)", tabBar), 0);
        ModToolsWidget gs = ui->Grid(); ui->GridColumnStretch(gs, 1, 1);
        g_spZoneCombo = AddCombo(gs, 0, tabBar, "Zone", { "Scan map to load spawners" }, 0);
        AddRow(gs, 1, tabBar, "spZone", "Custom zone", "", "optional override, e.g. start_zone_spawners");
        g_spTypeCombo = AddCombo(gs, 2, tabBar, "Spawner type", {
            "Auto (copy from zone)",
            "riser_location",
            "spawn_location",
            "dog_location"
        }, 0);
        ui->BoxAddLayout(boxBar, gs, 0);

        ui->BoxAddWidget(boxBar, ui->Label("<b>Placement & Rotation</b>", tabBar), 0);
        ModToolsWidget gbp = ui->Grid(); ui->GridColumnStretch(gbp, 1, 1);
        g_barPlace = AddCombo(gbp, 0, tabBar, "Spawn", { "In front of camera", "Nearest floor in front of camera", "At selected brush / entity" }, 1);
        AddRow(gbp, 1, tabBar, "barDist", "Distance", "256", "units in front of camera");
        g_barOrient = AddCombo(gbp, 2, tabBar, "Facing", { "Along X (wide side X)", "Along Y (wide side Y)" }, 0);
        AddRow(gbp, 3, tabBar, "barYaw", "Extra Yaw", "0", "extra rotation in degrees (e.g. 180 to flip)");
        g_barSnap = AddCombo(gbp, 4, tabBar, "Grid snap", { "Off", "8 units", "16 units", "32 units", "64 units" }, 0);
        ui->BoxAddLayout(boxBar, gbp, 0);
        if (g_tabs) ui->BoxAddStretch(boxBar, 1);

        // TAB 3: ADVANCED
        ui->BoxAddWidget(boxAdv, ui->Label("<b>Fly-up / Move Vector & Rotation</b>", tabAdv), 0);
        ModToolsWidget gMove = ui->Grid();
        const char* ml[4] = { "Move X", "Move Y", "Move Z", "Yaw" };
        const char* mk[4] = { "moveX", "moveY", "moveZ", "yaw" };
        const char* md[4] = { "0", "0", "376", "0" };
        for (int c = 0; c < 4; ++c)
        {
            ModToolsWidget e = ui->LineEdit(md[c], tabAdv);
            ui->GridAddWidget(gMove, ui->Label(ml[c], tabAdv), 0, c);
            ui->GridAddWidget(gMove, e, 1, c);
            g_fields.push_back({ mk[c], e });
        }
        ui->BoxAddLayout(boxAdv, gMove, 0);
        ModToolsWidget flyHereBtn = ui->PushButton("Set fly-up from camera / selection", tabAdv);
        ui->BoxAddWidget(boxAdv, flyHereBtn, 0);

        ui->BoxAddWidget(boxAdv, ui->Label("<b>Scripting & Audio / FX</b>", tabAdv), 0);
        ModToolsWidget gScr = ui->Grid(); ui->GridColumnStretch(gScr, 1, 1);
        AddRow(gScr, 0, tabAdv, "flagTpl", "Flag template", rp::ConfigGet("setup", "flagTpl", "").c_str(), "optional, e.g. activate_zone_{n}; {n} = next number + 1");
        AddRow(gScr, 1, tabAdv, "customGsc", "Custom GSC", "", "optional path to .gsc or scripts\\zm if outside usermaps");
        AddRow(gScr, 2, tabAdv, "sound", "Sound (opt)", "", "optional script_sound on the trigger");
        AddRow(gScr, 3, tabAdv, "fxId", "FX (opt)", "", "optional script_fxid on the trigger");
        ui->BoxAddLayout(boxAdv, gScr, 0);

        ui->BoxAddWidget(boxAdv, ui->Label("<b>Resize Selected Trigger / Clip</b> (negative shrinks)", tabAdv), 0);
        ModToolsWidget g4 = ui->Grid();
        const char* gl[3] = { "Width +", "Length +", "Height +" }; const char* gk[3] = { "growW", "growL", "growH" };
        for (int c = 0; c < 3; ++c)
        {
            ModToolsWidget e = ui->LineEdit("0", tabAdv);
            ui->SetToolTip(e, "Width = X and length = Y grow around center; height = Z grows upward.");
            ui->GridAddWidget(g4, ui->Label(gl[c], tabAdv), 0, c); ui->GridAddWidget(g4, e, 1, c);
            g_fields.push_back({ gk[c], e });
        }
        ui->BoxAddLayout(boxAdv, g4, 0);
        ModToolsWidget resize = ui->PushButton("Resize selected", tabAdv);
        ui->BoxAddWidget(boxAdv, resize, 0);
        if (g_tabs) ui->BoxAddStretch(boxAdv, 1);

        // TAB 4: MANAGE
        ui->BoxAddWidget(boxMgmt, ui->Label("<b>Door Inspector</b>", tabMgmt), 0);
        ModToolsWidget gInsp = ui->Grid(); ui->GridColumnStretch(gInsp, 0, 1);
        g_doorListCombo = ui->ComboBox(tabMgmt);
        ui->ComboAdd(g_doorListCombo, "Scan map first");
        ui->SetEnabled(g_doorListCombo, 0);
        ModToolsWidget selectDoorBtn = ui->PushButton("Select", tabMgmt);
        ModToolsWidget copyDoorBtn = ui->PushButton("Copy settings", tabMgmt);
        ui->GridAddWidget(gInsp, g_doorListCombo, 0, 0);
        ui->GridAddWidget(gInsp, selectDoorBtn, 0, 1);
        ui->GridAddWidget(gInsp, copyDoorBtn, 0, 2);
        ui->BoxAddLayout(boxMgmt, gInsp, 0);

        ui->BoxAddWidget(boxMgmt, ui->Label("<b>Presets</b>", tabMgmt), 0);
        g_presetName = ui->LineEdit("", tabMgmt); ui->SetPlaceholder(g_presetName, "preset name");
        ui->BoxAddWidget(boxMgmt, g_presetName, 0);
        ModToolsWidget save = ui->PushButton("Save preset", tabMgmt);
        g_presetCombo = ui->ComboBox(tabMgmt);
        ModToolsWidget gPreBtns = ui->Grid(); ui->GridColumnStretch(gPreBtns, 0, 1); ui->GridColumnStretch(gPreBtns, 1, 1);
        ModToolsWidget load = ui->PushButton("Load preset", tabMgmt);
        ModToolsWidget delPre = ui->PushButton("Delete preset", tabMgmt);
        ui->GridAddWidget(gPreBtns, load, 0, 0); ui->GridAddWidget(gPreBtns, delPre, 0, 1);
        ModToolsWidget resetBtn = ui->PushButton("Reset all fields to defaults", tabMgmt);
        ui->BoxAddWidget(boxMgmt, save, 0); ui->BoxAddWidget(boxMgmt, g_presetCombo, 0); ui->BoxAddLayout(boxMgmt, gPreBtns, 0); ui->BoxAddWidget(boxMgmt, resetBtn, 0);
        RefreshPresetCombo("");
        if (g_tabs) ui->BoxAddStretch(boxMgmt, 1);

        if (g_tabs)
        {
            ui->TabAdd(g_tabs, ui->ScrollArea(tabSpawn, g_tabs), "Doors");
            ui->TabAdd(g_tabs, ui->ScrollArea(tabBar, g_tabs), "Barriers");
            ui->TabAdd(g_tabs, ui->ScrollArea(tabAdv, g_tabs), "Advanced");
            ui->TabAdd(g_tabs, ui->ScrollArea(tabMgmt, g_tabs), "Manage");
            ui->BoxAddWidget(box, g_tabs, 1);
        }

        // --- Pinned Bottom: Distinct Primary Spawn Button + Quick Utilities ---
        ModToolsWidget spawn = ui->PushButton(">>>   SPAWN (DOOR / BARRIER)   <<<", root);
        if (rp::HasUi(&ui->SetMinimumHeight) && ui->SetMinimumHeight) ui->SetMinimumHeight(spawn, 38);
        ui->BoxAddWidget(box, spawn, 0);

        ModToolsWidget gQuick = ui->Grid(); ui->GridColumnStretch(gQuick, 0, 1); ui->GridColumnStretch(gQuick, 1, 1);
        ModToolsWidget selLastBtn = ui->PushButton("Select last spawned", root);
        g_copyGscBtn = ui->PushButton("Copy GSC line", root);
        ui->SetEnabled(g_copyGscBtn, 0);
        ui->GridAddWidget(gQuick, selLastBtn, 0, 0);
        ui->GridAddWidget(gQuick, g_copyGscBtn, 0, 1);
        ui->BoxAddLayout(box, gQuick, 0);

        g_status = ui->Label("", root);
        ui->SetWordWrap(g_status, 1);
        ui->BoxAddWidget(box, g_status, 0);

        // Tooltips
        ui->SetToolTip(scan, "Scan the map for existing doors, barriers, zombie spawners, and GSC zone flags.");
        ui->SetToolTip(audit, "Check all doors in the map for missing clips, oversized clips, missing structs, or missing GSC flags.");
        ui->SetToolTip(g_doorType, "Choose what type of door or debris to spawn (all 5 work out of the box).");
        ui->SetToolTip(pickSel, "Copy the model name, scale, and yaw from a selected script_model in Radiant.");
        ui->SetToolTip(costDown, "Decrease Cost by 500.");
        ui->SetToolTip(costEdit, "Points required to buy this door (zombie_cost). Leave blank to copy the last door's cost.");
        ui->SetToolTip(costUp, "Increase Cost by 500.");
        ui->SetToolTip(flyHereBtn, "Set Move X/Y/Z from your current camera or selected brush relative to the last spawned door.");
        ui->SetToolTip(g_place, "Where to spawn the door: in front of camera, nearest floor below camera, or at selection.");
        ui->SetToolTip(g_orient, "Which axis the doorway runs along. Along Y automatically rotates the model and struct 90 degrees.");
        ui->SetToolTip(g_snapCombo, "Snap the spawn position to Radiant's grid (Off, 8, 16, 32, or 64 units).");
        ui->SetToolTip(fitGapBtn, "Select 2 wall/frame brushes on either side of a doorway to auto-fit clip & trigger sizes and orientation.");
        ui->SetToolTip(g_barMode, "Choose whether to spawn a Barrier, Traversal, Zombie Spawner, or a full combo together.");
        ui->SetToolTip(g_barCombo, "Pick a window barrier style (BO1, BO2, BO3, BO4-BOCW, or WAW).");
        ui->SetToolTip(g_travCombo, "Pick a zombie traversal prefab (climb, jump across, jump up/down, mantle).");
        ui->SetToolTip(g_spZoneCombo, "Detected spawner zones in the map; copies KVPs from existing spawners in that zone.");
        ui->SetToolTip(g_spTypeCombo, "Auto copies script_noteworthy from existing spawners, or choose riser / spawn / dog.");
        ui->SetToolTip(g_barPlace, "Where to spawn the barrier/traversal/spawner combo.");
        ui->SetToolTip(g_barOrient, "Which axis the barrier/traversal faces.");
        ui->SetToolTip(g_barSnap, "Snap barrier/traversal spawn position to Radiant's grid.");
        ui->SetToolTip(spawn, "Spawns a Door/Debris (when on Doors tab) or Barrier/Traversal combo (when on Barriers tab) in one Ctrl+Z step.");
        ui->SetToolTip(selLastBtn, "Re-select all entities from the last spawn in this session.");
        ui->SetToolTip(g_copyGscBtn, "Copy a ready-to-paste zm_zonemgr::add_adjacent_zone(...) line for the new flag to your clipboard.");
        ui->SetToolTip(resize, "Grow or shrink the currently selected trigger_use_touch or script_brushmodel clip by the +/- amounts above.");
        ui->SetToolTip(g_doorListCombo, "List of all zombie_debris and zombie_door triggers found in the map.");
        ui->SetToolTip(selectDoorBtn, "Select the chosen door's trigger in Radiant.");
        ui->SetToolTip(copyDoorBtn, "Copy the chosen door's model, scale, cost, flag, and trigger/clip sizes into the spawner fields.");
        ui->SetToolTip(g_presetName, "Type a name for saving a new preset (letters, numbers, _ and - only).");
        ui->SetToolTip(save, "Save the current spawner settings as a named preset in DebrisSpawner.ini.");
        ui->SetToolTip(g_presetCombo, "Choose a saved preset from DebrisSpawner.ini.");
        ui->SetToolTip(load, "Load the selected preset into the spawner fields.");
        ui->SetToolTip(delPre, "Delete the selected preset from DebrisSpawner.ini.");
        ui->SetToolTip(resetBtn, "Reset all spawner fields back to their default values.");
        ui->SetToolTip(Field("moveX"), "X offset for fly-up script_struct (or slide script_vector).");
        ui->SetToolTip(Field("moveY"), "Y offset for fly-up script_struct (or slide script_vector).");
        ui->SetToolTip(Field("moveZ"), "Z height offset for fly-up script_struct (default 376) or slide vector.");
        ui->SetToolTip(Field("yaw"), "Extra yaw rotation (in degrees) added to the spawned script_model.");

        rp::host->OnClicked(rp::self, scan, OnScan, nullptr);
        rp::host->OnClicked(rp::self, audit, OnAuditDoors, nullptr);
        rp::host->OnClicked(rp::self, pickSel, OnPickFromSelection, nullptr);
        rp::host->OnClicked(rp::self, costDown, OnCostDown, nullptr);
        rp::host->OnClicked(rp::self, costUp, OnCostUp, nullptr);
        rp::host->OnClicked(rp::self, flyHereBtn, OnSetFlyUpHere, nullptr);
        rp::host->OnClicked(rp::self, fitGapBtn, OnFitToGap, nullptr);
        rp::host->OnClicked(rp::self, spawn, OnPrimarySpawn, nullptr);
        rp::host->OnClicked(rp::self, selLastBtn, OnSelectLastSpawned, nullptr);
        rp::host->OnClicked(rp::self, g_copyGscBtn, OnCopyGscLine, nullptr);
        rp::host->OnClicked(rp::self, resize, OnResize, nullptr);
        rp::host->OnClicked(rp::self, selectDoorBtn, OnSelectDoor, nullptr);
        rp::host->OnClicked(rp::self, copyDoorBtn, OnCopyDoorSettings, nullptr);
        rp::host->OnClicked(rp::self, save, OnSavePreset, nullptr);
        rp::host->OnClicked(rp::self, load, OnLoadPreset, nullptr);
        rp::host->OnClicked(rp::self, delPre, OnDeletePreset, nullptr);
        rp::host->OnClicked(rp::self, resetBtn, OnResetDefaults, nullptr);

        LoadAutoSettings();

        if (rp::Has(&rp::host->CreateDialogWindow) && rp::host->CreateDialogWindow)
        {
            ModToolsWidget dr = ui->Widget(nullptr);
            ModToolsWidget db = ui->VBox(dr);
            ui->LayoutMargins(db, 10, 10, 10, 10);
            ModToolsWidget intro = ui->Label("<b>First-time setup</b><br>This map has no debris yet and no zone gsc could be read. Set your naming once (saved in DebrisSpawner.ini).", dr);
            ui->SetWordWrap(intro, 1);
            ui->BoxAddWidget(db, intro, 0);
            ModToolsWidget dg = ui->Grid(); ui->GridColumnStretch(dg, 1, 1);
            g_setupTpl = ui->LineEdit("", dr);    ui->SetPlaceholder(g_setupTpl, "e.g. activate_zone_{n}  ({n} = door number + 1)");
            g_setupTrig = ui->LineEdit("debris", dr);
            g_setupStruct = ui->LineEdit("debris_", dr);
            ui->GridAddWidget(dg, ui->Label("Zone flag pattern", dr), 0, 0); ui->GridAddWidget(dg, g_setupTpl, 0, 1);
            ui->GridAddWidget(dg, ui->Label("Door name prefix", dr), 1, 0);   ui->GridAddWidget(dg, g_setupTrig, 1, 1);
            ui->GridAddWidget(dg, ui->Label("Fly-up struct prefix", dr), 2, 0); ui->GridAddWidget(dg, g_setupStruct, 2, 1);
            ui->BoxAddLayout(db, dg, 0);
            ModToolsWidget saveSetup = ui->PushButton("Save", dr);
            ui->BoxAddWidget(db, saveSetup, 0);
            ui->BoxAddStretch(db, 1);
            rp::host->OnClicked(rp::self, saveSetup, OnSaveSetup, nullptr);
            g_dlg = rp::host->CreateDialogWindow(rp::self, "Debris Spawner setup", dr, 420, 240);

            ModToolsWidget ar = ui->Widget(nullptr);
            ModToolsWidget ab = ui->VBox(ar);
            ui->LayoutMargins(ab, 10, 10, 10, 10);
            g_auditLabel = ui->Label("", ar);
            ui->SetWordWrap(g_auditLabel, 1);
            ui->BoxAddWidget(ab, g_auditLabel, 0);
            ui->BoxAddStretch(ab, 1);
            g_auditDlg = rp::host->CreateDialogWindow(rp::self, "Door Audit Report", ui->ScrollArea(ar, nullptr), 460, 340);
        }

        g_pane = rp::host->CreatePane(rp::self, "Debris Spawner", g_tabs ? root : ui->ScrollArea(root, nullptr), 360, 660);
        if (ModToolsWidget menu = rp::host->AddMenu(rp::self, "Debris Spawner"))
            if (g_pane) rp::host->AddMenuAction(rp::self, menu, rp::host->PaneToggleAction(rp::self, g_pane));
        return 1;
    }

    void OnMapLoaded(const wchar_t*)
    {
        if (!g_status) return;
        SetStatus("");
        OnScan(nullptr);
    }
    void OnSettings(void) { if (g_pane) rp::host->ShowPane(rp::self, g_pane, 1); }
}

extern "C" MODTOOLS_PLUGIN_EXPORT const ModToolsPluginApi* ModToolsPluginEntry(ModToolsPlugin* self, const ModToolsHostApi* host)
{
    rp::Bind(self, host);
    static ModToolsPluginApi api = {};
    api.size = sizeof api;
    api.apiVersion = MODTOOLS_PLUGIN_API_VERSION;
    api.name = "DebrisSpawner";
    api.displayName = "Debris Spawner";
    api.version = "1.3.0";
    api.author = "ABO3TBIl";
    api.description = "Dockable pane for spawning zombie debris, doors, window barriers, traversals, and zombie spawners.";
    api.OnLoad = OnLoad;
    api.OnMapLoaded = OnMapLoaded;
    api.OnSettings = OnSettings;
    api.apps = MODTOOLS_APP_RADIANT;
    return &api;
}
