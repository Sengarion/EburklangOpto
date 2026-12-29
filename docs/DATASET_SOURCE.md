# Where the reference dataset came from

The compressor is fitted to recordings of a real CL 1B. This is what is needed to get the same files again. Each row of a file is one
recording at one setting: the input, the hardware's output, and the normalised threshold, ratio, attack and release.

| | |
|---|---|
| Dataset | "Optical Dynamic Range Compressors (LA-2A, CL 1B)", version 1 |
| Authors | Riccardo Simionato and Stefano Fasciani |
| Page | https://www.kaggle.com/datasets/riccardosimionato/optical-dynamic-range-compressors-la-2a-cl-1b |
| DOI | 10.34740/kaggle/dsv/8968089 |
| Licence | CC BY-SA 4.0 (credited in `CREDITS.md`) |
| Papers | DAFx-23, and arXiv 2408.12549 |
| Downloaded | 2026-11-20 |
| Original files deleted here | 2026-12-24; both were still on Kaggle that day, with the same sizes |

Two of the dataset's 16 files are needed. The others are the LA-2A and renders of a software CL 1B.

| File | Bytes | SHA-256 |
|---|---|---|
| `CL1B_analog_train.pickle` | 5,575,911,526 | `d7f7bcf4adf60dad9bcf818fef9425d58a7f2a202bd793d77f78f9aae2caaaf0` |
| `CL1B_analog_test.pickle` | 2,521,846,918 | `c04668915c779f4d821b841674ea7621cc81d78cf9e5b24556fcddc391c0e8a6` |

## Getting them back

1. Download the two files from the page above into `data/raw/`.
2. Compare them with the checksums: `shasum -a 256 data/raw/*.pickle`
3. **Never open them with `pickle.load`:** a pickle can run code. Screen them with `tools/dataset/inspect_pickle.py`, then convert
   them with `tools/dataset/convert.py` into `data/converted/`, which all other tools read.
