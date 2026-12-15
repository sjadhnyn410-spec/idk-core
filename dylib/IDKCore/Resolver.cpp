#include "IDK.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <string>

namespace idk {

static GameGraph g_graph;
static Config    g_config;
static volatile bool g_panic = false;

GameGraph &graph()   { return g_graph; }
Config    &config()  { return g_config; }

static bool g_calibrated = false;

// ------------------------------------------------------------------ helpers

static bool readF(uint64_t addr, float *out) { return readSafe(addr, out, 4); }
static bool readI32(uint64_t addr, int32_t *out) { return readSafe(addr, out, 4); }

static bool readVec(uint64_t addr, FVector *out) {
    float v[3];
    if (!readSafe(addr, v, sizeof(v))) return false;
    out->X = v[0]; out->Y = v[1]; out->Z = v[2];
    return true;
}

static bool finite3(const FVector &v) {
    return isfinite(v.X) && isfinite(v.Y) && isfinite(v.Z) &&
           fabsf(v.X) < 2.0e6f && fabsf(v.Y) < 2.0e6f && fabsf(v.Z) < 2.0e6f;
}

// ------------------------------------------------------------------ world

bool resolveWorld() {
    if (g_graph.world) return true;
    if (!objects().ok) return false;

    std::vector<Region> segs = dataSegments();
    for (const Region &seg : segs) {
        for (uint64_t addr = seg.start; addr + 8 <= seg.end; addr += 8) {
            uint64_t p = *(const uint64_t *)(uintptr_t)addr;
            if (!inMap(p, 0x40)) continue;
            std::string cn = className(p);
            if (cn != "World") continue;
            g_graph.world = p;
            return true;
        }
    }
    return false;
}

static bool readArrayAt(uint64_t base, uint64_t off, uint64_t *data, int32_t *count) {
    uint64_t d = 0;
    int32_t n = 0, cap = 0;
    if (!readPtr(base + off, &d)) return false;
    if (!readI32(base + off + 8, &n)) return false;
    if (!readI32(base + off + 12, &cap)) return false;
    if (*count > 0) { /* unused */ }
    if (n < 0 || n > 100000 || cap < 0 || cap > 200000) return false;
    if (n > 0 && (!inMap(d, (size_t)n * 8))) return false;
    if (n == 0 && d != 0 && !inMap(d)) return false;
    *data = d; *count = n;
    return true;
}

bool resolvePlayerChain() {
    if (!g_graph.world) return false;

    if (!g_graph.gameInstance) {
        g_graph.gameInstance = findChildByName(g_graph.world, "GameInstance");
    }
    if (g_graph.gameInstance && !g_graph.localPlayer) {
        // LocalPlayers is TArray<ULocalPlayer*> — walk the array fields
        for (uint64_t off = 0x8; off < 0x400; off += 8) {
            uint64_t data = 0;
            int32_t count = 0;
            if (!readArrayAt(g_graph.gameInstance, off, &data, &count)) continue;
            if (count < 1 || count > 8) continue;
            uint64_t first = 0;
            if (!readPtr(data, &first)) continue;
            std::string cn = className(first);
            if (cn.find("LocalPlayer") == std::string::npos) continue;
            g_graph.localPlayer = first;
            break;
        }
    }
    if (g_graph.localPlayer && !g_graph.controller) {
        g_graph.controller = findChildByName(g_graph.localPlayer, "PlayerController");
    }

    if (g_graph.controller) {
        if (!g_graph.localPawn) {
            g_graph.localPawn = findChildByName(g_graph.controller, "Pawn");
        }
        if (!g_graph.cameraMgr) {
            g_graph.cameraMgr = findChildByName(g_graph.controller, "PlayerCameraManager");
        }
        if (!g_graph.localState) {
            g_graph.localState = findChildByName(g_graph.controller, "PlayerState");
        }
    }
    return g_graph.controller != 0;
}

// ------------------------------------------------------------------ level

static bool resolvedLevelArray() {
    if (offsets().levelActors >= 0 && g_graph.actorsData) return true;
    if (!g_graph.world) return false;

    if (!g_graph.persistent) {
        g_graph.persistent = findChildByName(g_graph.world, "Level", 0x8, 0x600);
        // make sure it isn't a LevelScriptActor / blueprint
        std::string cn = className(g_graph.persistent);
        if (cn.find("Script") != std::string::npos) g_graph.persistent = 0;
    }
    if (!g_graph.persistent) return false;

    int best = -1; uint64_t bestData = 0; int32_t bestCount = 0;
    for (uint64_t off = 0x8; off < 0x800; off += 8) {
        uint64_t data = 0; int32_t count = 0;
        if (!readArrayAt(g_graph.persistent, off, &data, &count)) continue;
        if (count < 1 || count > 40000) continue;
        uint64_t a0 = 0, a1 = 0;
        if (!readPtr(data, &a0) || !inMap(a0, 0x40)) continue;
        if (count > 1 && (!readPtr(data + 8, &a1) || !inMap(a1, 0x40))) continue;
        if (!looksLikeObject(a0)) continue;
        if (count > bestCount) { bestCount = count; bestData = data; best = (int)off; }
    }
    if (best < 0) return false;

    offsets().levelActors = best;
    g_graph.actorsData   = bestData;
    g_graph.actorCount   = bestCount;
    return true;
}

// find the AActor field that points at its root component
static int calibrateActorRoot() {
    if (offsets().actorRoot >= 0) return offsets().actorRoot;
    if (!g_graph.actorsData || g_graph.actorCount <= 0) return -1;

    const int maxSamples = 40;
    int samples = g_graph.actorCount < maxSamples ? g_graph.actorCount : maxSamples;

    int bestOff = -1, bestScore = 0;
    for (uint64_t off = 0x8; off < 0x600; off += 8) {
        int score = 0, tried = 0;
        for (int i = 1; i < samples; i++) {
            uint64_t actor = 0;
            if (!readPtr(g_graph.actorsData + (uint64_t)i * 8, &actor) || !inMap(actor, 0x40)) continue;
            tried++;
            uint64_t comp = 0;
            if (!readPtr(actor + off, &comp) || !inMap(comp, 0x40)) continue;
            std::string cn = className(comp);
            if (cn.find("Component") != std::string::npos) score++;
        }
        if (tried == 0) break;
        if (score > bestScore) { bestScore = score; bestOff = (int)off; }
    }
    if (bestOff < 0 || bestScore < 3) return -1;
    offsets().actorRoot = bestOff;

    // same trick for the APlayerState pointer (needed for name/health)
    int bestState = -1, bestStateScore = 0;
    for (uint64_t off = 0x8; off < 0x900; off += 8) {
        int score = 0, tried = 0;
        for (int i = 1; i < samples; i++) {
            uint64_t actor = 0;
            if (!readPtr(g_graph.actorsData + (uint64_t)i * 8, &actor) || !inMap(actor, 0x40)) continue;
            tried++;
            uint64_t st = 0;
            if (!readPtr(actor + off, &st) || !inMap(st, 0x40)) continue;
            std::string cn = className(st);
            if (cn.find("PlayerState") != std::string::npos) score++;
        }
        if (tried == 0) break;
        if (score > bestStateScore) { bestStateScore = score; bestState = (int)off; }
    }
    if (bestState >= 0 && bestStateScore >= 3) offsets().actorState = bestState;

    return bestOff;
}

// consensus search for the FVector that holds each actor/component world position
static int calibrateComponentLocation(int rootOff) {
    if (offsets().compLocation >= 0) return offsets().compLocation;
    if (!g_graph.actorsData || g_graph.actorCount <= 0 || rootOff < 0) return -1;

    const int maxSamples = 26;
    int samples = g_graph.actorCount < maxSamples ? g_graph.actorCount : maxSamples;

    std::vector<uint64_t> comps;
    for (int i = 1; i < samples; i++) {
        uint64_t actor = 0, comp = 0;
        if (!readPtr(g_graph.actorsData + (uint64_t)i * 8, &actor)) continue;
        if (!readPtr(actor + (uint64_t)rootOff, &comp)) continue;
        if (!inMap(comp, 0x40)) continue;
        comps.push_back(comp);
    }
    if (comps.size() < 4) return -1;

    int bestOff = -1, bestScore = 0;
    for (uint64_t off = 0x18; off < 0x900; off += 4) {
        std::vector<FVector> pts;
        for (uint64_t comp : comps) {
            FVector v;
            if (!readVec(comp + off, &v)) continue;
            if (!finite3(v)) continue;
            if (fabsf(v.X) + fabsf(v.Y) + fabsf(v.Z) < 1.0f) continue;  // origin / zero scale
            if (fabsf(v.X - 1.f) < 0.01f && fabsf(v.Y - 1.f) < 0.01f && fabsf(v.Z - 1.f) < 0.01f) continue;  // scale 1,1,1
            pts.push_back(v);
        }
        if (pts.size() + 2 < comps.size()) continue;   // must hold for (almost) every actor

        // actors must not all share the same position
        float spread = 0.f;
        for (size_t i = 1; i < pts.size(); i++) spread += (pts[i] - pts[0]).length();
        spread /= (float)(pts.size() - 1);
        if (spread < 5.f) continue;

        int score = (int)pts.size();
        if (score > bestScore) { bestScore = score; bestOff = (int)off; }
    }
    if (bestOff < 0) return -1;
    offsets().compLocation = bestOff;
    return bestOff;
}

bool calibrateActors(int /*samples*/) {
    if (g_calibrated) return true;
    if (!resolvedLevelArray()) return false;
    int rootOff = calibrateActorRoot();
    if (rootOff < 0) return false;
    if (calibrateComponentLocation(rootOff) < 0) return false;
    g_calibrated = true;
    return true;
}

// ------------------------------------------------------------------ camera

bool readCamera(Camera &out) {
    if (!g_graph.cameraMgr) return false;
    if (offsets().cameraCache >= 0) {
        uint64_t base = g_graph.cameraMgr + (uint64_t)offsets().cameraCache + (uint64_t)offsets().povOffset;
        FVector loc; FRotator rot; float fov = 0;
        if (readVec(base, &loc) && readSafe(base + 0xC, &rot, sizeof(FRotator)) &&
            readF(base + 0x18, &fov) && fov > 20.f && fov < 140.f) {
            out.loc = loc; out.rot = rot; out.fov = fov; out.valid = true;
            return true;
        }
    }

    FVector pawnPos;
    bool havePawn = g_graph.localPawn && readVec(g_graph.localPawn + 0x0, &pawnPos);
    (void)havePawn;

    int bestOff = -1; float bestDist = 1e9f; Camera best;
    for (uint64_t off = 0; off < 0x2400; off += 4) {
        FVector loc;
        if (!readVec(g_graph.cameraMgr + off, &loc) || !finite3(loc)) continue;
        float fov = 0;
        if (!readF(g_graph.cameraMgr + off + 0x18, &fov)) continue;
        if (!(fov > 25.f && fov < 130.f)) continue;
        FRotator rot;
        if (!readSafe(g_graph.cameraMgr + off + 0xC, &rot, sizeof(FRotator))) continue;
        if (!isfinite(rot.Pitch) || !isfinite(rot.Yaw)) continue;
        if (fabsf(rot.Pitch) > 90.f) continue;
        float d = fabsf(loc.X) + fabsf(loc.Y) + fabsf(loc.Z);
        if (d < 1e4f) continue;          // must be a world position, not a zeroed struct
        if (d < bestDist) { bestDist = d; bestOff = (int)off; best.loc = loc; best.rot = rot; best.fov = fov; }
    }
    // the camera sits close to the player; pick the candidate closest to the local pawn if we know it
    if (bestOff >= 0 && g_graph.localPawn) {
        uint64_t comp = findChildByName(g_graph.localPawn, "Component", 0x8, 0x600);
        FVector p;
        if (comp && offsets().compLocation >= 0 && readVec(comp + (uint64_t)offsets().compLocation, &p) && finite3(p)) {
            float bestScore = 1e18f; int pick = -1; Camera pickCam;
            for (uint64_t off = 0; off < 0x2400; off += 4) {
                FVector loc;
                if (!readVec(g_graph.cameraMgr + off, &loc) || !finite3(loc)) continue;
                float fov = 0;
                if (!readF(g_graph.cameraMgr + off + 0x18, &fov) || !(fov > 25.f && fov < 130.f)) continue;
                float dist = (loc - p).length();
                if (dist < bestScore) { bestScore = dist; pick = (int)off; pickCam.loc = loc; pickCam.fov = fov;
                    readSafe(g_graph.cameraMgr + off + 0xC, &pickCam.rot, sizeof(FRotator)); }
            }
            if (pick >= 0 && bestScore < 3000.f) { bestOff = pick; best = pickCam; }
        }
    }

    if (bestOff < 0) return false;
    offsets().cameraCache = bestOff;
    out = best;
    out.valid = true;
    return true;
}

// ------------------------------------------------------------------ players

static std::string readFString(uint64_t addr) {
    uint64_t data = 0; int32_t count = 0;
    if (!readPtr(addr, &data)) return std::string();
    if (!readI32(addr + 8, &count)) return std::string();
    if (count <= 0 || count > 64) return std::string();
    if (!inMap(data, (size_t)count * 2)) return std::string();
    std::string out;
    for (int32_t i = 0; i < count - 1; i++) {          // UE FString counts the null terminator
        uint16_t c = 0;
        if (!readSafe(data + (uint64_t)i * 2, &c, 2)) break;
        if (c == 0) break;
        if (c < 0x20 || c > 0x2FFF) { out.clear(); break; }
        if (c < 0x80) out.push_back((char)c);
        else out += "?";                                // arabic names: keep it simple
    }
    return out;
}

void collectPlayers(std::vector<PlayerEntry> &out) {
    out.clear();
    if (!g_graph.actorsData || g_graph.actorCount <= 0) return;
    if (offsets().actorRoot < 0 || offsets().compLocation < 0) return;

    FVector localPos;
    bool haveLocal = false;
    if (g_graph.localPawn) {
        if (!g_graph.localPawnComp)
            g_graph.localPawnComp = findChildByName(g_graph.localPawn, "Component", 0x8, 0x600);
        if (g_graph.localPawnComp)
            haveLocal = readVec(g_graph.localPawnComp + (uint64_t)offsets().compLocation, &localPos);
    }

    for (int32_t i = 0; i < g_graph.actorCount; i++) {
        uint64_t actor = 0;
        if (!readPtr(g_graph.actorsData + (uint64_t)i * 8, &actor) || !inMap(actor, 0x40)) continue;
        if (actor == g_graph.localPawn) continue;

        std::string cn = className(actor);
        if (cn.empty()) continue;
        if (cn.find("Character") == std::string::npos && cn.find("Pawn") == std::string::npos) continue;

        uint64_t comp = 0;
        if (!readPtr(actor + (uint64_t)offsets().actorRoot, &comp) || !inMap(comp, 0x40)) continue;

        FVector pos;
        if (!readVec(comp + (uint64_t)offsets().compLocation, &pos) || !finite3(pos)) continue;

        PlayerEntry e;
        e.actor = actor;
        e.pos   = pos;
        e.head  = FVector(pos.X, pos.Y, pos.Z + 88.f);

        if (haveLocal) {
            e.distance = (pos - localPos).length() * 0.01f;   // uu -> m
            if (config().maxDistance > 0 && e.distance > config().maxDistance) continue;
        }

        uint64_t state = 0;
        if (offsets().actorState >= 0) readPtr(actor + (uint64_t)offsets().actorState, &state);
        else state = findChildByName(actor, "PlayerState", 0x8, 0x800);
        if (state) {
            if (offsets().psName < 0) {
                for (uint64_t off = 0x200; off < 0x700; off += 8) {
                    std::string s = readFString(state + off);
                    if (s.size() >= 2 && s.size() <= 24) { offsets().psName = (int)off; break; }
                }
            }
            if (offsets().psName >= 0) e.name = readFString(state + (uint64_t)offsets().psName);
            if (offsets().psHealth >= 0) readF(state + (uint64_t)offsets().psHealth, &e.health);
        }
        out.push_back(e);
    }
}

// ------------------------------------------------------------------ dump

std::string reportText() {
    char buf[4096];
    int n = snprintf(buf, sizeof(buf),
        "{\n"
        "  \"build\": \"IDKCore 1.0\",\n"
        "  \"names_ok\": %s,\n"
        "  \"names_base\": \"0x%llx\",\n"
        "  \"names_layout\": %d,\n"
        "  \"names_entry_off\": %d,\n"
        "  \"objects_ok\": %s,\n"
        "  \"objects_addr\": \"0x%llx\",\n"
        "  \"object_count\": %d,\n"
        "  \"item_stride\": %d,\n"
        "  \"obj_class_off\": %d,\n"
        "  \"obj_name_off\": %d,\n"
        "  \"gworld\": \"0x%llx\",\n"
        "  \"persistent_level\": \"0x%llx\",\n"
        "  \"actors\": %d,\n"
        "  \"level_actors_off\": %d,\n"
        "  \"actor_root_off\": %d,\n"
        "  \"component_location_off\": %d,\n"
        "  \"camera_cache_off\": %d,\n"
        "  \"ps_name_off\": %d,\n"
        "  \"game_instance\": \"0x%llx\",\n"
        "  \"local_player\": \"0x%llx\",\n"
        "  \"controller\": \"0x%llx\",\n"
        "  \"camera_mgr\": \"0x%llx\",\n"
        "  \"local_pawn\": \"0x%llx\"\n"
        "}\n",
        names().ok ? "true" : "false", (unsigned long long)names().base, names().layout, names().entryName,
        objects().ok ? "true" : "false", (unsigned long long)objects().arrAddr, objects().numElements,
        objects().stride, objects().objClass, objects().objName,
        (unsigned long long)g_graph.world, (unsigned long long)g_graph.persistent,
        g_graph.actorCount, offsets().levelActors, offsets().actorRoot, offsets().compLocation,
        offsets().cameraCache, offsets().psName,
        (unsigned long long)g_graph.gameInstance, (unsigned long long)g_graph.localPlayer,
        (unsigned long long)g_graph.controller, (unsigned long long)g_graph.cameraMgr,
        (unsigned long long)g_graph.localPawn);

    return std::string(buf, (size_t)n);
}

void dumpReport() {
    std::string json = reportText();
    const char *home = getenv("HOME");
    std::string path = std::string(home ? home : "/tmp") + "/Documents/idk_ue4_dump.json";

    FILE *f = fopen(path.c_str(), "w");
    if (f) { fwrite(json.data(), 1, json.size(), f); fclose(f); }
    FILE *g = fopen("/tmp/idk_ue4_dump.json", "w");
    if (g) { fwrite(json.data(), 1, json.size(), g); fclose(g); }
}

void panicMode() { g_panic = true; }
bool panicActive() { return g_panic; }

}  // namespace idk
