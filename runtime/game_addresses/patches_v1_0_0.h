// The game's patch sites and targets for tools/patches.py and the runtime: GA_ADDR(name, value), one line each
// (runtime/game_addresses.h). The game's own.
// The script VM (f_70006d7ab8, HAL's Basil scripts: romfs/basil) addresses a variable as its symbol's storage plus a
// register. Its reads, writes and copies of a variable, guarded against an empty script reference (the null page);
// SCRIPT_OP_END is where those opcodes end (runtime/hle/hooks.c)
GA_ADDR(SCRIPT_VAR_READ32, 0x70006d8b30)
GA_ADDR(SCRIPT_VAR_READ64, 0x70006d8b70)
GA_ADDR(SCRIPT_VAR_COPY_OUT, 0x70006d8bb8)
GA_ADDR(SCRIPT_VAR_WRITE32, 0x70006d8c3c)
GA_ADDR(SCRIPT_VAR_WRITE64, 0x70006d8c7c)
GA_ADDR(SCRIPT_REF_WRITE, 0x70006d8cc4)
GA_ADDR(SCRIPT_VAR_COPY_IN, 0x70006d8d1c)
GA_ADDR(SCRIPT_OP_END, 0x70006d8d24)
