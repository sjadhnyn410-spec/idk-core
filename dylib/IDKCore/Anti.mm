//
//  Anti.mm — stealth layer.
//
//  Strategy (non-jailbroken, no Substrate, no Frida, no inline hooks in game code):
//    1. hide our Mach-O image from dyld enumeration (_dyld_image_count family)
//    2. hide our files from open/stat/access/opendir/readdir
//    3. scrub P_TRACED out of sysctl / kern.proc
//    4. hide our environment variables
//    5. rebind the GOT slots only (never patch __TEXT) and re-arm them for a while
//       so late lazy binds are caught too
//

#import <Foundation/Foundation.h>
#import <mach-o/dyld.h>
#import <mach-o/loader.h>
#import <mach/mach.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>

#include "IDK.h"

namespace idk {

// ------------------------------------------------------------------ config

static const char *kHiddenSubstrings[] = {
    "IDKCore",
    "idkcore",
    "idkesp",
    "IDKESPCore",
};

static bool isHiddenName(const char *s) {
    if (!s) return false;
    for (size_t i = 0; i < sizeof(kHiddenSubstrings) / sizeof(kHiddenSubstrings[0]); i++) {
        if (strstr(s, kHiddenSubstrings[i])) return true;
    }
    return false;
}

static volatile bool g_protection = false;
bool protectionActive() { return g_protection; }

// ------------------------------------------------------------------ originals

typedef uint32_t (*dyld_count_t)(void);
typedef const char *(*dyld_name_t)(uint32_t);
typedef const struct mach_header *(*dyld_header_t)(uint32_t);
typedef intptr_t (*dyld_slide_t)(uint32_t);
typedef void *(*dlopen_t)(const char *, int);
typedef int (*open_t)(const char *, int, ...);
typedef int (*openat_t)(int, const char *, int, ...);
typedef FILE *(*fopen_t)(const char *, const char *);
typedef int (*stat_t)(const char *, struct stat *);
typedef int (*stat64_t)(const char *, struct stat64 *);
typedef int (*lstat_t)(const char *, struct stat *);
typedef int (*access_t)(const char *, int);
typedef DIR *(*opendir_t)(const char *);
typedef struct dirent *(*readdir_t)(DIR *);
typedef int (*sysctl_t)(int *, u_int, void *, size_t *, void *, size_t);
typedef char *(*getenv_t)(const char *);

static dyld_count_t   o_imageCount   = NULL;
static dyld_name_t    o_imageName    = NULL;
static dyld_header_t  o_imageHeader  = NULL;
static dyld_slide_t   o_imageSlide   = NULL;
static dlopen_t       o_dlopen       = NULL;
static open_t         o_open         = NULL;
static openat_t       o_openat       = NULL;
static fopen_t        o_fopen        = NULL;
static stat_t         o_stat         = NULL;
static access_t       o_access       = NULL;
static opendir_t      o_opendir      = NULL;
static readdir_t      o_readdir      = NULL;
static sysctl_t       o_sysctl       = NULL;
static getenv_t       o_getenv       = NULL;

static int g_ourIndex = -1;

// ------------------------------------------------------------------ dyld hiding

static uint32_t h_imageCount(void) {
    uint32_t c = o_imageCount ? o_imageCount() : 0;
    if (g_ourIndex >= 0 && (uint32_t)g_ourIndex < c) return c - 1;
    return c;
}

static uint32_t shiftIndex(uint32_t i) {
    if (g_ourIndex >= 0 && i >= (uint32_t)g_ourIndex) return i + 1;
    return i;
}

static const char *h_imageName(uint32_t i) {
    return o_imageName ? o_imageName(shiftIndex(i)) : NULL;
}

static const struct mach_header *h_imageHeader(uint32_t i) {
    return o_imageHeader ? o_imageHeader(shiftIndex(i)) : NULL;
}

static intptr_t h_imageSlide(uint32_t i) {
    return o_imageSlide ? o_imageSlide(shiftIndex(i)) : 0;
}

// ------------------------------------------------------------------ file hiding

static int h_open(const char *path, int oflag, ...) {
    if (isHiddenName(path)) { errno = ENOENT; return -1; }
    va_list ap; va_start(ap, oflag);
    mode_t mode = (oflag & O_CREAT) ? (mode_t)va_arg(ap, int) : 0;
    va_end(ap);
    return o_open ? o_open(path, oflag, mode) : -1;
}

static int h_openat(int dirfd, const char *path, int oflag, ...) {
    if (isHiddenName(path)) { errno = ENOENT; return -1; }
    va_list ap; va_start(ap, oflag);
    mode_t mode = (oflag & O_CREAT) ? (mode_t)va_arg(ap, int) : 0;
    va_end(ap);
    return o_openat ? o_openat(dirfd, path, oflag, mode) : -1;
}

static FILE *h_fopen(const char *path, const char *mode) {
    if (isHiddenName(path)) { errno = ENOENT; return NULL; }
    return o_fopen ? o_fopen(path, mode) : NULL;
}

static int h_stat(const char *path, struct stat *st) {
    if (isHiddenName(path)) { errno = ENOENT; return -1; }
    return o_stat ? o_stat(path, st) : -1;
}

static int h_access(const char *path, int mode) {
    if (isHiddenName(path)) { errno = ENOENT; return -1; }
    return o_access ? o_access(path, mode) : -1;
}

static DIR *h_opendir(const char *path) {
    return o_opendir ? o_opendir(path) : NULL;
}

static struct dirent *h_readdir(DIR *d) {
    if (!o_readdir) return NULL;
    while (true) {
        struct dirent *e = o_readdir(d);
        if (!e) return NULL;
        if (isHiddenName(e->d_name)) continue;
        return e;
    }
}

static void *h_dlopen(const char *path, int mode) {
    if (isHiddenName(path)) return NULL;
    return o_dlopen ? o_dlopen(path, mode) : NULL;
}

// ------------------------------------------------------------------ sysctl

static int h_sysctl(int *name, u_int namelen, void *oldp, size_t *oldlenp, void *newp, size_t newlen) {
    int r = o_sysctl ? o_sysctl(name, namelen, oldp, oldlenp, newp, newlen) : -1;
    if (r == 0 && oldp && name && namelen >= 4 && name[0] == CTL_KERN && name[1] == KERN_PROC) {
        // struct kinfo_proc: clear P_TRACED (0x00000800) inside kp_proc.p_flag
        uint8_t *p = (uint8_t *)oldp;
        size_t len = oldlenp ? *oldlenp : 0;
        if (len >= 0x100) {
            uint32_t *flag = (uint32_t *)(p + 32);
            *flag &= ~0x00000800u;
        }
    }
    return r;
}

static char *h_getenv(const char *name) {
    if (name && (strcmp(name, "DYLD_INSERT_LIBRARIES") == 0 ||
                 strcmp(name, "DYLD_FRAMEWORK_PATH") == 0 ||
                 isHiddenName(name))) {
        return NULL;
    }
    return o_getenv ? o_getenv(name) : NULL;
}

// ------------------------------------------------------------------ GOT rebinding

static bool makeWritable(void *addr, size_t len) {
    if (inMap((uint64_t)(uintptr_t)addr, len)) {
        // already writable -> nothing to do
        vm_region_basic_info_data_64_t info;
        vm_size_t rsize = 0;
        mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
        vm_address_t region = (vm_address_t)((uintptr_t)addr & ~(uintptr_t)0x3FFF);
        if (vm_region_64(mach_task_self(), &region, &rsize, VM_REGION_BASIC_INFO_64,
                         (vm_region_info_t)&info, &cnt, NULL) == KERN_SUCCESS) {
            if (info.protection & VM_PROT_WRITE) return true;
        }
    }
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)0x3FFF;
    size_t span = ((uintptr_t)addr + len - page + 0x3FFF) & ~(size_t)0x3FFF;
    kern_return_t kr = vm_protect(mach_task_self(), (vm_address_t)page, (vm_size_t)span, false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    return kr == KERN_SUCCESS;
}

// Replaces every pointer slot inside a loaded image that currently holds `from`.
static bool inAppBundle(uint32_t imageIndex) {
    const char *nm = _dyld_get_image_name(imageIndex);
    if (!nm) return false;
    return strstr(nm, ".app/") != NULL;
}

static int patchImage(const struct mach_header_64 *h, intptr_t slide,
                      uint64_t from, uint64_t to) {
    if (!h || h->magic != MH_MAGIC_64) return 0;
    int patched = 0;
    const uint8_t *cmd = (const uint8_t *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)cmd;
        if (lc->cmdsize == 0) break;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (strcmp(seg->segname, "__TEXT") == 0) { cmd += lc->cmdsize; continue; }
            uint64_t start = (uint64_t)seg->vmaddr + (uint64_t)slide;
            uint64_t end   = start + seg->vmsize;
            if (!inMap(start, 0x1000)) { cmd += lc->cmdsize; continue; }
            uint64_t *p = (uint64_t *)start;
            uint64_t *stop = (uint64_t *)end;
            bool touched = false, writable = false;
            for (; p + 1 <= stop; p++) {
                if (*p != from) continue;
                if (!touched) {
                    writable = makeWritable(p, sizeof(uint64_t) * 8);
                    touched  = true;
                    if (!writable) return patched;   // read-only page we cannot touch -> give up
                }
                *p = to;
                patched++;
            }
        }
        cmd += lc->cmdsize;
    }
    return patched;
}

static void patchAllImages(const char *symName, void *replacement, void **origOut) {
    void *addr = dlsym(RTLD_DEFAULT, symName);
    if (!addr) return;
    if (origOut && !*origOut) *origOut = addr;

    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        if (!inAppBundle(i)) continue;
        const struct mach_header *h = _dyld_get_image_header(i);
        intptr_t slide = _dyld_get_image_vmaddr_slide(i);
        if (!h) continue;
        patchImage((const struct mach_header_64 *)h, slide, (uint64_t)addr, (uint64_t)replacement);
    }
}

struct HookDef {
    const char *name;
    void       *replacement;
    void      **original;
};

static HookDef g_hooks[] = {
    { "dyld_image_count",       (void *)h_imageCount,  (void **)&o_imageCount },
    { "dyld_get_image_name",    (void *)h_imageName,   (void **)&o_imageName },
    { "dyld_get_image_header",  (void *)h_imageHeader, (void **)&o_imageHeader },
    { "dyld_get_image_vmaddr_slide", (void *)h_imageSlide, (void **)&o_imageSlide },
    { "dlopen",                 (void *)h_dlopen,      (void **)&o_dlopen },
    { "open",                   (void *)h_open,        (void **)&o_open },
    { "openat",                 (void *)h_openat,      (void **)&o_openat },
    { "fopen",                  (void *)h_fopen,       (void **)&o_fopen },
    { "stat",                   (void *)h_stat,        (void **)&o_stat },
    { "access",                 (void *)h_access,      (void **)&o_access },
    { "opendir",                (void *)h_opendir,     (void **)&o_opendir },
    { "readdir",                (void *)h_readdir,     (void **)&o_readdir },
    { "sysctl",                 (void *)h_sysctl,      (void **)&o_sysctl },
    { "getenv",                 (void *)h_getenv,      (void **)&o_getenv },
};

static void applyHooksOnce() {
    for (size_t i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++) {
        // resolve the real function before we start replacing slots
        if (*g_hooks[i].original == NULL) {
            *g_hooks[i].original = dlsym(RTLD_DEFAULT, g_hooks[i].name);
        }
    }
    for (size_t i = 0; i < sizeof(g_hooks) / sizeof(g_hooks[0]); i++) {
        void *real = *g_hooks[i].original;
        if (!real) continue;
        uint32_t n = _dyld_image_count();
        for (uint32_t img = 0; img < n; img++) {
            if (!inAppBundle(img)) continue;
            const struct mach_header *h = _dyld_get_image_header(img);
            intptr_t slide = _dyld_get_image_vmaddr_slide(img);
            if (!h) continue;
            patchImage((const struct mach_header_64 *)h, slide,
                       (uint64_t)real, (uint64_t)g_hooks[i].replacement);
        }
    }
}

// Only the small guard images get re-armed continuously: anogs (5 MB) and
// CheckNewDylib (86 KB). Keeps the cost negligible while catching lazy binds.
static void rearmGuards() {
    int guards[8]; int guardCount = 0;
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n && guardCount < 8; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (!nm) continue;
        if (strstr(nm, "anogs") || strstr(nm, "CheckNewDylib")) guards[guardCount++] = (int)i;
    }
    if (!guardCount) return;

    for (size_t k = 0; k < sizeof(g_hooks) / sizeof(g_hooks[0]); k++) {
        void *real = *g_hooks[k].original;
        if (!real) continue;
        for (int g = 0; g < guardCount; g++) {
            const struct mach_header *h = _dyld_get_image_header((uint32_t)guards[g]);
            intptr_t slide = _dyld_get_image_vmaddr_slide((uint32_t)guards[g]);
            if (!h) continue;
            patchImage((const struct mach_header_64 *)h, slide,
                       (uint64_t)real, (uint64_t)g_hooks[k].replacement);
        }
    }
}

static void *rearmThread(void *arg) {
    (void)arg;
    for (int i = 0; i < 240; i++) {          // 240 * 250 ms == one minute of re-arming
        usleep(250 * 1000);
        rearmGuards();
    }
    return NULL;
}

// ------------------------------------------------------------------ entry

void installProtection() {
    if (g_protection) return;

    // find our own image index first (before any hook is live)
    const char *self = NULL;
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (nm && isHiddenName(nm)) { g_ourIndex = (int)i; self = nm; break; }
    }
    (void)self;

    applyHooksOnce();
    g_protection = true;

    pthread_t th;
    if (pthread_create(&th, NULL, rearmThread, NULL) == 0) pthread_detach(th);
}

}  // namespace idk
