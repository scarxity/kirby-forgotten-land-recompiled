// Hook points: instructions of the game's code that call into the runtime (tools/patches.py HOOKS). The generated
// code at a hook site runs `rt_hook(c, site)` first; what a hook does lives here, so changing it rebuilds the app,
// not the game code.
//
// rt_hook returns 0: run the site's own instruction, 1: the hook did it all, 2..: jump to the site's targets
// (HOOKS[site][1], in order).
#include <stdbool.h>
#include <string.h>

#include "../cpu.h"
#include "../game_addresses.h"
#include "../rt.h"

// ------------------------------------------------------------------ the script VM (the game's scripts, romfs basil/)
// The interpreter's registers at the field load (SCRIPT_VM_LOAD_FIELD, `ldr x10, [x10, x11]`): x19 the VM context,
// x9 its register file ([x19+0x78]), x8 the load's destination register, x11 the object, x10 the field's offset.
// [x19+0x40] is the running function, whose +0x08 is its signature ("bool IsNeedToShortenShowTime()").

static bool guest_ptr(uint64_t a) { return a >= GUEST_LO && a < GUEST_HI; }

static bool script_function_is(Cpu *c, const char *sig) {
    uint64_t fn = c->x[19] + 0x40;
    if (!guest_ptr(fn) || !guest_ptr(fn = LD64(fn)) || !guest_ptr(fn + 8)) return false;
    uint64_t name = LD64(fn + 8);
    size_t n = strlen(sig) + 1;
    return guest_ptr(name) && guest_ptr(name + n) && !memcmp((const void *)(uintptr_t)name, sig, n);
}

// Scn.Step.Info.MissionClearNotice.NoticePart.IsNeedToShortenShowTime() (basil/Scn.bin), the mission-clear notice's
// "is the scene switching?", reads _master.Manager.Extension<Scn.Step.Modules>()._sfxManager.SceneSwitchSfxCtrl. A
// notice still on screen when the stage scene ends (a mission cleared just before the stage's end: on a PC the next
// scene loads before the notice's time is up) finds the stage's modules cleaned up: _sfxManager is NULL and the load
// faults (the game crashed at the end of a stage, every time the timing matched). The scene is switching, so answer
// what the method answers during the switch: true, the notice's time is shortened.
static int script_null_field(Cpu *c) {
    if (!script_function_is(c, "bool IsNeedToShortenShowTime()")) return 0;  // (any other: the load faults as before)
    uint64_t reg = c->x[8] & 0xff;
    ST64(c->x[9] + reg * 8, 1);    // the load's destination register: true
    c->x[8] = reg << 8 | 0x10;     // the return handler's instruction word: `return <that register>`
    static bool logged;
    if (!logged) logged = true, LOG("[hook] IsNeedToShortenShowTime: the stage scene is already cleaned up, returning true\n");
    return 2;                      // SCRIPT_VM_RETURN
}

int rt_hook(Cpu *c, uint64_t site) {
    if (site == GA(SCRIPT_VM_LOAD_FIELD)) return script_null_field(c);  // (only when the load would fault: HOOK_GUARDS)
    return 0;
}
