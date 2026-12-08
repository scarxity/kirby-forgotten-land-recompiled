// Hook points: instructions of the game's code that call into the runtime (tools/patches.py HOOKS). The generated
// code at a hook site runs `rt_hook(c, site)` first; what a hook does lives here, so changing it rebuilds the app,
// not the game code.
//
// rt_hook returns 0: run the site's own instruction, 1: the hook did it all, 2..: jump to the site's targets
// (HOOKS[site][1], in order). The game's own: no HOOKS sites; the script VM's patches (tools/patches.py PATCHES) call
// it only for an access in the null page, and take 1 as "skipped".
#include <pthread.h>
#include <string.h>

#include "../cpu.h"
#include "../game_addresses.h"
#include "../rt.h"

// ---- the script VM's accesses through an empty reference
// f_70006d7ab8 runs HAL's Basil scripts (romfs/basil). A variable opcode addresses <symbol storage> + <register>; with
// an empty script reference that is the null page, and the game closed (issue #25; the first stage's car scene). The
// access is skipped instead - a read gives 0, a write or copy does nothing (a copy out of it zeroes its destination) -
// and the log names the variable, so the empty reference can be found. The VM: x19 its context (+0x40 -> class ->
// module, whose +0x48 is the symbol table of 16-byte entries; +0x78 the script registers), x20 the script's code (the
// instruction's second word: the symbol's index in its top 16 bits). A symbol: +0x08 its name, +0x18 its type's.
#define SCRIPT_FULL_REPORTS 3  // per site and variable; later ones are counted

static uint64_t gld(uint64_t a) { return a >= GUEST_LO && a + 8 <= GUEST_HI ? LD64(a) : 0; }

// the printable string at guest address a (names: ASCII), or "?"
static const char *gstr(uint64_t a, char *out, size_t n) {
    size_t k = 0;
    if (a >= GUEST_LO && a < GUEST_HI)
        for (const unsigned char *p = (const unsigned char *)(uintptr_t)a; k + 1 < n && a + k < GUEST_HI && p[k]; k++) {
            if (p[k] < 0x20 || p[k] >= 0x7f) { k = 0; break; }
            out[k] = (char)p[k];
        }
    out[k] = 0;
    return k ? out : "?";
}

static void script_null(Cpu *c, uint64_t site, uint64_t addr, const char *what) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { uint64_t site, sym, n; } seen[64];
    static int nseen;
    static uint64_t others;
    uint64_t ctx = c->x[19], pc = c->x[20];
    uint64_t cls = gld(gld(ctx + 0x40)), module = gld(cls);
    uint64_t idx = pc >= GUEST_LO && pc + 8 <= GUEST_HI ? (LD32(pc + 4) >> 16) & 0xffff : 0;
    uint64_t table = gld(module + 0x48), sym = table ? gld(table + idx * 16) : 0;
    pthread_mutex_lock(&lock);
    uint64_t n = 0;
    for (int i = 0; i < nseen && !n; i++)
        if (seen[i].site == site && seen[i].sym == sym) n = ++seen[i].n;
    if (!n && nseen < 64) seen[nseen].site = site, seen[nseen].sym = sym, n = seen[nseen++].n = 1;
    if (!n) n = ++others;
    pthread_mutex_unlock(&lock);
    char name[96], type[96], cname[96];
    gstr(gld(sym + 0x08), name, sizeof name);
    if (n > SCRIPT_FULL_REPORTS) {
        if (!(n & (n - 1)))
            LOG("[script] %s through an empty reference: variable %s, %llu skipped so far\n", what, name, (unsigned long long)n);
        return;
    }
    LOG("[script] %s through an empty reference skipped (address %llx): variable %s (type %s) in %s, site %llx, %llu so "
        "far\n", what, (unsigned long long)addr, name, gstr(gld(sym + 0x18), type, sizeof type),
        gstr(gld(cls + 0x08), cname, sizeof cname), (unsigned long long)site, (unsigned long long)n);
    if (pc >= GUEST_LO + 32 && pc + 40 <= GUEST_HI) {
        char b[256];
        int k = 0;
        for (int i = -8; i < 10; i++)  // (the instruction in [)
            k += snprintf(b + k, sizeof b - (size_t)k, "%s%08x", i ? " " : " [", (unsigned)LD32(pc + 4 * (int64_t)i));
        LOG("[script]   code at %llx:%s\n", (unsigned long long)pc, b);
    }
    uint64_t regs = gld(ctx + 0x78);
    if (regs) {
        char b[512];
        int k = 0;
        for (int i = 0; i < 12; i++)
            k += snprintf(b + k, sizeof b - (size_t)k, " r%d=%llx", i, (unsigned long long)gld(regs + 8 * (uint64_t)i));
        LOG("[script]   registers:%s\n", b);
    }
    char b[256] = "";
    int k = 0;
    uint64_t fp = c->x[29];
    for (int i = 0; i < 12 && fp >= GUEST_LO && fp + 16 <= GUEST_HI; i++, fp = LD64(fp))
        k += snprintf(b + k, sizeof b - (size_t)k, " %llx", (unsigned long long)LD64(fp + 8));
    LOG("[script]   guest frames:%s\n", b);
}

int rt_hook(Cpu *c, uint64_t site) {
    if (site == GA(SCRIPT_VAR_READ32)) {  // ldr w8, [x11, x8]
        script_null(c, site, c->x[11] + c->x[8], "read");
        c->x[8] = 0;
        return 1;
    }
    if (site == GA(SCRIPT_VAR_READ64)) {  // ldr x10, [x10, x11]
        script_null(c, site, c->x[10] + c->x[11], "read");
        c->x[10] = 0;
        return 1;
    }
    if (site == GA(SCRIPT_VAR_WRITE32) || site == GA(SCRIPT_VAR_WRITE64)) {  // str w8 / x8, [x10, x9]
        script_null(c, site, c->x[10] + c->x[9], "write");
        return 1;
    }
    if (site == GA(SCRIPT_REF_WRITE)) {  // str x13, [x11, x12], then its write barrier: the patch skips both
        script_null(c, site, c->x[11] + c->x[12], "reference write");
        return 1;
    }
    if (site == GA(SCRIPT_VAR_COPY_OUT) || site == GA(SCRIPT_VAR_COPY_IN)) {  // memcpy(x0, x1, x2) next: the patch skips it
        uint64_t dst = c->x[0], src = c->x[1], size = c->x[2];
        script_null(c, site, src < 0x10000 ? src : dst, "copy");
        if (src < 0x10000 && dst >= GUEST_LO && size <= 0x100000 && dst + size <= GUEST_HI)
            memset((void *)(uintptr_t)dst, 0, (size_t)size);  // (what reading it would give)
        return 1;
    }
    return 0;
}
