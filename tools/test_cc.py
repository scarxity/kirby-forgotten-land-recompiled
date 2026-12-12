"""Compiler selection shared by the standalone, game-free C regressions."""
from pathlib import Path
import os
import shlex


def c_compiler():
    """Honor CC (including wrappers/flags), otherwise use clang from PATH."""
    value = os.environ.get('CC', 'clang')
    if Path(value).is_file():
        return [value]
    command = shlex.split(value, posix=os.name != 'nt')
    if os.name == 'nt':
        # Windows shlex keeps quotes and backslashes; subprocess quotes argv.
        command = [arg[1:-1] if len(arg) >= 2 and arg[0] == arg[-1] == '"' else arg
                   for arg in command]
    if not command:
        raise ValueError('CC must name a C compiler')
    return command
