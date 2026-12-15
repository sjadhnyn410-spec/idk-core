#include "IDK.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>

namespace idk {

static NameTable g_names;

NameTable &names() { return g_names; }

static bool inRange(uint64_t a) { return inMap(a, 1); }

static bool readAsciiAt(uint64_t addr, char *buf, size_t cap) {
    if (!inRange(addr)) return false;
    if (!inMap(addr, cap)) {
        // near the end of a page — read byte by byte
        size_t i = 0;
        for (; i + 1 < cap; i++) {
            if (!inMap(addr + i, 1)) break;
            char c = *(const char *)(uintptr_t)(addr + i);
            if (c == 0) break;
            buf[i] = c;
        }
        buf[i] = 0;
        return i > 0;
    }
    memcpy(buf, (const void *)(uintptr_t)addr, cap);
    buf[cap - 1] = 0;
    return true;
}

static bool plausibleName(const char *s) {
    if (!s || !*s) return false;
    size_t n = strlen(s);
    if (n == 0 || n > 128) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7e) return false;
    }
    return true;
}

// Read a name from a candidate GNames value using a given layout.
static bool tryReadName(const NameTable &t, int32_t index, char *out, size_t cap) {
    if (index < 0 || index > 4000000) return false;
    uint64_t entry = 0;

    if (t.layout == 0) {
        // FNameEntry*** : base[chunkIdx] -> chunk (array of FNameEntry*)
        uint64_t chunkTable = t.base;
        if (!inRange(chunkTable)) return false;
        uint64_t chunk = 0;
        if (!readPtr(chunkTable + (uint64_t)(index >> 16) * 8, &chunk) || !inRange(chunk)) return false;
        if (!readPtr(chunk + (uint64_t)(index & 0xFFFF) * 8, &entry) || !inRange(entry)) return false;
    } else {
        if (!readPtr(t.base + (uint64_t)index * 8, &entry) || !inRange(entry)) return false;
    }

    if (!readAsciiAt(entry + t.entryName, out, cap)) return false;
    return plausibleName(out);
}

static bool validateTable(const NameTable &t) {
    static const char *expect[] = { "None", "ByteProperty", "IntProperty", "BoolProperty" };
    for (int i = 0; i < 4; i++) {
        char buf[128];
        if (!tryReadName(t, i, buf, sizeof(buf))) return false;
        if (strcmp(buf, expect[i]) != 0) return false;
    }
    // a couple more sanity points (index 4/5 are FloatProperty/ObjectProperty in most builds)
    char buf[128];
    if (!tryReadName(t, 4, buf, sizeof(buf))) return false;
    if (!tryReadName(t, 4096, buf, sizeof(buf))) return false;   // deep index must still resolve
    return true;
}

bool resolveNames() {
    if (g_names.ok) return true;

    std::vector<Region> segs = dataSegments();
    for (const Region &seg : segs) {
        for (uint64_t addr = seg.start; addr + 8 <= seg.end; addr += 8) {
            uint64_t val = *(const uint64_t *)(uintptr_t)addr;
            if (!inRange(val)) continue;

            for (int layout = 0; layout < 2; layout++) {
                for (int nameOff = 8; nameOff <= 16; nameOff += 8) {
                    NameTable t;
                    t.base      = val;
                    t.layout    = layout;
                    t.entryName = nameOff;
                    char probe[128];
                    if (!tryReadName(t, 0, probe, sizeof(probe))) break;   // nothing at this address
                    if (strcmp(probe, "None") != 0) break;
                    if (validateTable(t)) {
                        g_names = t;
                        g_names.ok = true;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

std::string nameOf(int32_t index) {
    char buf[256];
    if (!g_names.ok) return std::string();
    if (!tryReadName(g_names, index, buf, sizeof(buf))) return std::string();
    return std::string(buf);
}

}  // namespace idk
