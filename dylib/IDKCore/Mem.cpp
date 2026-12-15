#include "IDK.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_region.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <algorithm>

namespace idk {

float FVector::length() const { return sqrtf(X * X + Y * Y + Z * Z); }

static std::vector<Region> g_regions;
static bool g_regionsReady = false;

void buildRegionMap() {
    if (g_regionsReady) return;
    g_regions.clear();

    mach_vm_address_t addr = 0;
    while (true) {
        mach_vm_size_t size = 0;
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        natural_t depth = 0;

        kern_return_t kr = mach_vm_region_recurse(mach_task_self(), &addr, &size, &depth,
                                                  (vm_region_recurse_info_t)&info, &count);
        if (kr != KERN_SUCCESS || size == 0) break;

        Region r;
        r.start = addr;
        r.end   = addr + size;
        g_regions.push_back(r);

        addr += size;
        if (addr < 0x10000) break;   // paranoia
    }
    g_regionsReady = true;
}

bool inMap(uint64_t addr, size_t len) {
    if (addr < 0x1000) return false;
    if (!g_regionsReady) buildRegionMap();
    // binary search for the region that contains addr
    size_t lo = 0, hi = g_regions.size();
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (g_regions[mid].end <= addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= g_regions.size()) return false;
    const Region &r = g_regions[lo];
    if (addr < r.start) return false;
    uint64_t end = addr + (uint64_t)len;
    return end <= r.end && end > addr;
}

bool readSafe(uint64_t addr, void *out, size_t len) {
    if (!inMap(addr, len)) return false;
    memcpy(out, (const void *)(uintptr_t)addr, len);
    return true;
}

bool readPtr(uint64_t addr, uint64_t *out) {
    return readSafe(addr, out, sizeof(uint64_t));
}

static uint64_t g_mainSlide = 0;
static const struct mach_header_64 *g_mainHeader = nullptr;

static void findMainImage() {
    if (g_mainHeader) return;
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (!nm) continue;
        const struct mach_header *h = _dyld_get_image_header(i);
        if (!h) continue;
        if (h->filetype != MH_EXECUTE) continue;
        // first MH_EXECUTE is the app binary
        g_mainHeader = (const struct mach_header_64 *)h;
        g_mainSlide  = _dyld_get_image_vmaddr_slide(i);
        return;
    }
}

std::vector<Region> dataSegments() {
    std::vector<Region> out;
    findMainImage();
    if (!g_mainHeader) return out;

    const uint8_t *p   = (const uint8_t *)(g_mainHeader + 1);
    const uint8_t *end = (const uint8_t *)g_mainHeader + sizeof(struct mach_header_64) +
                         g_mainHeader->sizeofcmds;

    for (uint32_t i = 0; i < g_mainHeader->ncmds && p < end; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            bool writable = (seg->initprot & VM_PROT_WRITE) != 0;
            bool executable = (seg->initprot & VM_PROT_EXECUTE) != 0;
            if (writable && !executable && seg->vmsize > 0) {
                Region r;
                r.start = (uint64_t)seg->vmaddr + (uint64_t)g_mainSlide;
                r.end   = r.start + seg->vmsize;
                if (inMap(r.start, 0x1000)) out.push_back(r);
            }
        }
        p += lc->cmdsize;
    }
    return out;
}

}  // namespace idk
