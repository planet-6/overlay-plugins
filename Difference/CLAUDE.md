# P6 Overlay Diff — only what moves shows (macOS FFGL effect)

Arena name **P6 Overlay Diff**, ID **`P6DF`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

Each frame is compared with the previous one. Per pixel and channel:

```
motion = clamp( ( |now - previous| - Threshold ) * Gain, 0, 1 )
trail  = max( motion, trail * Keep )        // Keep from DiffMath, per frame
```

`Output` shows the clip where it moved (Clip), the coloured trail
(Difference) or a white mask (Mask); `Mix` blends with the input. This is the
TouchDesigner recipe — Cache/Feedback TOP difference with a max-blend
feedback loop and Level-style decay — done in one shader pass.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Threshold | 0 – 0.5 | 0.04 | below this the change is noise |
| 1 | Gain | 1 – 10 | 3 | |
| 2 | Softness | 0 – 8 px | 1 | 9-tap blur of the difference *before* the threshold |
| 3 | Decay (unit) | 0 – 8 | 0.5 | time to fall to 1 %; 0 = no trail; label follows Unit |
| 4 | Unit | Frames / Seconds / Beats | Seconds | Delayer's order; Beats = Arena's BPM via `SetBeatInfo` |
| 5 | Output | Clip / Difference / Mask | Clip | |
| 6 | Mix | 0 – 100 % | 100 | |

Ranged params use `AddRangedParam` and speak **real units** (see the Advanced
Output plugins' root CLAUDE.md for the bug that rule came from).

## Decisions and traps

- **Decay is "time to 1 %"**, computed on the CPU as `0.01 ^ (dt / decay)` per
  frame, so the trail is the same length in time at any frame rate (tested at
  24/30/60/144). Frames ignore `dt`.
- **The trail buffer is half float.** In 8 bits `x * 0.97` rounds back to `x`
  near the bottom and the trail never reaches black.
- **Only the trail the Output needs is allocated** (2026-12-13): Difference
  output keeps the colour trail (RGBA16F); Clip and Mask use only its strongest
  channel, so they keep just that (R16F, a quarter of the bytes; the shader is
  `difference_accum.frag` compiled with `SINGLE_CHANNEL`). Bit-identical:
  max, multiplying by Keep >= 0 and rounding to half are all monotonic, so
  `max_c half( max( m_c, t_c * Keep ) ) = half( max( max_c m_c, max_c t_c * Keep ) )`.
  The R16F texture is swizzled to read as ( r, r, r, 1 ), so the output shader
  is unchanged. **Switching Output** reallocates the trail pair once (CPU
  ~0.6 ms at 1080p, ~1.3-2.8 ms at 4K on that one frame) and carries the trail
  over in the first trail pass, which still reads the old texture:
  Difference -> Clip/Mask takes max( r, g, b ) and is exactly what HEAD shows
  from then on; Clip/Mask -> Difference continues the existing trail as grey
  of the same intensity (HEAD showed it in colour). New movement after the
  switch is coloured as before; the grey part fades over Decay and the picture
  is bit-identical to HEAD again once it has (measured: 0.6 s after a switch
  at Decay 0.5 s; never darker than HEAD, each channel is >= HEAD's).
  If the new pair gets no memory (its FBO is incomplete), the old format and
  trail stay (Difference then shows the single-channel trail as grey, Clip/Mask
  read the colour trail exactly), one "WARNING could not allocate the ...
  trail" is logged, and it is retried only when Output or the size changes.
- **Sample coordinates are clamped to the picture** in `difference_accum.frag`.
  Arena's input is a padded hardware texture: a Softness tap past the edge read
  the padding there while our own previous-frame buffer clamped to its last
  row, so every edge of the frame "moved" forever. The offscreen test caught
  it; a full-texture test input would not have.
- **A gap > 0.5 s resets** (layer stopped, column switched): the stale previous
  frame would otherwise flash the whole picture as movement. A resize resets
  too. A single frame step is capped at 0.25 s.
- **Clip keeps the input's alpha**: still parts become opaque black, not
  transparent, as asked ("mirni deli zbledijo v črno").
- Our passes render into our own FBO with blending off; `OffscreenTarget`
  restores the host FBO (`ScopedFBOBinding RB_REVERT`), viewport and blend
  state before the output pass. The test checks the host FBO and viewport
  after every frame.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_difference.cpp` against the real
`DifferencePlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound, a 160×90 picture in a padded 256×128 texture, time driven by hand
through `SetClockForTests`. 119 checks: DiffMath, a still frame is black, a moved
square lights, decay at 0.25/0.5 s, 30 fps = 60 fps in time, Beats at 60 BPM,
Threshold, Softness kills a one-pixel speck but keeps a moving square, the
Difference colours, only the needed trail is held (R16F for Clip/Mask,
RGBA16F for Difference, nothing retired after a switch) and a Mask ->
Difference -> Mask switch continues the trail (grey, then its strongest
channel), a switch whose allocation fails keeps the old trail (grey, not
garbage) with one warning and no per-frame retry, Mix 0 is bit-exact, the gap reset, host state; the BPM log
(captured through `FFGLLog::SetLogCallback`): with Unit = Beats and no
`SetBeatInfo` a warning once after 120 frames that the 120 BPM fallback is in
use, and the first `SetBeatInfo` logged once with the value used. PNG
snapshots go to `build/tests/`.

**Logging:** besides the InitGL / first-render lines, each instance logs once
"Difference: bpm N from the host (used as N)" when Arena's beat info first
arrives, or once "WARNING Unit is Beats but the host has sent no BPM after 120
frames" if Beats runs on the SDK's 120 BPM default. A "WARNING trail
framebuffer incomplete" line after a (re)allocation means the trail pass
cannot render on this GPU. Nothing is logged per frame.

## Overlap with Arena

None found. Arena's **Difference** is a *blend mode* between two layers, not a
comparison with the previous frame; its feedback-style effects keep
everything rather than only what moved.

## Performance

Two passes per frame (since the 2026-12-02 review; it was three):

1. **Trail pass** into our own FBO, with two outputs (MRT): the new trail
   (R16F for Clip/Mask, RGBA16F for Difference) and this frame kept as next
   frame's "previous" (RGBA8). Both are
   ping-ponged, so nothing is read and written at once. The separate copy pass
   this replaced was a whole extra full-frame read and write.
2. **Output pass** into the host's FBO.

Also from the review: uniform locations are cached at `InitGL` (the SDK's
`Set( name )` calls `glGetUniformLocation` on every call), and **Mix 0 skips
the trail pass entirely** — only the output pass runs, as a copy, and the
history is marked stale so the trail restarts clean when Mix comes back.

`tools/run_tests.sh` ends with a GL_TIME_ELAPSED bench. The time is printed,
not checked, but the bench fails the suite if `InitGL` or any `ProcessOpenGL`
fails, or if the output (of a still gradient) equals the input at Mix 100 or
differs from it at Mix 0 — so it cannot pass with nothing rendered. Measured with Arena
open on the same GPU, so absolute numbers move ±30 % between runs; the ratio
to the one-pass Mix 0 baseline is the stable figure:

| 1920×1080 | GPU ms |
|---|---|
| Mix 0 (one copy pass — the floor) | ~0.48 |
| defaults (Softness 1) | ~1.15 (≈ 2.4× the floor) |
| Softness 0 / 8 | within noise of the default |

**4K pass (2026-12-13), output byte-identical** (A/B: HEAD and new build alternated in separate processes, 16 moving 4K/1080p frames, every output frame of 8 settings compared byte for byte: identical.)

- The trail pass has one FBO per ping-pong target (attached at allocation)
  and **clears it before drawing**: the pass overwrites every pixel, and the
  clear tells the tile GPU not to load 12 bytes a pixel of old contents.
  1080p defaults 0.81 -> 0.67 ms; 4K ~3.0 -> ~2.9 ms. The isolated-frame CPU
  time rises ~0.04 ms (the driver's clear setup after a glFinish); back to
  back it is unchanged.
- **Mix 0 draws with the copy shader** instead of `mix( input, ..., 0 )`,
  which still read the whole RGBA16F trail: 1080p 0.34 -> 0.21, 4K 1.1-1.4 ->
  0.6 ms (= one copy pass).
- **Decay 0 skips the trail read** (`trail * 0` is 0): 1080p 0.81 -> 0.55.

4K defaults is now ~5x a copy pass: 28 bytes a pixel in the trail pass, 16 in
the output pass, the floor for a full-resolution float trail plus an 8-bit
previous frame. VRAM 47 MB at 1080p, 190 MB at 4K (2x RGBA16F + 2x RGBA8); since round 2
only with Output = Difference (Clip/Mask: 24 / 95 MB, see below).

**Round 2 (2026-12-13)** (A/B against HEAD, alternated 5 rounds at 1080p and
6 at 4K; GPU ms, medians):

| | 1080p HEAD | 1080p now | 4K HEAD | 4K now |
|---|---|---|---|---|
| Clip / Mask defaults | 0.68 | 0.47 | 2.87 | 1.99 |
| Decay 0 | 0.57 | 0.43 | 2.42 | 1.85 |
| Output Difference | 0.67 | 0.68 (same) | 2.89 | 2.94 (same) |

- **Single-channel trail for Clip and Mask** (Decisions above): the trail
  pass moves 16 instead of 28 bytes a pixel and the output pass reads 2
  instead of 8 of trail. VRAM in Clip/Mask 47.5 -> 23.7 MB at 1080p,
  189.8 -> 94.9 MB at 4K. Proven bit-identical against HEAD at 1080p and 4K
  over 60 moving frames of 28 Clip/Mask settings (Decay 0 / 0.05 / 0.5 / 2 /
  8 s, 3 frames, 1 beat, a Decay sweep, Mix 100 / 50 / 1 / 0 / 0 -> 100,
  extreme Threshold / Gain / Softness), plus Difference output and every
  switch into Clip/Mask: every output byte equal (compared in memory).
- **Tried and dropped: clearing the host's target before the output pass**
  (viewport-limited, only when provably lossless). A `GL_TIME_ELAPSED` A/B
  showed ~0.12-0.14 ms less on Mix 0 / bypass paths, but wall time with no
  timer query (clear toggled every other frame in one process, glFinish,
  1000+ frames per case) did not improve on any path at 1080p or 4K
  (isolated frames within +-0.01 ms; back-to-back Mix 0 frames 0.01 ms
  slower at 4K): the timer query, not the GPU, was what the clear changed.

**Not optimised, deliberately:** the trail at full resolution. Half resolution
would halve the trail pass but soften the motion mask's edges, which is the
whole picture in Mask/Difference output. Softness taps cost nothing measurable
(the pass is bandwidth-bound, not ALU-bound).
