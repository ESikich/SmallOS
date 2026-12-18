"""Generate the optional initial foreground command for this kernel build."""
import os
from pathlib import Path
import shlex
import sys


def c_string(arg):
    return '"' + ''.join(chr(b) if 32 <= b < 127 and chr(b) not in '"\\?'
                         else f'\\{b:03o}' for b in arg.encode()) + '"'


if __name__ == "__main__":
    try:
        argv = shlex.split(os.environ.get("SMALLOS_BOOT_COMMAND", ""))
        if argv and (not argv[0].startswith("/") or argv[0] == "/"):
            raise ValueError("expected an absolute executable path")
        if len(argv) > 64 or sum(len(arg.encode()) + 1 for arg in argv) > 1536:
            raise ValueError("command exceeds SmallOS process argument limits")
    except ValueError as exc:
        sys.exit(f"Invalid BOOT_COMMAND: {exc}")
    out = Path(sys.argv[1])
    values = ", ".join([*(c_string(arg) for arg in argv), "0"])
    header = f"static char* boot_argv[] = {{ {values} }};\n"
    if not out.exists() or out.read_text() != header:
        out.write_text(header)
