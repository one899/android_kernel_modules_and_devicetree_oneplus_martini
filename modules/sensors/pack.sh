#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
src=$(cd -- "$(dirname -- "$0")" && pwd)
python3 - "$src" "${1:?specify martini_ssc.ko}" "${2:?specify destination zip}" <<'PY'
from pathlib import Path
from sys import argv
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

source, module, output = map(Path, argv[1:])
with ZipFile(output, "x", compression=ZIP_DEFLATED) as archive:
    for path in (source / "module.prop", source / "post-fs-data.sh", module):
        info = ZipInfo(path.name)
        info.create_system = 3
        mode = 0o755 if path.suffix == ".sh" else 0o644
        info.external_attr = (0o100000 | mode) << 16
        archive.writestr(info, path.read_bytes(), compress_type=ZIP_DEFLATED)
PY
