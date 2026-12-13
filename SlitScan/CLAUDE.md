# P6 Overlay Slit — every part of the picture from a different moment (macOS FFGL effect)

Arena name **P6 Overlay Slit**, ID **`P6SS`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

The classic slit-scan / time displacement. Every frame the input is copied
into a GPU history; then every output pixel shows the clip as it was some time
ago, and that time depends on where the pixel is:

```
f   = Map( pixel )                    // 0 = live, 1 = the full Delay
f   = Steps( Curve( Reverse( f ) ) )
age = AgeTable[ f ]                   // fractional, in captured frames
out = mix( frame[ floor(age) ], frame[ floor(age) + 1 ], fract(age) )
```

The cross-fade between the two neighbouring frames is what keeps the ramp
smooth: without it 60 frames over 1080 rows is 60 hard bands. It is
TouchDesigner's Texture 3D TOP + Time Machine TOP and After Effects' Time
Displacement in one pass, with the map built in instead of a second input.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Delay (unit) | 0 – 16 | 1 | the age at f = 1; label follows Unit: `Delay (frames/seconds/beats)` |
| 1 | Unit | Frames / Seconds / Beats | Seconds | Delayer's order; Beats = Arena's BPM via `SetBeatInfo` |
| 2 | Map | Rows / Columns / Radius / Angle / Luma | Rows | see below |
| 3 | Reverse | on / off | off | f → 1 − f |
| 4 | Curve | −1 – 1 | 0 | f^(4^−Curve): + pushes the picture toward the full delay, − keeps it near live |
| 5 | Steps | 0 – 32 | 0 | < 2 = smooth; N = N flat time bands (first live, last the full Delay) |
| 6 | Center X | 0 – 100 % | 50 | Radius / Angle only, from the left |
| 7 | Center Y | 0 – 100 % | 50 | Radius / Angle only, **from the top** (composition convention) |
| 8 | Quality | 10 – 100 % | 75 | resolution the history is stored at |
| 9 | Mix | 0 – 100 % | 100 | 0 = the input, bit for bit |

Maps (all 0 → 1):

- **Rows** — top row live, bottom row `Delay` old. The first and last pixel
  rows hit 0 and 1 exactly (`(y − 0.5) / (H − 1)` on pixel centres).
- **Columns** — left live, right `Delay` old.
- **Radius** — the centre live, the **farthest corner** `Delay` old, measured
  in pixels (a circle stays a circle on 16:9) and normalised per centre, so
  the whole picture always spans the whole delay.
- **Angle** — 0 straight up, growing clockwise on screen. There is a seam
  straight up from the centre where 1 meets 0; that is the map, not a bug.
- **Luma** — the live pixel's own luma (Rec. 709, on the premultiplied colour):
  black live, white `Delay` old. Transparent reads as black, so as live.

Ranged params use `AddRangedParam` and speak **real units** in both directions
(the Advanced Output plugins' root CLAUDE.md for the bug that rule came from).
Steps is a count but an `FF_TYPE_STANDARD` slider, stored raw and rounded where
used (Arena draws `FF_TYPE_INTEGER` as an un-draggable stepper). No
`SetParamGroup`. Setters clamp, map NaN to the minimum and never return
`FF_FAIL`, also for unknown indices and `SetTextParameter` (logged).

## What was copied from Delayer, and what changed

From `~/Documents/resolume_sequance_plugins/Delayer/` (an independent copy,
on purpose — nothing is shared): the chunked `GL_TEXTURE_2D_ARRAY` history and
its `History` slot bookkeeping (ring when full, new slots used before anything
is recycled, `Migrate`), the separate-samplers `Ring0..Ring9` + constant-index
`if` chain (GLSL 4.10 forbids a per-pixel index into a sampler array), the
1×1 dummy array on unused units, Quality = storage resolution, `CreateChunk`
logging and surviving `GL_OUT_OF_MEMORY`, the 0.25 s Quality debounce and
blit-migration (no flush on a Quality drag), the budget clamp log line,
`FpsEstimator` (sizes the history only), time-stamped captures so Seconds and
Beats are looked up by capture time, not by an assumed frame rate,
`SanitizeBpm`, "age 0 is the live input at full resolution", and the
recursive `stateMutex` in `ProcessOpenGL`, every setter and `DeInitGL`.
Dropped: slices, sequences, ScreenSetup/Sequence parsers, StatusWriter,
tinyxml2.

Changed, each for a reason:

- **Per-pixel age, two tables instead of `SliceData`.** Delayer gives each
  slice one whole age. Here every pixel has its own *fractional* age, read
  through two 1-row float textures: the **age table** (`kAgeTableSize` = 1024
  samples of fraction → age, interpolated linearly in the shader) and the
  **slot table**, indexed by **cycle position** (`History::CycleOrder`: the
  order the slots are written in, which `Push` never changes), so a whole age
  becomes `RingHead − age` (mod capacity) in the shader. That table changes
  only when the history's structure does (chunk added, flush, Quality
  migration) and is uploaded only then; the per-frame part is one int
  uniform. The age table is re-uploaded only when its values differ from what
  the GPU holds (Frames with a full history: never; Seconds/Beats: most
  frames, 4 KB). `kMaxHistoryFrames` = 4096 is the slot table's width and so
  caps the history. Both are read with `texelFetch` and mixed by hand — no
  reliance on 32-bit float filtering.
  Seconds/Beats interpolate between real capture times
  (`History::FractionalAgeForTime`), so the delay doesn't jitter with fps.
- **Budget 1 GiB, not 2.** These overlay effects are meant to be stacked;
  1 GiB at 1080p / Quality 75 still holds ~3.8 s at 60 fps. Quality is the
  knob; there is no VRAM param (Delayer's reasoning).
- **First chunk = what is needed.** Delayer's 4, 8, 16 … doubling put the
  default 1 s (68 frames) on 124 layers — 82 % waste, ~550 MB instead of 303.
  Now chunk 0 is exactly `FramesNeeded`, and each later chunk is at least
  everything allocated so far and at least `8 << chunkCount`, so raising Delay
  one frame at a time still reaches 4096 layers within ten chunks on a
  2048-layer GPU (unit-tested).
- **Warm-up vs. capped are different.** History not full yet (just added,
  just reset, Delay just raised): the deep end **holds the oldest frame** —
  a freeze that starts moving, never black. History full but shorter than the
  Delay (budget cap, failed allocation): the ramp is **compressed** onto what
  is held, so it stays a smooth ramp with a shorter delay instead of growing a
  flat one-frame band at the deep end; the cap is logged. With the normal
  10 % headroom a full history always covers the Delay and this is a no-op.
- **Gap reset 0.5 s, not Delayer's Auto Reset minutes** (Difference's rule).
  A slit-scan cross-fades by capture time: after the layer was off for a few
  seconds, frames from before the pause would be blended into rows that
  should be a fraction of a second old, and a re-triggered clip would show
  the previous one on its delayed rows. So a gap > 0.5 s (or a clock going
  backwards) flushes the history; a 0.3 s hitch does not. No parameter.
- **Input size change flushes; Quality change migrates.** A new input size is
  a different picture (often a different aspect) and stretching it into the
  new one for up to `Delay` looks like a bug. Quality keeps the frames
  (Delayer's blit migration, debounced), because flushing on every Quality
  drag would restart the effect. Unlike Delayer, the migration is sized for
  the **current** Delay (frames older than it are never shown), so a Quality
  change is when VRAM taken by an earlier, longer Delay comes back; at Delay 0
  it keeps what is held.
- **Storage follows the input texture's `Width × Height`**, not
  `currentViewport` (Difference's convention): that is the picture sampled.

## Traps

- **Padded input.** The input is read through `MaxUV`, clamped to half a texel
  inside the picture. The harness pads it with **magenta** and checks no
  magenta pixel ever reaches the output.
- **Orientation.** The history layers keep the input's own orientation and are
  sampled with the same uv as the input; only the *map* uses y-from-top. The
  harness proves it: G is a top-to-bottom ramp and B a left-to-right ramp in
  every frame, and both come back unchanged through every delayed pixel.
- **Blend state.** The host may leave blending on. Captures disable it (or a
  new frame would blend into a recycled layer) and restore it; host FBO and
  viewport come back via `OffscreenLayerTarget` (Difference's
  `OffscreenTarget`, for a texture layer). The harness runs every frame with
  blending on and checks FBO, viewport and blend afterwards.
- **Lowering Delay frees nothing** (Delayer's rule — animating Delay is free
  after its peak). Capture keeps running at Delay 0 and Mix 0 if storage
  exists, on purpose: skipping it would leave a stale history that shows
  frames from minutes ago the moment Delay or Mix is animated back up. Only
  the output pass early-outs (a plain copy) at Delay 0 / Mix 0.
- **Disk shaders**: `shaders/` is read only in `InitGL`; remove and re-add the
  effect after a shader edit.
- **A failed history allocation is logged once, with the real depth.**
  `CreateChunk` logs the GL error; the caller then logs what is left
  (`LogAllocationFailure`): "stays at N frame(s) of the M needed" (the ramp is
  compressed onto them), or, at **0 frames, that the effect is INACTIVE and the
  output is the input unchanged** (tested bit for bit). The `allocationFailed`
  latch stops a retry every frame; a Quality or input size change retries.
  A Quality change retries only after the value has settled for
  `kResizeSettleSeconds` (0.25 s), also at 0 frames where there is nothing to
  migrate, so a dragged or LFO-driven Quality makes at most one attempt (and
  one log line) per settled value, not one per frame. At 0 frames a retry
  also waits for a **growing gap after the last failure** (1 s, doubling to
  60 s; `NoteAllocationResult`), cleared by a successful allocation or an
  input size change (`FreeStorage`), so a stepped or pausing Quality LFO on a
  GPU out of VRAM makes 7 attempts in the first two minutes and then one
  failing `glTexImage3D` (two log lines) a minute at most, not one per step
  forever. The INACTIVE line says how long the next
  retry waits. With chunks held a settled Quality change is not gated (it
  must reallocate to change the resolution), but a full failure there drops to
  0 frames and from then on the gap applies. The check is one comparison in
  the already-failed path; nothing on the normal per-frame path.
  This path will rarely fire on macOS: the driver commits texture memory
  lazily, so `glTexImage3D` usually succeeds and an overcommit shows up later
  as paging, not as `GL_OUT_OF_MEMORY`. **The 1 GiB per-instance budget
  (`kVramBudgetBytes`) is the real guard**; the test forces the failure with
  the `failChunkAllocationsForTests` hook.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_slitscan.cpp` (UBSan) against the real
`SlitScanPlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound with blending on, a 160×90 picture in a padded 256×128 texture, time
driven by hand through `SetClockForTests`. **The input encodes its frame
number** (R = 2n), so the output's R is exactly linear in the fractional age
each pixel shows, and every scenario scores **every pixel** against
`RawFraction` → `ShapeFraction` → Delay. **275 checks, 0 failures.**

Covered: every uniform location cached at InitGL is valid (not -1); a forced
chunk allocation failure (`failChunkAllocationsForTests`): at 0 frames the
latch is set, `HistoryCapacity() == 0`, the output equals the input bit for
bit and "INACTIVE" is logged exactly once; 60 frames of a moving Quality add
no attempt, a settled value exactly one; a Quality change then allocates
again; a failure with 13 frames held logs "stays at 13 frame(s)"; a Quality
change with chunks held whose reallocation fails (`ReplaceStorage`) leaves
capacity 0, the latch set, one more "INACTIVE" and the input bit for bit;
the retry gap: a settled Quality right after the second failure waits the
2 s out; 130 s of a stepped Quality LFO (40 / 70 %, new value every 0.5 s)
with every allocation failing makes 7 to 8 attempts instead of ~260, spaced
at least 1, 2, 4 ... 60 s and at most 1 s more, each with exactly one GL error
line and one "INACTIVE"; an input size change retries at once and restarts
the gap at 1 s; a success clears it (the next failure, in `ReplaceStorage`,
is again followed by a 1 s gap); SlitMath (units, BPM, map formulas, Curve/Steps, ring, migration,
chunk growth incl. one-frame-at-a-time, budget, age table with warm-up and
compression, gap rule, fps); defaults; clamping; Delay 0 bit-exact and
allocates nothing; Frames 12 Rows (top 0.00, bottom 12.00, no row-to-row jump
> 0.51 frame); warm-up holds frame 0; first frame after a flush = the input;
Reverse; Columns; Radius and Angle around an off-centre point; Luma; Curve;
Steps 4; Seconds at 60 and 30 fps; Beats at 150, 75 and NaN BPM; Mix 0 / 50;
gap flush vs. 0.3 s hitch; Quality 75 (120×68 history); Quality change
migrated after the debounce with frames kept; input resize flushes; no
padding sampled; a Quality change trims a history grown by an earlier,
longer Delay; a full Frames history uploads no table for 20 frames; the
cycle-order property over growth, clears and migrations; host state; a
scoring **control** (the reversed frame scored
as forward fails on 13 760 of 14 400 pixels); a thread hammering setters
(Quality/Unit/Delay/Map, ~2.8 M calls) during 400 rendered frames.

PNG snapshots in `build/tests/` (`snap_0_input` … `snap_8_rows_curve`, 480×270,
a sweeping bar, a turning hand and a bouncing ball after 1.5 s at Delay 1 s),
plus `check_steps4.png` from the numeric Steps check. After the
optimisation pass all ten were compared with the pre-optimisation build's:
bit-identical.

## Performance (M3 Pro; the user's sizes 1920×1080, 2048×768, 1536×1024, and 4K)

Wall time, no timer queries (2026-12-13 bench): a fresh instance per
setting, 4 rotating moving 8-bit inputs (smooth gradient bands with a bright
disc), blocks of 12 frames back to back with `glFinish` after each block,
median of 20 blocks after 4 warm-up blocks, median of 5 rounds alternating
builds in separate processes. ms per frame including submission. A plain
copy pass is 0.16 ms at 1080p, 0.13 at 2048×768, 0.53 at 4K. VRAM = Metal
`currentAllocatedSize` after 30 frames minus before (the history is
allocated up front for the current Delay and Quality).
`GL_TIME_ELAPSED` timer queries mis-measure on this GPU (Apple GL on Metal),
so benches must use wall time with `glFinish` blocks. `tools/test_slitscan
perf` (built by `run_tests.sh`; `test_slitscan perf WxH ...` takes any size)
still prints `GL_TIME_ELAPSED` figures: read them as a sanity check that the
path ran, not as a measurement. The earlier timer-query tables (before /
after, per pass) were removed. The per-pass timers (`SLITSCAN_PASS_TIMING`)
are defined only by `run_tests.sh`; the CMake bundle has no query,
`glFinish` or read-back in it (check with `nm -u`).

| ms per frame (VRAM) | 1920×1080 | 2048×768 | 3840×2160 |
|---|---|---|---|
| **default** (1 s, Q 75, Rows) | **0.35** (318 MB) | **0.28** (230 MB) | **1.20** (1042 MB, capped) |
| Q 100, 4 s, Angle | 0.40 (1028 MB, capped) | 0.33 (1020 MB) | 1.38 (1020 MB) |
| Q 100, 4 s, Luma | 0.53 (1028 MB) | 0.46 (1020 MB) | 1.55 (1020 MB) |
| Radius, Q 50 | 0.33 (144 MB) | 0.27 (103 MB) | 1.11 (542 MB) |
| Mix 0 (capture + one-fetch output) | 0.25 | 0.19 | 0.91 |

Mix 0 costs more than a plain copy because the capture into the history
keeps running (see Traps). CPU time in `ProcessOpenGL` is ~0.05 ms
(~0.03 at Mix 0). The capture render pass is small next to the output pass;
its timer-query estimate was removed. Luma here is measured on the bench's
smooth moving picture; on per-pixel noise it is several times dearer (see
below), a case this bench does not measure.

**The output pass is the cost**, and it is bandwidth: per pixel one live fetch,
two age-table and two slot-table texel fetches, and two history fetches (one
when the cross-fade weight is 0). Its worst case is **Luma on per-pixel
noise**, where neighbouring pixels read different layers out of 129–170 and
the texture cache misses; real footage is spatially coherent and lands near
the geometric maps. Delay 16 s at Quality 100 caps at 129 frames / 1020 MB at
1080p and logs it.

What was done in the optimisation pass, and why:

- **Uniform locations cached** in `InitGL`; samplers and `AgeTableSize` set
  once there (program state). Before: `FFGLShader::Set` did a
  `glGetUniformLocation` for ~27 names a frame.
- **Slot table uploaded only on a structural change** (cycle-position
  indexing, see "Per-pixel age" above) and the **age table only when its
  values change**. The harness proves a full Frames history uploads nothing
  for 20 frames, and a property test holds the cycle arithmetic against
  `AtAge` over growth, clears and migrations.
- **Delay 0 / Mix 0 early-out**: the output is drawn with the capture shader
  (one fetch); capture itself keeps running (see Traps).
- **Fewer binds**: only units that held a real chunk are unbound after the
  pass (the dummy stays), and the early-out binds no history at all. The units
  are still rebound every frame — the host owns them between calls.
- **VRAM given back on a Quality change**: the migration is sized for the
  current Delay, not for everything held (see `ReplaceStorage`).

Deliberately not done: a blit instead of the capture draw (the capture is
already in the noise; a blit needs the host's texture attached to our FBO
every frame for nothing measurable); skipping the capture at Delay 0 / Mix 0
(a stale history would show minutes-old frames when animated back up);
double-buffered table textures (the uploads are 0–4 KB, and
CPU time in `ProcessOpenGL` is ~0.05 ms, so there is no stall to remove);
removing the `glGetIntegerv` / `glIsEnabled` calls that save the host's
viewport, blend and FBO (they are what restores the host's state); a cheaper
Luma path (its cost is the content's incoherence, not the code).

**4K pass (2026-12-13), output bit-identical** (22 scenario outputs at
1920×1080 and 3840×2160, incl. two Quality migrations, and all 10 test
snapshots compared byte for byte with the previous build). The output pass
no longer reads the live input up front: it is fetched only for Luma, for
Mix < 100 % or with no history, and otherwise just in the age-0 pixels
(`textureLod`, non-uniform flow; level 0 is what `texture()` read).
`mix( live, c, 1.0 )` is exactly `c`. Wall time, 19be531 -> HEAD:
3840×2160 default 1.34 → 1.20 ms, Q 100 Angle 1.56 → 1.38, Radius Q 50
1.23 → 1.11, Luma unchanged (1.55 both: it reads the live input anyway);
1920×1080 default 0.385 → 0.35, 2048×768 0.305 → 0.28.

At 4K the 1 GiB budget is what shapes the history: Quality 75 stores
2880×1620 (18.7 MB a frame), so the default 1 s at 60 fps (68 frames
needed) is capped at 57 frames, ~0.95 s, compressed onto them; Quality 100
holds 32 frames (~0.5 s); Quality 50 holds the full 68 (538 MB). Delay 16 s
at 60 fps would need 1058 frames: 19.7 GB at Quality 75, 35 GB at 100.
A Quality change allocates the new chunks before the old ones are freed
(`ReplaceStorage` blits frame by frame), so the transient peak is old + new,
up to ~2 GiB per instance at 4K. Tried 2026-12-13 and dropped: freeing old
chunks that hold no kept frame before allocating, and each old chunk right
after its last blit (with `glFlush`, and with `glFinish`). Output identical,
but the 4K process peak did not move (2.46 → 2.39 GB when a whole chunk was
older than the new Delay, 3.11 → 3.13 GB otherwise): Apple's driver returns
the memory later, not when the texture is deleted.

## Overlap with Arena

Checked against the installed Arena (strings in the binary, `plugins/wire/`,
the default presets) and resolume.com:

- **Delay RGB** (built in, "Delay per color channel") — delays whole frames
  per channel; no spatial map.
- **Trails** (built in, "ghosting trails from the movement") and the
  **Feedback** source — feedback, not a frame history.
- **Freeze** ("Freezes part of image"), **Slide** ("Moves and wraps the
  content over the X and Y axis"), **Shift RGB**, **Shift Glitch** — spatial,
  no time.
- **Slice Delay** (Wire, Arena 7.12) — delays per *slice*, closer to the
  Advanced Output Delayer than to this.
- **SlitScanner** (Resolume's free "9 new effects" pack, needs 7.18.2+) —
  "samples a single slit of content and repeats it toward the end of the
  screen": the feedback smear look, not per-row time displacement, no map.
- **Wire** Buffer / Ring Buffer nodes (7.11) can be used to build a delay by
  hand ("they eat VRAM for breakfast").

So no built-in true slit-scan / time displacement with a map; SlitScanner is
the nearest look and is worth comparing side by side.

## Excluded on purpose

- A second-input time map (Time Machine style): an FFGL effect has one input.
  Luma covers "the clip picks the time"; a mixer version would be a new plugin.
- A frame-interpolation off switch: Steps is the deliberate banding look.
- A VRAM param, a BPM param, freeing memory when Delay drops — Delayer's
  reasons.

## Build / install / test

```sh
cmake -S . -B build
cmake --build build --target install_dev   # Release; symlinks into ~/Documents/Resolume/Extra Effects
tools/run_tests.sh
```
