#include "IDK.h"

#include <string.h>
#include <string>

namespace idk {

static ObjectTable g_objects;

ObjectTable &objects() { return g_objects; }
OffsetDb &offsets() {
    static OffsetDb db;
    return db;
}

// ------------------------------------------------------------------ helpers

struct FNameId { int32_t index; int32_t number; };

static bool readObjectNameRaw(uint64_t obj, int nameOff, FNameId *out) {
    return readSafe(obj + nameOff, out, sizeof(FNameId));
}

std::string objectName(uint64_t obj) {
    if (!obj || !g_objects.ok) return std::string();
    FNameId id;
    if (!readObjectNameRaw(obj, g_objects.objName, &id)) return std::string();
    return nameOf(id.index);
}

uint64_t objectClass(uint64_t obj) {
    if (!obj || !g_objects.ok) return 0;
    uint64_t cls = 0;
    if (!readPtr(obj + g_objects.objClass, &cls)) return 0;
    return cls;
}

std::string className(uint64_t obj) {
    uint64_t cls = objectClass(obj);
    if (!cls) return std::string();
    return objectName(cls);
}

bool looksLikeObject(uint64_t obj) {
    if (!obj || !inMap(obj, 0x40)) return false;
    uint64_t cls = 0;
    if (!readPtr(obj + g_objects.objClass, &cls) || !inMap(cls, 0x40)) return false;
    FNameId id;
    if (!readObjectNameRaw(obj, g_objects.objName, &id)) return false;
    if (id.index <= 0 || id.index > 4000000) return false;
    if (!readObjectNameRaw(cls, g_objects.objName, &id)) return false;
    if (id.index <= 0 || id.index > 4000000) return false;
    return true;
}

static uint64_t itemAddress(int32_t index) {
    if (index < 0 || index >= g_objects.numElements) return 0;
    const int chunkSize = 64 * 1024;
    int chunkIdx = index / chunkSize;
    int within   = index % chunkSize;
    uint64_t chunk = 0;
    if (!readPtr(g_objects.chunks + (uint64_t)chunkIdx * 8, &chunk) || !inMap(chunk)) return 0;
    return chunk + (uint64_t)within * (uint64_t)g_objects.stride;
}

uint64_t objectAt(int32_t index) {
    uint64_t item = itemAddress(index);
    if (!item) return 0;
    uint64_t obj = 0;
    if (!readPtr(item, &obj)) return 0;
    return obj;
}

// ------------------------------------------------------------------ resolve

static int validateObjectArray(uint64_t arrAddr, int stride, int clsOff, int nameOff, int32_t *numOut) {
    uint64_t chunks = 0;
    int32_t maxE = 0, numE = 0;
    if (!readPtr(arrAddr, &chunks) || !inMap(chunks)) return 0;
    if (!readSafe(arrAddr + 0x10, &maxE, 4)) return 0;
    if (!readSafe(arrAddr + 0x14, &numE, 4)) return 0;
    if (numE < 2000 || numE > 6000000) return 0;
    if (maxE < numE) return 0;

    uint64_t chunk0 = 0;
    if (!readPtr(chunks, &chunk0) || !inMap(chunk0)) return 0;

    // object 0 of a UE4 process is the "None"/package object; sample a spread of indices
    int good = 0, tried = 0;
    int32_t samples[8] = { 0, 1, 2, 17, 100, 1000, 5000, 20000 };
    for (int s = 0; s < 8; s++) {
        int32_t idx = samples[s];
        if (idx >= numE) continue;
        tried++;
        int chunkIdx = idx / 65536, within = idx % 65536;
        uint64_t ch = 0;
        if (!readPtr(chunks + (uint64_t)chunkIdx * 8, &ch) || !inMap(ch)) continue;
        uint64_t item = ch + (uint64_t)within * (uint64_t)stride;
        uint64_t obj = 0;
        if (!readPtr(item, &obj) || !inMap(obj, 0x40)) continue;
        uint64_t cls = 0;
        if (!readPtr(obj + clsOff, &cls) || !inMap(cls, 0x40)) continue;
        FNameId n1, n2;
        if (!readSafe(obj + nameOff, &n1, sizeof(FNameId))) continue;
        if (!readSafe(cls + nameOff, &n2, sizeof(FNameId))) continue;
        if (n1.index <= 0 || n1.index > 4000000) continue;
        if (n2.index <= 0 || n2.index > 4000000) continue;
        std::string on = nameOf(n1.index);
        std::string cn = nameOf(n2.index);
        if (!on.empty() && !cn.empty()) good++;
    }
    if (tried == 0) return 0;
    if (good < tried - 1) return 0;   // allow one miss

    *numOut = numE;
    return 1;
}

bool resolveObjects() {
    if (g_objects.ok) return true;
    if (!names().ok) return false;

    static const int clsCandidates[]  = { 0x10, 0x08, 0x18, 0x20 };
    static const int nameCandidates[] = { 0x18, 0x10, 0x20, 0x28 };
    static const int strides[]        = { 0x18, 0x10, 0x20 };

    std::vector<Region> segs = dataSegments();
    for (const Region &seg : segs) {
        for (uint64_t addr = seg.start; addr + 0x20 <= seg.end; addr += 8) {
            for (size_t si = 0; si < sizeof(strides) / sizeof(strides[0]); si++) {
                int stride = strides[si];
                for (size_t ci = 0; ci < 4; ci++) {
                    int32_t num = 0;
                    if (!validateObjectArray(addr, stride, clsCandidates[ci], nameCandidates[ci], &num))
                        continue;

                    g_objects.arrAddr     = addr;
                    g_objects.stride      = stride;
                    g_objects.objClass    = clsCandidates[ci];
                    g_objects.objName     = nameCandidates[ci];
                    g_objects.numElements = num;
                    readPtr(addr, &g_objects.chunks);
                    readSafe(addr + 0x10, &g_objects.maxElements, 4);
                    g_objects.ok = true;

                    offsets().objClass   = g_objects.objClass;
                    offsets().objName    = g_objects.objName;
                    offsets().itemStride = g_objects.stride;
                    return true;
                }
            }
        }
    }
    return false;
}

// ------------------------------------------------------------------ search

static bool classContains(uint64_t obj, const char *needle) {
    std::string cn = className(obj);
    if (cn.empty()) return false;
    return cn.find(needle) != std::string::npos;
}

uint64_t findChildByName(uint64_t obj, const char *needle, uint64_t from, uint64_t to) {
    if (!obj) return 0;
    for (uint64_t off = from; off + 8 <= to; off += 8) {
        uint64_t p = 0;
        if (!readPtr(obj + off, &p)) break;
        if (!inMap(p, 0x40)) continue;
        if (classContains(p, needle)) return p;
    }
    return 0;
}

std::vector<std::pair<uint64_t, uint64_t>> findAllChildrenByName(uint64_t obj, const char *needle,
                                                                 uint64_t from, uint64_t to) {
    std::vector<std::pair<uint64_t, uint64_t>> out;
    if (!obj) return out;
    for (uint64_t off = from; off + 8 <= to; off += 8) {
        uint64_t p = 0;
        if (!readPtr(obj + off, &p)) break;
        if (!inMap(p, 0x40)) continue;
        if (classContains(p, needle)) out.push_back({ off, p });
    }
    return out;
}

}  // namespace idk
