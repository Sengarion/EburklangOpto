# Where the reference dataset came from

The compressor is fitted to recordings of a real CL 1B, and Fix/2A's release to recordings of a real LA-2A. This is what is needed to
get the same files again. Each row of a file is one recording at one setting: the input, the hardware's output, and the settings
(CL 1B: normalised threshold, ratio, attack and release; LA-2A: Peak Reduction, and Compress or Limit).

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

Four of the dataset's 16 files are needed, the last two only for Fix/2A. The others are renders of software.

| File | Bytes | SHA-256 |
|---|---|---|
| `CL1B_analog_train.pickle` | 5,575,911,526 | `d7f7bcf4adf60dad9bcf818fef9425d58a7f2a202bd793d77f78f9aae2caaaf0` |
| `CL1B_analog_test.pickle` | 2,521,846,918 | `c04668915c779f4d821b841674ea7621cc81d78cf9e5b24556fcddc391c0e8a6` |
| `LA2A_analog_train.pickle` | 1,135,833,859 | `ee3507b0fcef0c8383015b898692abfe2c36252c9497b21b23772041326e2abe` |
| `LA2A_analog_test.pickle` | 513,709,587 | `72c1be99a7cbdb677272cbc242f44e90ad4c145d400e3074158515a6aa83a19f` |

## Getting them back

1. Download the files from the page above into `data/raw/`.
2. Compare them with the checksums: `shasum -a 256 data/raw/*.pickle`
3. **Never open them with `pickle.load`:** a pickle can run code. Screen them with `tools/dataset/inspect_pickle.py`, then convert
   them with `tools/dataset/convert.py` into `data/converted/`, which all other tools read.
   For the LA-2A, use another output folder and add `la2a` at the end; `eburklangopto-fit <that folder> opto2a frozen tools/fit/opto2a_frozen.txt` reads it
   ([VALIDATION.md](VALIDATION.md)).
