# P6 Overlay Heat — the clip as a thermal camera (macOS FFGL effect)

Arena name **P6 Overlay Heat**, ID **`P6LH`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

A gradient map by brightness, the TouchDesigner recipe (Level TOP → Lookup TOP
with a Ramp TOP as the table), plus what makes it read as a thermal camera:

```
luma   = Rec.709 luma of the un-premultiplied colour, blurred by Blur
t      = clamp( ( luma - Low ) / ( High - Low ), 0, 1 ) ^ ( 1 / Gamma )
t     += Motion * heat + grain(Noise)          // heat: Difference's trail
out    = palette[ Palette ]( t ) * input alpha, alpha kept;  mix with input by Mix
```

`heatmath::HeatFromLuma` is the CPU copy of the `t` line; the test renders a
ramp and compares the two.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Palette | 10 options (below) | Ironbow | **append-only list**: new palettes go at the end |
| 1 | Low | 0 – 1 | 0.05 | luminance that is coldest |
| 2 | High | 0 – 1 | 0.95 | luminance that is hottest; below Low inverts, = Low is a hard threshold |
| 3 | Gamma | 0.25 – 1.75 | 1 | neutral in the middle of the slider; > 1 more of the picture hot |
| 4 | Blur | 0 – 32 px | 4 | sensor softness, Gaussian radius (3 σ) in picture px |
| 5 | Noise | 0 – 100 % | 10 | 100 % = ±0.15 of the palette at most; grain + fixed column pattern |
| 6 | Motion | 0 – 100 % | 0 | moving parts run hotter; 100 % = to the top of the palette; 0 skips the pass |
| 7 | Heat Decay (unit) | 0 – 8 | 1 | time for motion heat to fall to 1 %; label follows Unit |
| 8 | Unit | Frames / Seconds / Beats | Seconds | Delayer's order; Beats = Arena's BPM via `SetBeatInfo` (`bpm`, sanitised) |
| 9 | Mix | 0 – 100 % | 100 | 0 returns the input bit for bit |

Palette list (index = value): 0 Ironbow, 1 Rainbow, 2 Rainbow HC, 3 White Hot,
4 Black Hot, 5 Arctic, 6 Lava, 7 Glowbow, 8 Inferno, 9 Magma.

Ranged params use `AddRangedParam` and speak **real units** (see the Advanced
Output plugins' root CLAUDE.md for the bug that rule came from). Setters clamp
(NaN → the range's low end), never `FF_FAIL`; unknown indices are logged.

## Palettes and where they come from

`src/PaletteStops.inc` is **generated** by `tools/make_palettes.py`, which
carries its source tables verbatim (hex) so it runs offline. Edit the script,
never the `.inc`.

| Palette | Source | Interp. |
|---|---|---|
| Ironbow | FLIR "Iron", 432 rows extracted from FLIR camera files — R package Thermimage (G. Tattersall), `data/flirpal.RData` | sRGB |
| Rainbow | FLIR "Rainbow", Thermimage `data/rainbowpal.RData` (119 rows) | sRGB |
| Rainbow HC | Thermimage `data/rainbow1234pal.RData` (637 rows, deduplicated). **The name is ours**: Thermimage only says "extracted from FLIR files"; it is the wide black→white rainbow that matches FLIR's Rainbow HC swatch | sRGB |
| White Hot / Black Hot | black→white, and its exact inverse (tested texel by texel and on screen) | sRGB |
| Arctic | **hand-built** from FLIR's description (cold blues, hot gold/yellow); no published table found | OKLab |
| Lava | **hand-built** (cold black/blue/teal, hot red→orange→yellow→white) | OKLab |
| Glowbow | FLIR "Glowbow", Thermimage `data/glowbowpal.RData` | sRGB |
| Inferno, Magma | matplotlib 3.8.0 `_cm_listed.py` (CC0) | sRGB |

FLIR's own pages name the palettes and describe them but publish no tables
(flir.com "Picking a thermal color palette"; docs.flir.com T810411 lists Iron,
Arctic, Rainbow, Rainbow high contrast, White hot, Black hot, Lava). **Medical
was left out**: the only data found (Thermimage `medicalpal`) is 9 colours in an
order that is not a ramp, and inventing one under FLIR's name would be fiction.
Add it at the end of the list if a real table turns up.

Why two interpolation spaces: the measured tables are dense, so straight
lines between their encoded values rebuild them exactly (the script keeps the
fewest stops within 0.75/255). The hand-built ones have 8–9 far-apart stops;
OKLab keeps lightness even between them, and their stops were picked so
luminance never drops as heat rises (Arctic's first draft did — the test caught
a 0.013 drop at the blue→gold step).

The palette texture is **256 × 10 RGBA8**, built on the CPU at `InitGL`, one
row per palette, sampled at texel centres (`t = 0` → texel 0, `t = 1` → texel
255 exactly) with linear filtering between texels. A lookup texture rather than
GLSL formulas because the FLIR tables are measured data with no closed form;
an analytic fit would be an approximation of a palette people recognise by eye.

## Decisions and traps

- **Luminance is blurred premultiplied, together with alpha, and divided at
  the end.** Blurring the un-premultiplied luma would average the "black" of
  transparent pixels into a logo's edge (a dark halo). Since luma is linear in
  rgb, `dot( rgb·a, w ) = luma·a`, so the premultiplied input gives it exactly.
  Output alpha is the input's own, sharp. Tested with a white logo on
  transparency.
- **Half-resolution work from Blur 1.5 px.** The luma, blur, previous frame and
  motion heat run at half resolution when Blur ≥ 1.5; below that everything is
  full resolution so Blur 0 is pixel-sharp (tested). Measured reason: the
  13-tap blur at full 1080p was ~0.45 ms alone and the defaults ~1.1 ms. Taps per
  side follow the working texel count (2 at the default Blur 4, max 6). Blur 0
  also skips the vertical pass entirely. Crossing 1.5 px reallocates the
  buffers and so resets motion heat once — only visible with Motion up while
  Blur is animated through 1.5.
- **Sample coordinates are clamped to the picture** before reading the padded
  input (Difference's "every edge moves forever" bug). The test fills the
  hardware padding with magenta and checks a flat grey under Blur 32 stays grey
  to the corners.
- **Motion = Difference built in**, on the blurred luma: `moved = clamp( ( |now
  − before| − 0.02 ) × 6 )`, `heat = max( moved, heat × Keep )`, `Keep` from
  `DecayFactor` (time to 1 %, frame-rate independent, Frames ignore `dt`).
  Threshold and gain are fixed on purpose; Difference exposes them, here the
  amount is the one control a show needs. The blur already does Difference's
  Softness job. Heat buffer is R16F (8-bit never reaches zero). Motion 0 skips
  the pass; turning it back up starts cold, not with heat from before.
- **Gap > 0.5 s or resize resets** (no previous frame; the stale one would heat
  the whole picture). A single frame step is capped at 0.25 s.
- **Noise** is value noise on cells `max( 1, Blur / 3 )` px (grain no finer than
  the blur: sharp grain on a soft image reads as video noise, not a sensor),
  re-seeded every frame, plus a static per-column offset — the faint vertical
  streaks of an uncooled microbolometer. Noise 0 is bit-for-bit deterministic
  (tested); the grain is zero-mean (tested).
- **Gamma's range is 0.25–1.75 so 1 sits in the middle of the slider**
  (ColorGrade's rule: a Resolume slider is dragged). The cost is asymmetry:
  the darkening end is `t^4`, the brightening end only `t^0.57`.
- **The palette texture upload sets its own unpack state** (unbinds any
  `GL_PIXEL_UNPACK_BUFFER`, alignment 4, row length 0) and restores the host's.
- `stateMutex` (recursive) is taken in `ProcessOpenGL`, both setters, `InitGL`
  and `DeInitGL`, following the Advanced Output plugins' rule even though no
  setter reallocates today. `GetFloatParameter` takes no lock.
- Our passes render into **our own FBOs, one per target texture** (built with
  the textures), with blending off. `HostState` captures the host's draw/read
  FBO, viewport and blend **once per frame** and gives them back right before
  the output pass. (The first version used Difference's `OffscreenTarget`:
  one FBO whose attachment was swapped, and the host state saved/restored,
  around every pass.) The test checks the host FBO and viewport every frame.
- **Blur 0 and Motion 0 run no luminance pass at all**: the output pass takes
  `( luma·a, a )` from the input sample it reads anyway (`LumaFromInput`), and
  the work buffers are not even allocated until Blur or Motion is turned up.
  The skipped frames mark the stored luminance stale, so turning Motion up
  later compares the first frame with itself instead of with an old one.
  Unused samplers get the input texture bound, not texture 0: Apple's driver
  logs "texture unloadable" for a sampler left on 0 even in a branch never taken.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_lumaheat.cpp` against the real
`LumaHeatPlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound, a 160×90 picture in a padded 256×128 texture (padding magenta), time
driven by hand through `SetClockForTests`. **306 checks**: palette list and
stops, measured end colours (FLIR iron `#000013`…`#FFFFFB`, row 216 = `#E74813`),
luminance never falls along Ironbow/White Hot/Glowbow/Inferno/Magma/Arctic/Lava,
Black Hot = inverted White Hot (CPU and on screen), a ramp through **every**
palette matches `palette( HeatFromLuma( x ) )` within 4/255, Low/High/Gamma and
the inverted/threshold cases, Rec.709 luma from un-premultiplied colour, alpha
kept, Blur 0 sharp, Blur softens, no padding leak, no halo on a transparent
logo, Noise 0 deterministic and zero-mean, motion heats a moved square, 10 % at
0.25 s and 1 % at 0.5 s of a 0.5 s decay, 30 fps = 60 fps in time, Beats at 60
BPM, half Motion = half heat, gap reset, Motion 0/re-enable, the half-res path,
Mix 0 bit-exact, Mix 0 stops the motion (a move during Mix 0 leaves no heat,
the first frame after it compares with itself, a move after it heats again),
host state, no GL errors, setters clamp; the BPM log
(captured through `FFGLLog::SetLogCallback`: with Unit = Beats and no
`SetBeatInfo`, one "LumaHeat: WARNING Unit is Beats but the host has sent no
BPM" after 120 frames; the first `SetBeatInfo` logged once as "LumaHeat: bpm N
from the host (used as N)"); and the benchmark at 1920×1080 and 2048×768 (a
coarse < 2 ms guard per config, no GL errors, and proof that it ran: every
`ProcessOpenGL` succeeded, the total GPU time is non-zero, and a frame read
back after the timing differs from the input). A "LumaHeat: WARNING
framebuffer incomplete after allocation" log line means a target is unusable
on this GPU; it is checked once per (re)allocation, never per frame.

PNG snapshots in `build/tests/`: `palettes.png` (every palette as a strip, in
option order), `scene_0_input.png` (a non-symmetric scene: sun top left, figure
right of centre, dark block bottom left) and `scene_1…5` (Ironbow default look,
Rainbow HC, White Hot, Arctic, Lava), `motion_1_moved.png`,
`motion_2_cooled.png`.

## Performance

Measured with `tools/run_tests.sh` (M3 Pro), `GL_TIME_ELAPSED` medians of 120
frames submitted back to back, best of five batches; Arena and other test runs
were using the same GPU, so absolute figures move ±30 % between runs — compare
rows of one run, not runs. The before/after A/B below alternated the two
builds three times (review of 2026-12-02). "CPU" is the render thread's
submission time per frame from an idle GPU.

| Size | Config | GPU before | GPU after | CPU before | CPU after |
|---|---|---|---|---|---|
| 1920×1080 | default (Blur 4, Noise 10) | 0.32 | 0.33 | 0.07 | 0.05 |
| 1920×1080 | default + Motion 100 | 0.41 | 0.41 | 0.06 | 0.11 |
| 1920×1080 | Blur 0, Noise 10 | **0.40** | **0.11** | 0.05 | 0.04 |
| 1920×1080 | Blur 0 + Motion 100 | 0.66 | 0.73 | 0.06 | 0.15 |
| 1920×1080 | max (Blur 32, Noise 100, Motion 100) | 0.48 | 0.48 | 0.13 | 0.09 |
| 2048×768 | default | 0.20 | 0.23 | 0.08 | 0.08 |
| 2048×768 | default + Motion 100 | 0.26 | 0.28 | 0.08 | 0.10 |
| 2048×768 | Blur 0, Noise 10 | **0.26** | **0.07** | 0.09 | 0.03 |
| 2048×768 | Blur 0 + Motion 100 | 0.47 | 0.48 | 0.15 | 0.08 |
| 2048×768 | max | 0.33 | 0.33 | 0.08 | 0.10 |

Only the Blur 0 / Motion 0 row moved beyond the noise (no luminance pass, see
Decisions). Everything else in the review was host-side hygiene whose effect
is below what this shared GPU can resolve: uniform locations cached at
`InitGL` (were ~40 `glGetUniformLocation` per frame), sampler units set once,
one FBO per target instead of re-attaching, host state saved once per frame
instead of per pass, no trail fetch while Motion is 0.

Per pass (from a second batch with a `glFlush` after each pass, which Apple's
GL needs to attribute time to the right query and which inflates every pass
a little): at 1080p default the output pass is the largest (~0.2 ms: input,
luma, palette, noise hashes), the half-resolution luma/blur passes ~0.1 ms
together, motion ~0.05 ms at half resolution and ~0.2–0.3 ms at full.

Already right before the review: no `glFinish` / `glReadPixels` / query on the
render path; the palette texture is built and uploaded once at `InitGL`;
buffers are allocated only on a size change; the per-pass profiling hook
(`LUMAHEAT_PROFILE`) exists only in the test build, not in the bundle.

**4K pass (2026-12-13), output byte-identical** (A/B: HEAD and new build alternated in separate processes, 16 moving 4K/1080p frames, every output frame of 8 settings compared byte for byte: identical.)

- Every offscreen pass **clears its target first** (`BindTarget`): each
  overwrites every texel, and the clear spares the tile GPU loading the old
  contents. 1080p default 0.39 -> 0.30 ms, Blur 0 + Motion 0.63 -> 0.47;
  4K default 1.32 -> 1.11 (7 alternated rounds), Blur 0 + Motion 2.56 -> 2.12.
- **Mix 0 returns the input sample at the top of the output shader**
  (`mix( source, x, 0 )` is `source`), skipping luma, palette and grain:
  4K 1.21 -> 0.93 ms. (The luma and motion passes still ran at Mix 0 then;
  since round 2 they stop too, below.)
- **The motion trails are allocated the first time Motion is used**
  (`EnsureTrail`, always followed by `ClearMotion`): at the default Motion 0
  an instance holds 24 instead of 32 MB at 4K (95 instead of 127 MB below
  Blur 1.5 px).
- Isolated-frame CPU +0.04 ms (driver clear setup after a glFinish), back to
  back unchanged.

Deliberately not optimised:
- **Blur 0 + Motion** keeps its luma and motion passes at full resolution
  (the dearest case, ~0.5–0.7 ms at 1080p). Half-resolution heat would soften
  the heat's edges on a picture the user asked to be sharp — a look change.
  Fusing luma and motion into one MRT pass would save ~0.1 ms in a non-default
  setting for real complexity.
- **One 2D blur pass instead of two separable ones** was tried for small
  kernels (Blur ≤ 4: 25 taps in one pass instead of 5 + 5) and measured
  *slower* (default 0.25 → 0.42 ms). Reverted.
- **Quarter resolution from a larger Blur** would cut the blur further but
  softens the image beyond what Blur asks for — a look change.
- The value noise's 5 hashes per pixel: only paid with Noise > 0, and the
  grain is part of the look.

Look: unchanged. Every PNG snapshot is byte-identical before/after except
`palettes.png` (Blur 0 / Motion 0 path), which differs by at most 1/255 on
1.2 % of channels: the luminance now comes from the input at full precision
instead of through a half-float buffer.

**Round 2 (2026-12-13)** (A/B against HEAD, alternated 5 rounds at 1080p
and 6 at 4K; GPU ms, medians):

| | 1080p HEAD | 1080p now | 4K HEAD | 4K now |
|---|---|---|---|---|
| Mix 0 | 0.28 | 0.22 | 0.91 | 0.58 |
| Mix 0 + Motion 100 | 0.34 | 0.21 | 1.08 | 0.58 |
| Mix 0 + Blur 0 + Motion 100 | 0.37 | 0.21 | 1.66 | 0.58 |
| defaults, Motion, Mix 50 | | same | | same |

- **Mix 0 does no work** (like Difference, Datamosh and Film): no luma, blur
  or motion pass, only the output pass, which returns the input. Isolated-
  frame CPU 0.08 -> 0.01 ms. The stored luminance is marked stale and the
  heat trail is cleared when Mix comes back, so the heat starts fresh: a move
  made while Mix was 0 leaves no heat (HEAD kept tracking it). Output
  bit-identical to HEAD in every setting except a Mix 0 -> 100 step with
  Motion on, which differs (no carried-over heat) until the two heats meet
  again (16 frames in the A/B scene, default 1 s decay); the grain seed keeps counting
  through Mix 0, so without Motion even that step is identical.
- **Tried and dropped: clearing the host's target before the output pass**
  (viewport-limited, only when provably lossless). A `GL_TIME_ELAPSED` A/B
  showed ~0.12-0.14 ms less on Mix 0 / bypass paths, but wall time with no
  timer query (clear toggled every other frame in one process, glFinish,
  1000+ frames per case) did not improve on any path at 1080p or 4K
  (isolated frames within +-0.01 ms; back-to-back Mix 0 frames 0.01 ms
  slower at 4K): the timer query, not the GPU, was what the clear changed.

## Overlap with Arena

Checked against the installed Arena 7.24.1 (strings of the binary, since the
manual does not list effect parameters):

- **Arena has a built-in "Heat" effect** ("Fakes thermal imaging"). Its shader
  is in the binary: luminance `dot( color, (0.30, 0.59, 0.11, 0) )` of the
  **premultiplied** colour, multiplied by one `heatAmount`, looked up in a
  fixed `TextureHeat` ramp, and output alpha forced to **1**. So: one palette,
  one control, no Low/High/Gamma, no blur/noise/motion, transparency lost and
  semi-transparent parts read too cold. Luma Heat is the configurable version
  of the same idea; worth saying plainly to the user.
- **LUT** (Arena 7.22+, `.cube` files, ships 10 creative grades, none
  thermal): a 3D LUT *could* encode a gradient map, but someone has to author
  it per palette and it has no levels, blur, noise or motion.
- **Colorize / Hue Rotate / Tint / Levels / Threshold / Posterize** exist;
  none maps brightness through a multi-colour palette. A forum answer says
  Colorize can take a palette as its colour source (not verified: the forum
  returned 403).
