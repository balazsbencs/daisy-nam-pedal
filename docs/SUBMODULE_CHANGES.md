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
- A2 Nano uses compact rings with a tail mirror. Full A2 keeps a linear
  prefix for ten layers with up to 35 frames of lookback. The 15-tap layer
  with dilation 13 uses a fully mirrored ring. These layouts keep the taps
  contiguous for the unrolled 15-tap kernels. Other layers retain the tail
  mirror. Each residual writes straight into the next layer's history.
- Hot inference runs in ITCM. The 100 KiB DTCM pool holds full A2 layer
  metadata, weights, scratch buffers and short histories. At 48 frames the
  three dilation-239 histories use the heap. Reset rewinds the workspace to
  the end of the persistent weights. A second simultaneous model uses heap
  storage. The linker leaves 28 KiB of DTCM for the stack.
- The eight-channel path uses packed int16 SMLAD operations. Layers with
  compatible scales can combine head contributions with SHADD16. This changes
  rounding relative to independent shifts. K6 has specialised head shifts
  of 3, 4 and 5.
- The 48-frame 1×1 kernels handle all four output pairs in one call when
  every channel uses a 13-bit output shift. The unshifted path saturates
  the delta before QADD16. The one-bit residual path adds the signed,
  halved input to the full shifted delta and saturates only the sum.
  It runs two 24-frame halves to limit ITCM use. Other residual shifts,
  mixed channel scales and shorter blocks keep their existing paths.
  Live processing and the boot profiler share the same dispatch.
- All eight K6 kernels use the same four-frame, two-output inner loop.
  The default uses single loads with fixed weight offsets. On a 480 MHz
  Daisy Seed, the 48-frame boot test took 12,438 cycles with the original
  single-load schedule and 14,598 with LDRD
  for both DTCM and heap histories. The paired schedule executed fewer
  instructions in emulation but took more cycles on the board.

Select the live K6 loop at build time with `A2_K6_SCHEDULE`. All five
schedules use the same weights and arithmetic.

| Build value | Serial label | Load order |
|---|---|---|
| `base` | `LDR` | Original single loads with a weight pointer advance between taps |
| `offset` | `offset` | Advance once after tap three, prepare the first history address during the input mix and interleave a weight load with each tap transition |
| `spread` | `spread` | Same as offset, with an independent SMLAD between the second weight and second frame loads |
| `pipe8` (default) | `pipe8` | 8-cycle/pair SMLAD schedule with zero back-to-back loads and paired `d5`/`d6`/`d1` VMOVs; also used in K15 and 1×1 kernels |
| `paired` | `LDRD` | Load two packed weights at once, also selectable with `A2_K6_PAIRED=1` |

On preset 0 with full A2 and a near-silent input, the median of four
1,000-interrupt batch p99 values was 938.9 µs for `base`, 932.9 µs for
`offset` and 932.8 µs for `spread`. All three runs reported zero overruns,
gaps and skipped blocks. `pipe8` eliminates the back-to-back weight/frame
load pair at the start of each `p` iteration across K6, K15 and 1×1, removes
the stack `xq` spill from `conv_layer_k6_c12_hshadd` via `d8`, and uses a
single jump-table epilogue dispatch in `conv_op_k15`. Retest `pipe8` on
hardware across presets and input levels.

#### Testing and timing full A2

Run `tests/test_a2_int16.sh` after applying the submodule patches. It uses
the eight-channel submodels from the two root NAM files and also checks the
diagnostic FIR against the FFT. The bundled binary models are Nano.

Use a separate build directory for each configuration. Changing make variables
alone does not force the existing objects to rebuild.

```sh
for schedule in base offset pipe8; do
    make -j3 BUILD_DIR=build/k6-$schedule AUDIO_DIAGNOSTICS=1 A2_K6_SCHEDULE=$schedule
    python3 tests/check_a2_arm.py build/k6-$schedule/NamPlatform.elf
done
```

Create the parent `build` directory first if needed. The optional ARM check
requires Python packages `unicorn` 2.x and `pyelftools`. It checks numerical
results in emulation, including K6 ring wraps, short blocks, first and last
layers, variable shifts and both merged head modes. Measure cycles on the
board with an eight-channel preset.

Each diagnostic build compares four schedules at boot. The `K6 cyc`
line reports cycles per layer in the order `LDR/offset/pipe8/LDRD`.
The `d` group uses the first DTCM history and `h` uses the first heap
history. Zero indicates an absent memory placement. Lower is better.
The benchmark runs the same four-output-pair kernel without a head update
into a private buffer. It rotates the order and reports the best of eight
warm runs per schedule. Check for `match=yes` before comparing timings.
The `live` field identifies the compiled schedule. The benchmark never
switches it automatically. Production includes only the selected schedule.
If USB misses the boot output, the diagnostic firmware repeats the cached
K6 and A2 lines on reports 2 and 3, then every ten reports. The `Boot`
prefix identifies results from startup, even after a preset change.
Compare live IRQ p99 and max on the same preset across builds
before drawing conclusions about callback headroom.

The boot A2 profile includes the unrolled residual time (`q`) and shifted
layer time (`p1`) within `l1`. The `fl` field measures head reduction,
`rg` measures history maintenance and `free` reports unused DTCM pool bytes.
A separate boot test compares the active IR on the FFT and Q15 FIR paths over
64 warm blocks of deterministic noise at half scale. Both use a one-block
delay. Live audio always uses the FFT path.

The live report includes the callback peak, the enclosing audio DMA handler
peak and elapsed timer time between reports. The handler includes libDaisy
format conversion. The 90% warning uses this longer measurement. Cumulative
`over` counts handlers that took at least one block period, `gaps` counts
intervals longer than 1.5 periods and `skipped` counts silenced backoff
blocks. A gap alone cannot establish sample loss. Percentiles use batches of
1,000 live handler measurements excluding backoff blocks.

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
