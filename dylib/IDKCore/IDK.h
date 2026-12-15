//
//  IDK.h — IDK PLUS UE4 runtime kit (PUBG Mobile / UE4.18, arm64, iOS 15+)
//  Non-jailbroken, dylib injection. No Frida, no Substrate, no inline patches
//  inside the game's __TEXT (only data-pointer rebinding -> far less detectable).
//

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>

namespace idk {

// ---------------------------------------------------------------- math types

struct FVector {
    float X, Y, Z;
    FVector() : X(0), Y(0), Z(0) {}
    FVector(float x, float y, float z) : X(x), Y(y), Z(z) {}
    FVector operator-(const FVector& o) const { return FVector(X - o.X, Y - o.Y, Z - o.Z); }
    FVector operator+(const FVector& o) const { return FVector(X + o.X, Y + o.Y, Z + o.Z); }
    FVector operator*(float s) const { return FVector(X * s, Y * s, Z * s); }
    float dot(const FVector& o) const { return X * o.X + Y * o.Y + Z * o.Z; }
    float length() const;
};

struct FRotator {
    float Pitch, Yaw, Roll;
    FRotator() : Pitch(0), Yaw(0), Roll(0) {}
};

struct Camera {
    FVector  loc;
    FRotator rot;
    float    fov   = 90.f;
    bool     valid = false;
};

// ---------------------------------------------------------------- memory map

struct Region { uint64_t start; uint64_t end; };

void buildRegionMap();
bool inMap(uint64_t addr, size_t len = 1);
bool readSafe(uint64_t addr, void *out, size_t len);
bool readPtr(uint64_t addr, uint64_t *out);

std::vector<Region> dataSegments();   // writable segments of the main image

// ---------------------------------------------------------------- name table

struct NameTable {
    uint64_t base     = 0;   // value of GNames  (FNameEntry*** )
    int      layout   = 0;   // 0 = chunked (idx>>16 / idx&0xFFFF), 1 = flat array
    int      entryName = 8;  // offset of the ascii string inside FNameEntry
    bool     ok       = false;
};

NameTable &names();
bool  resolveNames();
std::string nameOf(int32_t index);

// ---------------------------------------------------------------- objects

struct ObjectTable {
    uint64_t arrAddr    = 0;   // address of the FChunkedFixedUObjectArray struct
    uint64_t chunks     = 0;   // value of its `Objects` field (chunk pointer array)
    int32_t  numElements = 0;
    int32_t  maxElements = 0;
    int      stride     = 0x18; // sizeof(FUObjectItem)
    int      objClass   = 0x10;
    int      objName    = 0x18;
    bool     ok         = false;
};

ObjectTable &objects();
bool resolveObjects();
uint64_t objectAt(int32_t index);
bool looksLikeObject(uint64_t obj);
std::string objectName(uint64_t obj);
std::string className(uint64_t obj);
uint64_t    objectClass(uint64_t obj);

// brute force: find first field of `obj` (aligned, within [from,to)) that points
// to an object whose class name contains `needle`. 0 == not found.
uint64_t findChildByName(uint64_t obj, const char *needle, uint64_t from = 0x8, uint64_t to = 0x2000);
std::vector<std::pair<uint64_t, uint64_t>> findAllChildrenByName(uint64_t obj, const char *needle,
                                                                 uint64_t from = 0x8, uint64_t to = 0x2000);

// ---------------------------------------------------------------- world graph

struct GameGraph {
    uint64_t world        = 0;
    uint64_t persistent   = 0;   // ULevel
    uint64_t actorsData   = 0;   // AActor** array
    int32_t  actorCount   = 0;
    uint64_t gameInstance = 0;
    uint64_t localPlayer  = 0;
    uint64_t controller   = 0;   // APlayerController
    uint64_t cameraMgr    = 0;   // APlayerCameraManager
    uint64_t localPawn    = 0;
    uint64_t localState   = 0;   // APlayerState
    uint64_t localPawnComp = 0;  // root component of the local pawn
};

struct OffsetDb {
    int levelActors    = -1;   // offset of TArray<AActor*> inside ULevel
    int actorRoot      = -1;   // offset of RootComponent inside AActor
    int compLocation   = -1;   // offset of FVector (translation) inside component
    int actorState     = -1;   // offset of PlayerState inside AActor
    int cameraCache    = -1;   // offset of FCameraCacheEntry inside PlayerCameraManager
    int povOffset      = 0x10; // FMinimalViewInfo inside the cache entry
    int psName         = -1;   // FString player name inside APlayerState
    int psHealth       = -1;   // float health
    int psTeam         = -1;   // int team id
    int objClass       = 0x10;
    int objName        = 0x18;
    int itemStride     = 0x18;
};

GameGraph &graph();
OffsetDb  &offsets();

bool resolveWorld();
bool resolvePlayerChain();
bool calibrateActors(int samples = 24);
bool readCamera(Camera &out);

// ---------------------------------------------------------------- esp

struct PlayerEntry {
    uint64_t actor;
    FVector  pos;
    FVector  head;
    std::string name;
    float    health = -1.f;
    float    distance = 0.f;
    int      team = -1;
};

void collectPlayers(std::vector<PlayerEntry> &out);

// ---------------------------------------------------------------- ui / cfg

struct Config {
    bool  enabled      = true;
    bool  espPlayers   = true;
    bool  box          = true;
    bool  skeleton     = false;
    bool  health       = true;
    bool  names        = true;
    bool  distance     = true;
    bool  teammates    = false;
    bool  hud          = true;
    float maxDistance  = 800.f;
    float fontSize     = 11.f;
};

Config &config();

void startOverlay();
void stopOverlay();
void panicMode();          // instantly hides everything + stops drawing
void dumpReport();         // writes idk_ue4_dump.json into Documents
std::string reportText();  // same content, shown in-game
bool panicActive();       // true after panicMode()

// ---------------------------------------------------------------- protection

void installProtection();
bool protectionActive();

}  // namespace idk
