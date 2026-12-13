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

Measured by `TestPerformance` at the user's composition sizes: the median of
200 frames of GL_TIME_ELAPSED around `ProcessOpenGL`, then a second 200 with
one GL_TIME_ELAPSED query per stage (they cannot nest; GL_TIMESTAMP via
`glQueryCounter` reads back 0 on this Mac). The stage queries exist only with
`-DFILM_PASS_TIMING`, which `run_tests.sh` sets and the CMake bundle does
not — the Release bundle has no queries, no `glFinish`, no `glReadPixels`
(checked with `nm -u`). Per-stage numbers on Apple's tile GPU are
approximate (work is attributed per encoder); the totals are what to trust.
The GPU is shared (Arena, other test runs), so old and new builds were run
interleaved, six rounds each, and the table takes each one's best median.

Medians of GL_TIME_ELAPSED around `ProcessOpenGL`, ms, M3 Pro. "Before
(quiet)" is one run of the old build while the GPU was idle; the next two
columns are the best median of six interleaved rounds of the old and the new
build while Arena and Ableton were also running.

| Size | Setting | Before (quiet) | Before (shared GPU) | After (shared GPU) |
|---|---|---|---|---|
| 1920×1080 | all off | 0.09 | 0.10 | 0.10 |
| 1920×1080 | defaults | 1.19 | 1.37 | **0.78** |
| 1920×1080 | everything at maximum | 1.17 | 1.38 | **0.81** |
| 1920×1080 | maximum, Mix 0 | 1.18 | 1.36 | **0.11** |
| 1920×1080 | trails only | 0.60 | 0.69 | **0.44** |
| 1920×1080 | glow only | 0.55 | 0.65 | 0.68 |
| 1920×1080 | grain only | 0.17 | 0.17 | 0.21 |
| 2048×768 | all off | 0.10 | 0.11 | 0.11 |
| 2048×768 | defaults | 0.89 | 1.04 | **0.66** |
| 2048×768 | everything at maximum | 0.89 | 1.08 | **0.90** |
| 2048×768 | maximum, Mix 0 | 0.95 | 1.04 | **0.16** |
| 2048×768 | trails only | 0.49 | 0.55 | **0.34** |
| 2048×768 | glow only | 0.43 | 0.52 | 0.48 |
| 1536×1024 | defaults | 0.91 | 1.08 | **0.65** |
| 1536×1024 | maximum, Mix 0 | 0.89 | 1.14 | **0.11** |

Per stage, after, 1920×1080 defaults (best round): highlights pass ~0.11,
down chain ~0.05, up chain ~0.08, output ~0.33 ms; 2048×768: ~0.18 / ~0.22 /
~0.11 / ~0.30. Glow-only and grain-only did not move (the pyramid passes are
the same; the differences in those rows are inside the run-to-run noise).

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

**4K pass (2026-12-13), output byte-identical** (A/B: HEAD and new build alternated in separate processes, 16 moving 4K/1080p frames, every output frame of 8 settings compared byte for byte: identical.)
Every render target has its own FBO, attached at allocation (the highlights
pass has one per set of outputs it writes: Trails + bloom, Trails only, bloom
only, so no attachment is ever masked off by `glDrawBuffers` and loaded or
stored for nothing; that last split measured within noise), and `OffscreenPasses::Target` **clears the
target first**: each pass overwrites every texel, and the clear spares the tile
GPU loading the old contents (48 bytes a half-res pixel in the highlights
pass). 1080p defaults 0.75 -> 0.65 ms; 4K (lowest p10 of 7 rounds on a busy
GPU) defaults 2.36 -> 2.19, trails only 1.45 -> 1.27, glow only 1.73 -> 1.52.
Storing `trail - current` instead of `current` was not kept in this pass
(0.002 % of channels changed by 1/255); round 2 measured it again and kept it,
below.

Already optimal, left alone: grain (a branch on a uniform, ~0.07 ms at
1080p when on, nothing when off); no per-frame allocation (buffers are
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

**Round 2 (2026-12-13)** (A/B against HEAD, alternated 5 rounds at 1080p
and 6 at 4K; GPU ms, medians):

| | 1080p HEAD | 1080p now | 4K HEAD | 4K now |
|---|---|---|---|---|
| trails only | 0.32 | 0.29 | 1.31 | 1.17 |
| defaults | 0.65 | 0.64 | 2.23 | 2.17 |
| glow only, grain only, all off | | same | | same |

- **The highlights pass stores `max( trail - current, 0 )`** (output 1, the
  `afterimage` texture, same size and format as the `current` texture it
  replaces) and the output pass reads that one half-res texture instead of
  the trail and `current`: trails only -9 % at 1080p, -11 % at 4K, defaults
  -3 % at 4K. VRAM unchanged. The subtraction now happens in float32 before
  rounding to half instead of after: measured against HEAD over 30-40 moving
  frames at 1080p and 4K, at most 1/255 on 0.001-0.003 % of channels
  (defaults, maximum, trails only, Mix 50); every other setting identical.
- **Tried and dropped: clearing the host's target before the output pass**
  (viewport-limited, only when provably lossless). A `GL_TIME_ELAPSED` A/B
  showed ~0.12-0.14 ms less on Mix 0 / bypass paths, but wall time with no
  timer query (clear toggled every other frame in one process, glFinish,
  1000+ frames per case) did not improve on any path at 1080p or 4K
  (isolated frames within +-0.01 ms; back-to-back Mix 0 frames 0.01 ms
  slower at 4K): the timer query, not the GPU, was what the clear changed.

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
