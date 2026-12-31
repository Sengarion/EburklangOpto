#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Holtackers
# SPDX-License-Identifier: AGPL-3.0-only
"""Convert the Simionato/Fasciani CL 1B or LA-2A hardware pickles to plain .npy files.

The pickles are untrusted. They are loaded with a restricted Unpickler that resolves exactly the three globals
inspect_pickle.py found in them; anything else raises. Run inspect_pickle.py first.

Output, per split (train/test), in data/converted/<split>/:
  x.npy   float32 (rows, N), C order
  y.npy   float32 (rows, N), C order
  z.npy   float32 (rows, settings), the settings per row (UNITS below)
  index.json  shapes, sample rate, source file size and SHA-256

Usage (from the project root):  .venv/bin/python -I tools/dataset/convert.py data/raw data/converted
For the LA-2A, use another output folder and add: la2a
"""

import hashlib
import json
import pathlib
import pickle
import sys

import numpy as np
from numpy._core import multiarray as _multiarray

ALLOWED = {
    ("numpy.core.multiarray", "_reconstruct"): _multiarray._reconstruct,
    ("numpy._core.multiarray", "_reconstruct"): _multiarray._reconstruct,
    ("numpy", "ndarray"): np.ndarray,
    ("numpy", "dtype"): np.dtype,
}
UNITS = {  # file name, columns of z
    "cl1b": ("CL1B_analog", ["threshold", "ratio", "attack", "release"]),
    "la2a": ("LA2A_analog", ["peak reduction 0...10", "0 compress / 1 limit"]),
}
SAMPLE_RATE = 48000  # stated in the DAFx-23 paper and arXiv 2408.12549


class RestrictedUnpickler(pickle.Unpickler):
    def find_class(self, module, name):
        try:
            return ALLOWED[(module, name)]
        except KeyError:
            raise pickle.UnpicklingError(f"blocked global {module}.{name}") from None


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(1 << 24):
            h.update(chunk)
    return h.hexdigest()


def convert(src, dst, columns):
    with open(src, "rb") as f:
        data = RestrictedUnpickler(f).load()
    if not isinstance(data, dict) or set(data) != {"x", "y", "z"}:
        raise ValueError(f"{src}: unexpected structure {type(data)} {list(data) if isinstance(data, dict) else ''}")
    for key, arr in data.items():
        if not isinstance(arr, np.ndarray) or arr.dtype != np.float32 or arr.ndim != 2:
            raise ValueError(f"{src}: {key} is not a 2-D float32 array")
    x, y, z = data["x"], data["y"], data["z"]
    if x.shape != y.shape or z.shape != (x.shape[0], len(columns)):
        raise ValueError(f"{src}: shapes x{x.shape} y{y.shape} z{z.shape}")

    dst.mkdir(parents=True, exist_ok=True)
    for key, arr in (("x", x), ("y", y), ("z", z)):
        np.save(dst / f"{key}.npy", np.ascontiguousarray(arr))
    index = {
        "source": src.name,
        "source_bytes": src.stat().st_size,
        "source_sha256": sha256(src),
        "sample_rate": SAMPLE_RATE,
        "rows": int(x.shape[0]),
        "samples_per_row": int(x.shape[1]),
        "seconds_per_row": x.shape[1] / SAMPLE_RATE,
        "z_columns": "settings; columns: " + ", ".join(columns),
        "z": z.tolist(),
        "finite": bool(np.isfinite(x).all() and np.isfinite(y).all()),
    }
    (dst / "index.json").write_text(json.dumps(index, indent=1))
    print(f"{src.name}: rows {index['rows']}, {index['seconds_per_row']:.1f} s/row, finite={index['finite']} -> {dst}")


def main():
    unit = sys.argv[3] if len(sys.argv) == 4 else "cl1b"
    if len(sys.argv) not in (3, 4) or unit not in UNITS:
        sys.exit(__doc__)
    name, columns = UNITS[unit]
    raw, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    for split in ("test", "train"):
        convert(raw / f"{name}_{split}.pickle", out / split, columns)


if __name__ == "__main__":
    main()
