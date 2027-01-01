// The game's patch sites and targets for tools/patches.py and the runtime: GA_ADDR(name, value), one line each
// (runtime/game_addresses.h). The game's own.
// The script VM's interpreter (one function): its "load a field of an object" handler's load, and its return handler.
GA_ADDR(SCRIPT_VM_LOAD_FIELD, 0x70006d8b70)
GA_ADDR(SCRIPT_VM_RETURN, 0x70006d82d4)
