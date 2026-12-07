#!/usr/bin/env python3
"""Generate build/proxy.c and build/dll.def from src/windows/proxy/proxylist.txt.

Upstream generates these from xmake lua plugins (src/windows/build_tools/*.lua).
We build with plain gcc, so this script replicates proxygen.lua (including the
NULL-slot guard on the exported thunks):

    proxy.c.in  <- PROXY_DEFS / PROXY_ADDS / PROXY_FUNCS
    dll.def.in  <- EXPORT_FUNCS

Usage:  python tools/gen_proxy.py [root]
"""

import sys
from pathlib import Path

TEMPLATE_DIR = "src/windows/build_tools"
PROXY_LIST = "src/windows/proxy/proxylist.txt"
OUT_DIR = "build"


def render(template: str, subs: dict) -> str:
    out = template
    for key, value in subs.items():
        out = out.replace("${" + key + "}", value)
    return out


def main() -> int:
    root = Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    names = []
    for line in (root / PROXY_LIST).read_text(encoding="utf-8").splitlines():
        name = line.strip()
        if name:
            names.append(name)

    if not names:
        print("proxylist is empty", file=sys.stderr)
        return 1

    proxy_defs = "".join("static FARPROC __%s__;\r\n" % n for n in names)
    proxy_adds = "".join(
        '__%s__ = GetProcAddress((HMODULE)dll, "%s");\r\n' % (n, n) for n in names
    )
    # A name the running OS does not export must not jump through a NULL slot: newer
    # Windows builds added winhttp proxy-manager entry points (WinHttpCreateProxyManager
    # & co) that wininet resolves by name from this DLL, and the older systems we still
    # run on do not have them. Those thunks report ERROR_CALL_NOT_IMPLEMENTED instead of
    # faulting. The forwarding path stays a tail jump, so the incoming argument
    # registers are untouched.
    proxy_funcs = "".join(
        "void *exp_%s() { if (!__%s__) { SetLastError(ERROR_CALL_NOT_IMPLEMENTED); "
        "return 0; } return __%s__(); }\r\n" % (n, n, n)
        for n in names
    )
    export_funcs = "".join("%s = exp_%s\r\n" % (n, n) for n in names)

    proxy_c = render(
        (root / TEMPLATE_DIR / "proxy.c.in").read_text(encoding="utf-8"),
        {"PROXY_DEFS": proxy_defs, "PROXY_ADDS": proxy_adds, "PROXY_FUNCS": proxy_funcs},
    )
    dll_def = render(
        (root / TEMPLATE_DIR / "dll.def.in").read_text(encoding="utf-8"),
        {"EXPORT_FUNCS": export_funcs},
    )

    out = root / OUT_DIR
    out.mkdir(exist_ok=True)
    # Keep CRLF: the generated C is committed and built by gcc on Windows.
    (out / "proxy.c").write_text(proxy_c.replace("\n", "\r\n"), encoding="utf-8", newline="")
    (out / "dll.def").write_text(dll_def.replace("\n", "\r\n"), encoding="utf-8", newline="")
    print("generated %s (%d exports)" % (out / "proxy.c", len(names)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
