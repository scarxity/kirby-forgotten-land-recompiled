"""The game's code patches, applied by gen.py to the main module (tools/game_addresses.py selects the version's
address table first). The game's own.

PATCHES: guest address -> function(gen, addr) returning the C that replaces the instruction there.
HOOKS: guest address -> (the instruction word it must hold, (jump targets...), what it is): the generated code calls
rt_hook(c, site) there first (runtime/hle/hooks.c).

The script VM (f_70006d7ab8) reads, writes and copies a script variable at <its symbol's storage> + <a register>: a
global's storage and an offset, or storage 0 and the address of a field reached through a script reference. Through an
empty reference the address is in the null page and the game closed ("c0000005 accessing 0" at f_70006d7ab8+2e7d after
the first stage's car scene; +47a9 at a stage clear, issue #25). Each such access checks its address first; in the null
page it calls rt_hook, which logs the variable and skips the access (a read gives 0) instead.
"""
import struct

from game_addresses import ADDRESS as A

NULL_PAGE = 0x10000  # (never mapped: Windows and Linux keep the first 64 KB free; the guest window starts far above)


def _check(gen, addr, word, what):
    w = struct.unpack_from('<I', gen.nso.image, addr - gen.base)[0]
    assert w == word, f'{addr:#x}: instruction {w:#010x}, expected {word:#010x} ({what})'


def _access(word, what, ea, original, skipped=''):
    """A load or store at ea: the instruction (original, its address as ea_) unless ea is in the null page and the
    hook took it (then skipped runs)."""
    def patch(gen, addr):
        _check(gen, addr, word, what)
        return (f'{{ uint64_t ea_ = {ea}; if (__builtin_expect(ea_ < {NULL_PAGE:#x}ull, 0) && rt_hook(c, {addr:#x}ull)) '
                f'{{ {skipped} }} else {{ {original} }} }}  /* {what}: script null-reference guard */')
    return patch


def _copy(word, what, original):
    """The instruction before a struct copy (memcpy x0 <- x1, x2 bytes): then, with an end in the null page, the hook
    instead of the copy, and on to the opcode's end."""
    def patch(gen, addr):
        _check(gen, addr, word, what)
        return (f'{{ {original} if (__builtin_expect(c->x[0] < {NULL_PAGE:#x}ull || c->x[1] < {NULL_PAGE:#x}ull, 0) '
                f'&& rt_hook(c, {addr:#x}ull)) goto L_{A.SCRIPT_OP_END:x}; }}  /* {what}: script null-reference guard */')
    return patch


PATCHES = {
    A.SCRIPT_VAR_READ32: _access(0xb8686968, 'ldr w8, [x11, x8]', 'c->x[11] + c->x[8]', 'c->x[8] = LD32(ea_);'),
    A.SCRIPT_VAR_READ64: _access(0xf86b694a, 'ldr x10, [x10, x11]', 'c->x[10] + c->x[11]', 'c->x[10] = LD64(ea_);'),
    A.SCRIPT_VAR_WRITE32: _access(0xb8296948, 'str w8, [x10, x9]', 'c->x[10] + c->x[9]',
                                  'ST32(ea_, (uint32_t)c->x[8]);'),
    A.SCRIPT_VAR_WRITE64: _access(0xf8296948, 'str x8, [x10, x9]', 'c->x[10] + c->x[9]', 'ST64(ea_, c->x[8]);'),
    # a reference's store, then its write barrier (f_70006d5364): both skipped
    A.SCRIPT_REF_WRITE: _access(0xf82c696d, 'str x13, [x11, x12]', 'c->x[11] + c->x[12]', 'ST64(ea_, c->x[13]);',
                                f'goto L_{A.SCRIPT_OP_END:x};'),
    A.SCRIPT_VAR_COPY_OUT: _copy(0xf9400d22, 'ldr x2, [x9, #0x18]', 'c->x[2] = LD64(c->x[9] + 0x18ull);'),
    A.SCRIPT_VAR_COPY_IN: _copy(0xf8687941, 'ldr x1, [x10, x8, lsl #3]', 'c->x[1] = LD64(c->x[10] + (c->x[8] << 3));'),
}
HOOKS = {}
