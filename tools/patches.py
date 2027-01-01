"""The game's code patches, applied by gen.py to the main module (tools/game_addresses.py selects the version's
address table first). The game's own.

PATCHES: guest address -> function(gen, addr) returning the C that replaces the instruction there.
HOOKS: guest address -> (the instruction word it must hold, (jump targets...), what it is): the generated code calls
rt_hook(c, site) there first (runtime/hle/hooks.c).
HOOK_GUARDS: hook site -> a C condition: rt_hook is called only when it holds (a hook on a hot instruction costs one
compare instead of a call into the runtime).
"""
from game_addresses import ADDRESS as A

PATCHES = {}
HOOKS = {
    # the script VM's field load `ldr x10, [x10, x11]` (x11: the object, x10: the field's offset): a NULL object in a
    # script the runtime knows to be harmless returns from the script function instead (runtime/hle/hooks.c)
    A.SCRIPT_VM_LOAD_FIELD: (0xf86b694a, (A.SCRIPT_VM_RETURN,), 'script VM field load'),
}
HOOK_GUARDS = {
    A.SCRIPT_VM_LOAD_FIELD: 'c->x[10] + c->x[11] < 0x1000ull',  # (the load would fault: the null page)
}
