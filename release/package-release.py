#!/usr/bin/env python3
"""Pack the release archive of the BDSX core: the three DLLs and the notices.

usage: package-release.py <folder with the built DLLs> <output zip>

The archive is built the same way every time (fixed order, fixed file times), so the same input
gives the same SHA-256. That hash goes into BDSX_CORE_SHA256 in bdsx/installer/installerapi.ts:
the installer refuses an archive of this version with another hash.
"""
import hashlib
import sys
import zipfile
from pathlib import Path

here = Path(__file__).resolve().parent
dlls = Path(sys.argv[1])
out = Path(sys.argv[2])

members = [
    (dlls / "VCRUNTIME140_1.dll", "VCRUNTIME140_1.dll"),
    (dlls / "bdsx_core.dll", "bdsx_core.dll"),
    (dlls / "libnode.dll", "libnode.dll"),
    (here / "notices" / "bdsx-core-NOTICE.txt", "bdsx-core-NOTICE.txt"),
    (here / "notices" / "bdsx-core-LICENSE.txt", "bdsx-core-LICENSE.txt"),
    (here / "notices" / "libnode-LICENSE.txt", "libnode-LICENSE.txt"),
]

with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
    for source, name in members:
        data = source.read_bytes()
        if name.endswith(".txt"):
            # the same bytes whatever line ends the working copy has
            data = data.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
        info = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        archive.writestr(info, data, compresslevel=9)
        print(f"{len(data):>11,}  {hashlib.sha256(data).hexdigest()}  {name}")

digest = hashlib.sha256(out.read_bytes()).hexdigest()
print(f"{out.stat().st_size:>11,}  {digest}  {out.name}")
