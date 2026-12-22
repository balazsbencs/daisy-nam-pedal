# Maintained Submodule Changes

This project carries source-level adaptations to four upstream submodules. The
upstream URLs and pinned commits remain unchanged; the durable adaptations live
in `patches/submodules/` and are installed by
`tools/apply_submodule_patches.sh`.

This guide explains why the changes exist and what contributors must preserve
when updating a submodule. Each section includes a retirement condition.

## Target constraints

The firmware runs on an STM32H750 Cortex-M7 at 480 MHz. Audio arrives in
48-sample blocks at 48 kHz, leaving a 1 ms callback deadline. Models and IRs are
stored in memory-mapped QSPI flash rather than a desktop filesystem.

Embedded code therefore loads `.namb` models directly from memory without
`std::filesystem`, file streams, or desktop JSON loading. Supported A2 WaveNet
models must use the specialized implementation because the generic WaveNet does
not provide enough realtime margin on this target. `HOST_BUILD` separates
desktop-only loading from the embedded binary path.

## NeuralAmpModelerCore

Patch: `patches/submodules/NeuralAmpModelerCore.patch`

### Embedded/host separation

Affected files:

- `NAM/dsp.cpp`
- `NAM/get_dsp.h`
- `NAM/wavenet/model.cpp`

The patch removes unused desktop file headers and places filesystem overloads,
JSON configuration parsing, Slimmable support, desktop parser registration, and
thread-local prewarm state behind `HOST_BUILD`. These paths depend on desktop
facilities that firmware does not need; in particular, the bare-metal ARM runtime
does not provide the thread-local storage hook used by `thread_local`.

The typed `get_dsp(dspData&, DspLoadOptions)` API remains available because the
embedded integration constructs a DSP after the binary loader produces typed
configuration and weights. `NamEmbeddedStubs.cpp` supplies the small set of
required host-library symbols and rejects unsupported JSON loading.

During an update, verify that ARM compilation needs no filesystem, file-stream,
Slimmable JSON, or desktop parser path, while host builds retain their normal
file and JSON overloads. Retire these guards when upstream provides an equivalent
embedded boundary.

### A2 construction without JSON and Cortex-M7 acceleration

Affected files:

- `NAM/wavenet/a2_fast.cpp`
- `NAM/wavenet/a2_fast.h`

The `.namb` loader already has a typed `WaveNetConfig` (and zero-allocation binary
matcher), so converting it back to JSON would restore an embedded dependency that
the binary format removes. The patch adds `create_a2_fast_config(int channels)`
and `create_a2_fast_dsp(int channels, const float* weights, size_t weight_count, double sampleRate)`
for zero-copy weight loading from memory-mapped flash. Both three-channel A2 nano
and eight-channel A2 standard models are accepted (unless `NAM_A2_NANO_ONLY` is set).

For STM32H750 Cortex-M7 realtime performance:
- Compact circular + tail-mirror ring buffers (`NAM_A2_RING_MODE == 2`) reduce the
  history arena by ~34% versus power-of-2 sizing (~102 KB for A2 nano, ~136 KB for
  int16 A2 standard).
- Hot inference kernels run from zero-wait-state 480 MHz ITCM (`.itcmram_text`)
  and hot weights/working buffers/small-layer histories use a 64 KB DTCM pool
  (`.dtcmram_bss`).
- Full eight-channel A2 (`Channels == 8`) exceeds Cortex-M7's single-issue FP32
  FPU ceiling (562.2 MMAC/s > 480 MMAC/s at 48 kHz), so when `NAM_ENABLE_A2_INT16`
  is enabled it uses an ARMv7E-M `SMLAD` int16 SIMD engine (2 MACs/cycle =
  960 MMAC/s) with load-time per-layer range calibration, overflow-safe
  power-of-2 weight quantization, and hand-scheduled 4-frame × 2-output Thumb-2
  kernels.

During an update, verify that the direct factory creates the same optimized model
as the JSON factory, test block-size invariance (1, 7, 48), and verify both A2
nano FP32 equivalence and A2 standard int16 SNR/ESR against the generic WaveNet.
Retire these patches when upstream exposes equivalent zero-copy and Cortex-M7
DSP support.

## nam-binary-loader

Patch: `patches/submodules/nam-binary-loader.patch`

### Memory-only embedded loading

Affected files:

- `namb/get_dsp_namb.cpp`
- `namb/get_dsp_namb.h`

Firmware calls `get_dsp_namb(const uint8_t*, size_t)` on a memory-mapped QSPI
blob. The patch guards the filesystem-path overload and its headers with
`HOST_BUILD`, leaving the buffer overload in both builds. Verify both build
configurations during updates. Retire the guards when upstream separates these
APIs equivalently.

### Strict A2 recognition and zero-copy loading

Affected files: `namb/get_dsp_namb.cpp`, `namb/namb_format.h`

With `NAM_ENABLE_A2_FAST`, `get_dsp_namb` first runs a zero-allocation binary
matcher (`try_match_a2_wavenet_binary`) on the WaveNet model block, validating
the complete A2 signature: dimensions, three/eight channel count, bottleneck,
head, groups, 1x1 layers, kernels, dilations, LeakyReLU slopes, gating, and
inactive FiLM blocks (`active == false`, ignoring serialized `shift`). On match
it constructs the DSP directly via `create_a2_fast_dsp` from the memory-mapped
`const float*` weights pointer without heap-allocating `WaveNetConfig` vectors or
copying weights (up to 48 KB for A2 standard) into a temporary `std::vector<float>`.
Any signature mismatch falls back to the generic WaveNet parser.

`namb_format.h` replaces the bit-by-bit CRC32 loop with a 16-entry nibble table
(~4x faster verification on load), and header validation accounts for `nam2namb`'s
0–3 byte alignment padding between `model_block_size` and `weights_offset`.

During updates, verify known A2 nano/standard `.namb` models select the fast path,
existing `data/*.namb` files with padded `model_block_size` load cleanly, and a
signature mismatch falls back to generic WaveNet. Retire when upstream binary
loading gains equivalent zero-copy strict dispatch.

### Host model-type diagnostic

Affected file: `tools/loadmodel.cpp`

The host tool prints `typeid(*model).name()` as a quick check of fast-path
selection. The name is implementation-defined and is not a stable interface.
Retire this output when a stable diagnostic or dedicated automated coverage
replaces it.

## DaisySP

Patch: `patches/submodules/DaisySP.patch`

Affected file: `Source/Filters/fir.h`

`fir.h` uses `DSY_MIN`; the patch directly includes `Utility/dsp.h`, which
defines it. This makes the header self-contained instead of relying on a
transitive include.

The change originated when the IR stage directly used `daisysp::FIR`. The current
realtime IR path uses this repository's partitioned FFT convolver instead. When
updating DaisySP, check whether upstream fixed the include and whether any current
code still includes `fir.h` directly. Remove this patch if neither the current
firmware nor planned code requires it.

## libDaisy

Patch: `patches/submodules/libDaisy.patch`

Affected files:

- `core/STM32H750IB_qspi.lds`
- `core/startup_stm32h750xx.c`

1. The QSPI linker script kept only `.ARM.extab` but discarded the
   compiler-generated `.ARM.extab.*` variants, dropping exception-unwinding
   tables for QSPI-resident code. The patch widens the glob to `.ARM.extab*`.
2. Adds `.itcmram_text` (placed in `ITCMRAM` with a 32-byte null-pointer guard
   at `0x00000000`, loaded from `QSPIFLASH`), discards unreachable
   `.ARM.exidx.itcmram_text*` / `.ARM.extab.itcmram_text*` unwind entries (whose
   `R_ARM_PREL31` offsets cannot span `0x900xxxxx -> 0x00000020`), and copies
   `_siitcm_text -> _sitcm_text.._eitcm_text` in `Reset_Handler()` with
   `dsb`/`isb` barriers so hot NAM DSP code executes at 480 MHz with zero wait
   states instead of fetching over QSPI.

Retire when upstream's QSPI linker script and startup provide equivalent `.ARM.extab*`
retention and `.itcmram_text` relocation.

## Updating a patched submodule

For each adaptation:

1. Determine whether upstream already provides the required behavior.
2. Reapply only behavior that remains necessary; do not preserve old lines
   mechanically during conflict resolution.
3. Regenerate the relevant artifact under `patches/submodules/`.
4. Run `tests/test_apply_submodule_patches.sh`.
5. Run `make -C tests run` and the relevant ARM build.
6. For A2 changes, verify fast dispatch, generic fallback, and hardware timing
   against the 1 ms callback budget.

When retiring a patch, remove its installer mapping, artifact, and maintenance
instructions in the same change.
