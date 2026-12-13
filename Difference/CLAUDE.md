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

**Measuring.** `tools/run_tests.sh` ends with a GL_TIME_ELAPSED bench. The
time is printed, not checked, but the bench fails the suite if `InitGL` or any
`ProcessOpenGL` fails, or if the output (of a still gradient) equals the input
at Mix 100 or differs from it at Mix 0, so it cannot pass with nothing
rendered. **GL_TIME_ELAPSED timer queries mis-measure on this GPU** (Apple's GL
on Metal: they moved with changes that wall time did not see, e.g. a clear),
so the suite's printed times are only a coarse guard; benches must use wall
time with glFinish blocks. The figures below are wall time (2026-12-13): a
fresh instance per setting, 4 rotating moving 8-bit inputs, blocks of 12
frames back to back with a glFinish after each block, median of 20 blocks
after 4 warm-up blocks, median of 5 rounds alternating the builds in separate
processes; ms per frame on the M3 Pro, submission included. VRAM is Metal's
`currentAllocatedSize` after 30 frames minus before. Older GL_TIME_ELAPSED
figures were removed from this file because they do not reproduce.

| ms per frame | 1920×1080 | 2048×768 | 3840×2160 |
|---|---|---|---|
| Mix 0 (one copy pass, the floor) | 0.16 | 0.13 | 0.53 |
| defaults (Clip, Softness 1) | 0.56 | 0.44 | 2.11 |
| Softness 0 | 0.45 | 0.35 | 1.68 |
| Softness 8 | 0.56 | 0.44 | 2.12 |
| Decay 0 | 0.52 | 0.40 | 1.94 |
| Output Mask | 0.56 | 0.44 | 2.11 |
| Output Difference (colour trail) | 0.77 | 0.60 | 2.94 |

The default is ~3.6× a copy pass at 1080p, ~4× at 4K. VRAM per instance:
Clip/Mask 24 MB at 1080p, 18 MB at 2048×768, 96 MB at 4K (R16F trail pair +
RGBA8 previous pair); Output Difference 48 / 36 / 191 MB (RGBA16F trail).

**4K pass (2026-12-13)**, output byte-identical. Wall time against the build
before it (A = 19be531):

- **Mix 0 draws with the copy shader** instead of `mix( input, ..., 0 )`,
  which still read the whole RGBA16F trail: 1080p 0.29 -> 0.16 ms, 4K 1.04 ->
  0.53 (= one copy pass).
- **Decay 0 skips the trail read** (`trail * 0` is 0): 1080p 0.77 -> 0.65,
  4K 2.95 -> 2.46.
- The trail pass got one FBO per ping-pong target (attached at allocation)
  and a **glClear before drawing**, meant to spare the tile GPU loading the old
  contents. Wall time showed no effect (1.000 ± 0.5 % against A; the claimed
  gain was a timer-query artefact), so the **clear was removed** again on
  2026-12-13 (byte-identical, same wall time). The two `trailFbo` stay: the
  round-2 trail-format switch uses them to detect a failed allocation.

**Round 2 (2026-12-13)** (wall time, HEAD before round 2 = e79cc7d vs now,
ms per frame):

| | 1080p HEAD | 1080p now | 4K HEAD | 4K now |
|---|---|---|---|---|
| Clip / Mask defaults | 0.77 | 0.56 | 2.94 | 2.11 |
| Softness 0 | 0.73 | 0.45 | 2.80 | 1.68 |
| Decay 0 | 0.65 | 0.52 | 2.46 | 1.94 |
| Output Difference | 0.77 | 0.77 (same) | 2.94 | 2.94 (same) |

- **Single-channel trail for Clip and Mask** (Decisions above): the trail
  pass moves 16 instead of 28 bytes a pixel and the output pass reads 2
  instead of 8 of trail. VRAM in Clip/Mask 47.8 -> 23.9 MB at 1080p,
  191.3 -> 95.6 MB at 4K. Proven bit-identical against HEAD at 1080p and 4K
  over 60 moving frames of 28 Clip/Mask settings (Decay 0 / 0.05 / 0.5 / 2 /
  8 s, 3 frames, 1 beat, a Decay sweep, Mix 100 / 50 / 1 / 0 / 0 -> 100,
  extreme Threshold / Gain / Softness), plus Difference output and every
  switch into Clip/Mask: every output byte equal (compared in memory).
- **Tried and dropped: clearing the host's target before the output pass**
  (viewport-limited, only when provably lossless). A `GL_TIME_ELAPSED` A/B
  suggested a gain on Mix 0 / bypass paths, but wall time with no timer query
  (clear toggled every other frame in one process, glFinish, 1000+ frames per
  case) did not improve on any path at 1080p or 4K: the timer query, not the
  GPU, was what the clear changed.

The removal of the trail-pass clear (above) was checked the same way: an
in-memory FNV hash over every output frame of parameter sequences in 10-frame
segments (including Output switches, Decay 0, Mix 0 -> 100), at 1920×1080 and
1283×721, is identical to HEAD (179c062).

**Not optimised, deliberately:** the trail at full resolution. Half resolution
would halve the trail pass but soften the motion mask's edges, which is the
whole picture in Mask/Difference output. Softness is not free: Softness 0
(no disc average) is ~20 % cheaper than the default 1, while 8 costs the same
as 1 (wall time above).
