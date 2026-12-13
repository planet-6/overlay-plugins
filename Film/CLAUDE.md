# P6 Overlay Film — grain, glow, halation, light trails (macOS FFGL effect)

Arena name **P6 Overlay Film**, ID **`P6FM`** (never change it: compositions store
the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing off disk
except its shaders; works on a clip, layer, group or composition.

## What it does

An analogue film look, each part optional (0 switches it off and skips its
passes). Per frame, in film order — light scatters in the emulsion first, the
grain is what records it:

```
cur    = box4x4( input * highlight )                     // half res, one pass with the next two
trail  = max( cur, trail * Keep )                        // half-res float buffer, Keep from FilmMath
pyr0   = cur + trail's still-bright excess               // pyramid level 0
base   = max( input, max( trail - cur, 0 ) )             // a still picture is unchanged, exactly
pyr    = sum_k s^k * blur_k( pyr0 )                      // dual-filter pyramid, last up step in the output pass
glow   = pyr.rgb  / sum s_glow^k                * Glow
halo   = max( pyr.a / sum s_halo^k - highlight(base), 0 ) * tint * Halation
colour = screen( base, glow + halo )                     // alpha raised by the light too
colour += grain * sigma * midtone( luma )                // zero mean, 24 patterns a second
out    = mix( input, colour, Mix )
```

This is the TouchDesigner recipe (noise + Bloom TOP-style downsample chain +
Feedback TOP) and the Dehancer/Resolve split of the look into grain, bloom and
halation, done in 1 + (levels-1) + (levels-2) + 1 passes (13 at 1920×1080
and 1536×1024 with 7 levels, 11 at 2048×768 with 6; it was 15 / 13), all but
the output at half resolution or less.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Grain | 0 – 100 % | 30 | std dev 0.12 × % in mid-tones; 0 at pure black and white |
| 1 | Grain Size | 1 – 4 px | 1.5 | clump size; same strength at every size |
| 2 | Grain Color | 0 – 100 % | 15 | 0 = monochrome grain, 100 = independent per channel |
| 3 | Threshold | 0 – 1 (luma) | 0.65 | what counts as highlight for Glow, Halation and Trails (soft knee ±0.1) |
| 4 | Glow | 0 – 100 % | 30 | bloom amount, screened |
| 5 | Glow Size | 0 – 100 % | 50 | pyramid spread 0.5 … 1.25 per level |
| 6 | Halation | 0 – 100 % | 40 | red-orange fringe around highlights |
| 7 | Halation Size | 0 – 100 % | 35 | same mapping as Glow Size, own value |
| 8 | Halation Hue | 0 – 100 % | 35 | 0 deep red … 100 orange |
| 9 | Trails (unit) | 0 – 4 | 0.15 | time for a highlight's afterimage to fall to 1 %; 0 = off; label follows Unit |
| 10 | Unit | Frames / Seconds / Beats | Seconds | Beats = Arena's BPM via `SetBeatInfo` |
| 11 | Mix | 0 – 100 % | 100 | |

Ranged params use `AddRangedParam` and speak **real units** (see the Advanced
Output plugins' root CLAUDE.md for the bug that rule came from). Grain Size is
a `FF_TYPE_STANDARD` slider, never an integer stepper.

## Decisions and traps

- **Grain is tied to the clock at 24 Hz, not to frames** (`GrainSeed`). Film
  grain is one pattern per exposed frame; a new pattern every 60 fps frame is
  video fizz, not film. Tested: 30 fps and 144 fps land on the same pattern at
  the same instant. That is why there is **no grain rate parameter** — and so
  only Trails needs the Unit.
- **Grain is zero-mean and mid-tone weighted**: `clamp( l(1-l)·5, 0, 1 )`, the
  usual film-grain response, clipped flat over the mid-tones. Pure black and
  pure white get none at all, deliberately: an LED wall's black must not
  fizz, and blown highlights stay clean as on a print. Mean shift measured
  < 0.003 on mid grey at 100 %.
- **Grain strength does not change with Grain Size.** Value noise interpolated
  between lattice points has a lower variance between the points; the shader
  divides by the interpolation's own standard deviation. At size 1 each pixel
  is exactly a lattice point (per-pixel grain, neighbour correlation ~0).
- **Grain Color is mixed variance-preserving**: mono and per-channel noise are
  mixed and divided by `sqrt( (1-c)² + c² )`, so the slider changes colour,
  not strength.
- **One pyramid carries both glow (rgb) and halation (a)**: the halation
  source is luma × mask², so it starts later than the glow (only hot
  sources), and the `up` pass has a per-channel `Spread`, so the two sizes are
  independent at no extra pass.
- **The pyramid is normalised** by `1 / sum s^k` on the CPU: Glow Size spreads
  the light rather than also turning it up. Size maps to s = 0.5 … 1.25; s > 1
  is allowed (coarse levels dominate = haze). An earlier 0.3 … 0.95 mapping
  made the glow hug edges at 1080p (seven levels, fine ones dominating) —
  judged on the 1080p snapshot, not the 320×180 one.
- **The level count follows the picture** (half resolution down to an 8 px
  short side, at most 7 levels), so the glow is a fraction of the frame and
  looks alike at 720p and 4K.
- **Halation sits around a highlight, not on it**: the blurred halation
  channel minus the same signal at this pixel. A big unclipped 0.9 patch gets
  a warm rim and an untinted middle (tested). Screen adds most where the
  picture is dark — the "added under" look; real halation shows against dark
  backgrounds.
- **Glow and halation are screened, not added**: they cannot push a pixel past
  white, and they raise alpha where they spill past a transparent edge (a logo
  on transparency gets its glow). Colour never exceeds alpha (tested).
- **Trails store only highlights, at half resolution**, and the output
  lightens with `max( trail - current, 0 )`, where `current` is this frame's
  highlights computed in the same pass at the same resolution; since round 2
  that difference is stored (the `afterimage` texture) instead of `current`.
  A still picture is therefore untouched *exactly* (the trail is `current`
  there and the difference 0),
  and the half resolution can never show as a blurred copy of the picture's
  own highlights — only the afterimage itself is softened, by the 4×4 box,
  which on a motion trail reads as motion blur. Until the optimisation pass
  the trail was full resolution and `max( input, trail )`; that full-res
  RGBA16F read-modify-write was the single largest cost (see Performance).
  Lighten, not add: an earlier draft added the excess and a faded trail piled
  up on a bright background, visibly longer than before.
- **A fading trail stops glowing before it stops showing**: its glow is gated
  by the *premultiplied* luma of the trail. Gated on the straight colour, the
  trail's alpha fades with its colour, the division cancels the fade, and the
  whole afterimage glowed at full strength to the end (caught on the
  moving-square snapshot).
- **The trail buffer is RGBA16F.** In 8 bits `x * 0.97` rounds back to `x`
  near the bottom and the afterimage never reaches black.
- **Trails switched on again start clean** (cleared on the off→on edge), as
  after a gap > 0.5 s or a resize. A single frame step is capped at 0.25 s.
- **Every tap is clamped to the picture** (Difference's edge-clamp trap). The
  test harness fills the padding of its hardware texture with **white**, so a
  leak glows at the edge and fails a check.
- **With every effect at 0 the output is bit-exact the input**; Mix 0 too.
  Each stage is skipped outright rather than multiplied by zero: no offscreen
  pass runs unless Trails or Glow/Halation is on, the pyramid only for
  Glow/Halation, the grain branch only for Grain. **Mix 0 runs only the output
  pass** as a passthrough and counts as Trails off (they restart clean).
- Our passes render into our own FBO with blending off. **One
  `OffscreenPasses` scope per frame** saves the host's draw/read FBO,
  viewport and blend once and restores them after the last offscreen pass;
  Difference's per-pass `OffscreenTarget` did four state queries and bound the
  host FBO back between every pair of our passes (15 times a frame here). One
  FBO, re-attached per pass: an FBO per target texture was tried and measured
  no faster.
- **Uniform locations are looked up once at InitGL**, sampler units set once.
  `FFGLShader::Set( name, … )` calls `glGetUniformLocation` on every call —
  about 30 string lookups a frame here.
- **No mutex**: every setter writes a scalar, `ProcessOpenGL` copies them once
  at the top, and only the render thread (re)allocates buffers.
- Defaults raise the look picture's mean brightness by ~2.3 % (glow is added
  light); the black block stays black.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_film.cpp` against the real
`FilmPlugin` and its real shaders in an offscreen CGL 4.1 context: a host FBO
bound, a 320×180 picture in a padded 512×256 texture (white padding), time
driven by hand through `SetClockForTests`. 194 checks: FilmMath (units, BPM,
decay, grain seed, pyramid sizes and normalisation, tint), defaults and
labels, setter clamping and never-fail, bit-exact passthrough and Mix 0, grain
mean/strength/size/colour/time, glow only above Threshold, halation warm and
around-not-on, transparency, padding never leaks, trail decay at 60/30 fps,
Beats, Frames, gap/off-on/resize resets, host state, GL errors, the BPM log
(captured through `FFGLLog::SetLogCallback`: with Unit = Beats and no
`SetBeatInfo`, one "Film: WARNING Unit is Beats but the host has sent no BPM"
after 120 frames; the first `SetBeatInfo` logged once as "Film: bpm N from the
host (used as N)"). Then a 1080p snapshot and glow/halation profile, and the
performance section below. `test_film --perf` runs only the performance
section (to compare two builds side by side under the same GPU load); it
still checks that the plugin ran and prints output checksums (below).

## Performance

Wall time (2026-12-13), ms per frame on the M3 Pro, submission included: a
fresh instance per setting, 4 rotating moving 8-bit inputs, blocks of 12
frames back to back with a glFinish after each block, median of 20 blocks
after 4 warm-up blocks, median of 5 rounds alternating the builds in separate
processes. VRAM is Metal's `currentAllocatedSize` after 30 frames minus
before. **GL_TIME_ELAPSED timer queries mis-measure on this GPU** (Apple's GL
on Metal: they moved with changes that wall time did not see), so the
suite's own per-frame and per-stage query times (`TestPerformance`,
`-DFILM_PASS_TIMING`; the Release bundle has no queries, no `glFinish`, no
`glReadPixels`) are only a coarse guard; benches must use wall time with
glFinish blocks. The older GL_TIME_ELAPSED tables and per-stage figures were
removed from this file because they do not reproduce. Maximum = Grain,
Grain Size, Grain Color, Glow, Glow Size, Halation, Halation Size at their
maximum and Trails 4 s.

| ms per frame | 1920×1080 | 2048×768 | 3840×2160 |
|---|---|---|---|
| Mix 0 (= a plain copy pass) | 0.16 | 0.13 | 0.53 |
| all off | 0.16 | 0.13 | 0.53 |
| **defaults** | **0.65** | **0.50** | **2.31** |
| everything at maximum | 0.65 | 0.50 | 2.31 |
| trails only | 0.40 | 0.29 | 1.29 |
| glow only | 0.48 | 0.38 | 1.65 |
| halation only | 0.47 | 0.37 | 1.65 |
| grain only | 0.23 | 0.19 | 0.81 |

VRAM per instance: 19.2 MB at 1080p, 14.2 at 2048×768, 75.2 at 4K with Glow
or Halation on; 17.1 / 12.8 / 68.0 MB with both off (trails only, grain only,
all off, Mix 0), because the pyramid textures are never drawn into then.

The suite's own budget checks (< 2 ms for defaults and maximum, < 0.5 ms all
off and at Mix 0) gate on the 20th percentile of non-zero frames, not the
median: on a shared GPU the median failed the suite for reasons not in Film,
and Apple's GL sometimes reports 0 ns for a frame. Upper bounds alone would
pass with nothing rendered, so each resolution also checks the lower side:
every `ProcessOpenGL` succeeded, defaults and maximum have measured (non-zero)
GPU time, their output read back after the timed frames differs from the
input, and Mix 0 is the input bit for bit. Each profile prints its output
checksum (FNV-1a of the read-back frame; time is the test clock, so it is
deterministic) and one line per resolution combines them: two builds compared
with `--perf` did the same work when those lines match.

What changed in the optimisation pass, and what it bought:

- **Mix 0 runs only the output pass** (a passthrough), as if every effect
  were 0. Before, Mix 0 paid for everything and threw it away.
- **The trail went from a full-resolution pass to half resolution, merged
  with the pyramid prefilter into one MRT pass** (`film_highlights.frag`:
  trail, this frame's highlights, pyramid level 0). The full-res RGBA16F
  read-modify-write of the trail was the single largest cost; the
  prefilter's second full-res read of the trail went with it.
- **The last upsample step moved into the output pass** (level 0 + Spread ×
  tent( level 1 ) sampled there), one half-res pass less.
- Host-only costs: uniform locations cached at InitGL, sampler units set
  once, one offscreen scope per frame instead of per pass.

**4K pass (2026-12-13)**, checked in wall time against the build before it
(19be531). Every render target got its own FBO, attached at allocation (the
highlights pass one per set of outputs: Trails + bloom, Trails only, bloom
only), and `OffscreenPasses::Target` **cleared each target first**, meant to
spare the tile GPU loading the old contents. Wall time showed **no effect**
(1.000 ± 0.5 % in every setting; the claimed gains were timer-query
artefacts), and attaching every texture at allocation made the pyramid
textures resident even with Glow and Halation off: trails only / Mix 0 rose
from 17.1 to 19.2 MB at 1080p and from 68.0 to 75.2 MB at 4K. Both were
**removed** on 2026-12-13: Film is back to one FBO whose attachments
`Target` changes per pass, without clears; VRAM is back to 17.1 / 68.0 MB,
the time unchanged, the output byte-identical to HEAD (179c062; in-memory FNV
hash over every output frame of parameter sequences in 10-frame segments,
including Trails on/off, Mix 0 -> 70 and back to the defaults, at 1920×1080
and 1283×721). Storing `trail - current` instead of `current` was not kept in
this pass (0.002 % of channels changed by 1/255); round 2 measured it again
and kept it, below.

Already optimal, left alone: grain (a branch on a uniform, ~0.07 ms at
1080p when on, nothing when off; grain only minus all off above); no per-frame allocation (buffers are
(re)made only on a size change); no CPU-GPU sync anywhere on the render path;
every sub-effect at 0 already skipped its passes (now Mix 0 too).

Deliberately **not** optimised:

- **The pyramid's level count** (7 at 1080p, down to 15×9). Capping it at 6
  saves two tiny passes but removes the widest haze level, which at Glow Size
  100 carries a third of the glow. That is a look change, not an optimisation.
- **Box mip-maps (`glGenerateMipmap`) instead of the dual-filter down chain**:
  one call instead of six passes, but a 2×2 box pyramid shimmers when a small
  highlight moves (the reason dual-filter / CoD-style kernels exist). A
  moving show is exactly where that would show.
- **Summing the levels in the output pass without the up chain**: bilinear or
  B-spline taps per level leave creases in a wide glow that the compounding
  tent chain does not.
- **The trail's RGBA16F format.** R11G11B10F would halve its traffic, but
  with a 6-bit mantissa `x * Keep` stalls for long trails at high frame rates
  (Keep > 0.992 at 144 fps, 4 s) — the exact 8-bit bug the float buffer
  exists to avoid.

Under GPU contention from other processes (Arena, Ableton and other test
runs were open during the measurements) the many small pyramid passes
inflate far more than one big pass does; in Arena itself, Film's passes run
in Arena's own command stream between its other layers, so that
cross-process effect should not apply to a show machine running Arena alone.

Snapshots in `build/tests/`: `00_input`, `01_defaults`, `02`/`03` grain,
`04_glow_only`, `05_halation_only`, `06_trail_faded`,
`07_defaults_trails_moving`, `08_strong`, `10_defaults_1080p`,
`11_defaults_1080p_crop` (1:1 crop around the white disc — judge grain and
halation there, not on the 320×180 ones).

**Round 2 (2026-12-13)** (wall time, HEAD before round 2 = e79cc7d vs now,
ms per frame):

| | 1080p HEAD | 1080p now | 4K HEAD | 4K now |
|---|---|---|---|---|
| trails only | 0.42 | 0.40 | 1.44 | 1.29 |
| defaults | 0.66 | 0.65 | 2.37 | 2.31 |
| everything at maximum | 0.67 | 0.65 | 2.38 | 2.31 |
| glow only, halation only, grain only, all off | | same | | same |

- **The highlights pass stores `max( trail - current, 0 )`** (output 1, the
  `afterimage` texture, same size and format as the `current` texture it
  replaces) and the output pass reads that one half-res texture instead of
  the trail and `current`: trails only -5 % at 1080p, -12 % at 4K, defaults
  -2.5 % at both. VRAM unchanged. The subtraction now happens in float32 before
  rounding to half instead of after: measured against HEAD over 30-40 moving
  frames at 1080p and 4K, at most 1/255 on 0.001-0.003 % of channels
  (defaults, maximum, trails only, Mix 50); every other setting identical.
- **Tried and dropped: clearing the host's target before the output pass**
  (viewport-limited, only when provably lossless). A `GL_TIME_ELAPSED` A/B
  suggested a gain on Mix 0 / bypass paths, but wall time with no timer query
  (clear toggled every other frame in one process, glFinish, 1000+ frames per
  case) did not improve on any path at 1080p or 4K: the timer query, not the
  GPU, was what the clear changed.

## Overlap with Arena

Checked in Arena's own binary (`strings` on `Arena.app/Contents/MacOS/Arena`,
the effect registry) and Resolume's 7.2 release notes:

- **Bloom** (since 7.2, built on Pixel Blur): Threshold / Knee / Iterations /
  Amount, luma smoothstep, additive. Real overlap with Film's **Glow** —
  Film's glow is screened, normalised so Size does not change brightness, and
  shares one pyramid with the halation.
- **Trails** (registry ID A111): an afterimage effect; its parameters were
  not inspected, but nothing in the registry suggests a highlight-only mode.
  Film's trails keep only highlights, so a still picture is untouched.
- **Noisy** (A185) and **Static** (MSTF): noise effects; not inspected in
  detail, and neither is described as luminance-weighted film grain.
- **No halation** anywhere in Arena, and no single film-look effect. Halation
  is the part Film adds that Arena cannot do.
