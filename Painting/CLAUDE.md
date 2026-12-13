# P6 Overlay Paint — a live oil painting (macOS FFGL effect)

Arena name **P6 Overlay Paint**, ID **`P6PT`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

The picture becomes flat brush strokes that lie **along** its edges and keep
those edges hard: an anisotropic Kuwahara filter (Kyprianidis, Kang & Döllner
2009) with polynomial sector weights (Kyprianidis et al. 2010, in the form
Acerola's implementation popularised), then a full-resolution finishing pass
with bristle streaks along the stroke direction, a canvas weave, dark contour
accents and a saturation lift. No animation and no time parameter: the brush
and canvas textures are fixed in picture space (strokes stay put while the
video moves under them, like paint on canvas).

## Pipeline (7 passes)

Work resolution = picture / Quality divisor (1 / 2 / 4); flow resolution =
half of that, never below a quarter of the picture (Full 1/2, Half and
Quarter 1/4). All intermediates are RGBA16F, each with its own FBO.

| # | Pass | Resolution | Does |
|---|---|---|---|
| 1 | `painting_prep` | work | input → work copy; Half box-averages 2×2, Quarter 4×4; every tap clamped to the picture |
| 2 | `painting_down` | work / 2ⁿ | 2× box downsample, repeated only as often as the Kuwahara tap step needs (0 passes at default) |
| 3 | `painting_tensor` | flow | Sobel per colour channel on the work picture, summed: `(E, G, F) = Σ(gx², gy², gx·gy)` |
| 4 | `painting_blur` H | flow | Gaussian of the tensor, σ = (2 + 0.3·Radius) output px |
| 5 | `painting_blur` V | flow | Gaussian + eigen-analysis → **flow**: `(cos 2θ, sin 2θ, A, √λ1)` |
| 6 | `painting_kuwahara` | work | 8-sector anisotropic Kuwahara along the flow |
| 7 | `painting_output` | host FBO | joint-bilateral upsample, saturation, edges, brush, canvas, Mix |

At Mix 0 none of this runs: the prep shader copies the input straight into the
host's FBO (bit-exact) and the frame ends.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Radius | 2 – 32 px | 10 | stroke size in **output** px, same look at every Quality |
| 1 | Stretch | 0 – 3 | 1 | `1/α` of the paper; 0 = round brush (generalised Kuwahara), elongation capped at 3 (a/b = 9) |
| 2 | Sharpness | 1 – 16 | 8 | `q`: how hard the least-varied sector wins |
| 3 | Hardness | 1 – 32 | 8 | variance scale (×1000) before `q`; low = soft blend in flat areas |
| 4 | Brush | 0 – 100 % | 40 | bristle streaks along the flow |
| 5 | Canvas | 0 – 100 % | 15 | plain-weave grain, 3 px threads |
| 6 | Edges | 0 – 100 % | 30 | darkening along the painted contours |
| 7 | Saturation | 0 – 200 % | 115 | 100 = unchanged |
| 8 | Quality | Full / Half / Quarter | **Quarter** | work resolution; default was Half until the GPU-cost round (no saved show had the plugin yet) |
| 9 | Mix | 0 – 100 % | 100 | 0 is the input bit for bit |

Ranged params use `AddRangedParam` and speak **real units** (see the Advanced
Output plugins' root CLAUDE.md for the bug that rule came from). Setters only
store scalars and clamp (NaN → the minimum; for Quality the default, Quarter);
none fails.

Fixed, not exposed (Acerola and Blender ship them fixed too): ζ = 0.2,
zero crossing 0.58 rad, 8 sectors, Gaussian fall-off `exp(-3.125 |v|²)`.

## Decisions and traps

- **The flow stores a doubled angle, not the tangent.** An orientation has no
  sign; a tangent vector flips somewhere, and the output pass samples the flow
  *between* texels — linear filtering of t and −t gives ~0 and a hole in the
  brush direction. `(cos 2θ, sin 2θ)` is continuous, filters cleanly, and falls
  straight out of the tensor: `−(E − G, 2F) / (λ1 − λ2)`.
- **Measured direction is trusted only where it is real**
  (`smoothstep(0.15, 0.5, A)` × strength). In a flat sky the tensor is JPEG
  noise and the strokes came out as swirls; now they follow a gentle fallback
  field (near-horizontal ±50°, ~6 turns per picture height, picture-relative
  so the same at every Quality). An earlier fallback that spun through every
  angle read as a van Gogh sky everywhere.
- **Sector weights in log space.** `1/(1 + x^(q/2))` with x = Hardness·1000·σ²
  overflows at high Hardness/Sharpness (x ~ 1e4, x⁸ ~ 1e32); when every sector
  overflows all weights are 0 and the pixel has no answer — sparkle in the
  busiest texture. Weights are divided by the best sector's `x^p` before
  `exp`, which cancels in the normalisation.
- **Sparse taps read a box-downsampled copy, never a mip chain.** Above 2.5
  steps per radius the grid step grows instead of the tap count (~20 taps at
  any Radius). Point taps several px apart aliased into regular comb lines, and
  white noise came out with a *smaller* stroke at Radius 20 than at Radius 4 —
  the stroke-size test caught it. Each tap reads the 2ⁿ box copy whose texel is
  no wider than the step (`PaintMath::SourceLevel`), built by pass 2 only when
  needed. The first fix was `glGenerateMipmap` every frame, which rebuilt a
  whole RGBA16F chain at a cost of 0.3–0.8 ms at 1080p.
- **Kuwahara cost tricks that change nothing in the result:** walk the ellipse
  in its own frame, each row only over its span; taps in ±v pairs (the weights
  at −v are those at v shifted by 4 sectors); variance summed over rgb needs
  only Σ|c|² per sector, not an rgb vector; the stroke direction from the
  doubled angle by half-angle formulas, not `atan`/`cos`/`sin`. The pass is
  ALU-bound: an RGBA8 source measured the same as RGBA16F.
- **2.5 steps per radius costs half a pixel of edge at Full.** At Radius 8 the
  Full-quality taps are 3.2 px apart and read the 2× copy, which softens the
  sector means right at an edge: the hard-edge test's Full limit went from
  ≤ 2 px to ≤ 3 px (the same as Half and Quarter). Half and Quarter
  are unchanged.
- **Brush noise is a texture, not a hash.** 256² RG8, REPEAT + LINEAR, made at
  InitGL from a fixed integer hash (deterministic). The arithmetic value noise
  it first used cost 2 ms per 1080p frame. R is the bristles, G the same noise
  pre-smoothed over 4 texels (one stroke's brightness), so one fetch per LIC
  tap gives both scales. 11 taps over ±1.6·Radius: a shorter span with fewer
  taps (tried) read as scratchy hatching instead of streaks.
- **Joint-bilateral upsample** (Kopf et al. 2007) at Half/Quarter, guided by
  the painted texels themselves: the 4 nearest are weighted by how much each
  resembles the full-res input pixel (σ ≈ 0.15). Across an edge the input
  resembles one side's paint and not the other, so the edge lands on the
  input's edge. (The first version compared the *prep* texels instead — 4
  more fetches per output pixel for the same result.) The Edges accent takes
  its gradient from the same 4 texels (a 2×2 difference) instead of an
  8-fetch Sobel. The output pass reads 17 textures per pixel, down from ~40.
- **Padding.** The prep pass is the only reader of the host texture besides
  the output pass's own-pixel read; it clamps every tap to the picture half a
  texel in. The test fills the padding with opaque magenta, so any leak shows.
- **Premultiplied all the way.** All four channels are filtered with the same
  weights; the finishing steps are linear mixes and multiplies; the result is
  clamped to `[0, alpha]`. Opaque stays exactly opaque; a cut-out clip gets
  its silhouette painted too.
- **Quality changes only a stored int.** Setters run on the host's input
  thread; the buffer reallocation the new size needs happens in
  `EnsureBuffers` at the top of the next `ProcessOpenGL`, so no GL object is
  touched off the render thread and no mutex is needed. A new input size
  reallocates the same way.
- **Host state once per frame, an FBO per target, cached uniforms.** The
  first version saved and restored the host FBO, viewport and blend state
  around each of its five passes (ffglex `ScopedFBOBinding`) and attached and
  detached textures on one shared FBO (a framebuffer re-validation per pass);
  `FFGLShader::Set` calls `glGetUniformLocation` on every call (~45 per frame).
  Now each target owns an FBO attached once, `HostState` reads the host's
  state once and restores it before the output pass, and `Program` caches
  uniform locations (sampler units are set once at InitGL). None of this is
  visible to the GPU timer; it is CPU/driver work a host pays per frame.
- **Buffers are rebuilt only on a real size or Quality change** — checked by
  the test (`AllocationsForTests`): frames and a Radius change allocate
  nothing; a Quality change allocates once.
- **Nothing on the render path waits for the GPU.** No `glFinish`,
  `glReadPixels` or query readback in the Release bundle (`nm -u` shows none);
  the per-pass timer queries exist only under `-DPAINTING_PROFILE`, which only
  `tools/run_tests.sh` sets.

## Performance (M3 Pro, GL 4.1)

**How it is measured, and why not the median.** Arena itself (and other
plugins' tests) kept rendering on the same GPU during this work, and
`GL_TIME_ELAPSED` counts the time other processes hold the GPU: medians swung
2–8× between identical runs. The figures below are the **10th percentile of
300 frames**, best of three runs, with the previous and current build run
*alternately* under the same load (a one-off timing tool built against a
reconstruction of the previous version; `TimeSettings` in the test is the
lasting equivalent for the current build). The very minimum is
not used either: single queries sometimes come back short. Per-pass numbers
are the 20th percentile of the non-zero readings (short passes often read 0
on Apple's GL); about 0.15 ms of the first pass is per-frame start-up that
any first query absorbs (measured with a constant-colour prep shader).

| GPU ms | before | after |
|---|---|---|
| 1920×1080 **default** | 2.50 (Half) | **0.80** (Quarter) |
| 1920×1080 Half, Radius 10 | 2.50 | 1.43 |
| 1920×1080 Quarter, Radius 10 | 0.99 | 0.80 |
| 1920×1080 **max** (Full, Radius 32, all up) | 9.04 | **3.50** |
| 2048×768 **default** | 2.10 (Half) | **0.59** (Quarter) |
| 2048×768 Half, Radius 10 | 2.10 | 0.94 |
| 2048×768 **max** | 7.34 | **2.57** |

Per pass at 1920×1080 (before → after; after has the extra `down` slot):

| | prep | down | tensor | blur H+V | Kuwahara | output |
|---|---|---|---|---|---|---|
| Half (old default) | 0.33 (incl. mipmaps) → 0.27 | – → 0.02 | 0.01 → 0.06 | 0.11 → 0.11 | 1.26 → 0.48 | 0.54 → 0.27 |
| Quarter (new default) | 0.17 → 0.25 | – → 0 | 0.03 → 0.05 | 0.04 → 0.07 | 0.13 → 0.17 | 0.54 → 0.28 |
| max | 0.77 → 0.35 | – → 0.23 | 0.24 → 0.12 | 2.06 → 0.27 | 4.82 → 1.65 | 0.64 → 0.34 |

What moved it: the Kuwahara grid (4 → 2.5 steps per radius, taps on a box
copy), the flow at half the work resolution (blur at max 2.1 → 0.3 ms),
`glGenerateMipmap` gone, the output pass at 17 fetches instead of ~40, and
Quarter as the default — at 1:1 it is hard to tell from Half
(`photo_2_quarter_crop` vs `photo_2_half_crop`), because the joint-bilateral
upsample puts every edge back where the input has it. Two extra passes were
measured to cost < 0.05 ms, so merging passes was not worth its complexity.

**Full stays expensive: ≈ 3.5–5 ms at any Radius** (the tap count is
bounded, so Radius 10 and 32 cost about the same; the spread is contention).
It is 4× the pixels of Half and 16× those of Quarter, each making its own 8-sector
decision over ~20 taps; there is no cheaper way to decide per output pixel.
Its only gain over Half is about half a pixel of edge placement, which the
upsample mostly recovers. Use it on small compositions only.

3840×2160 default (Quarter): ~2.9 ms p10. In-test timing (`TimeSettings`)
prints all of this for 1920×1080, 2048×768, 1536×1024 and 3840×2160; the test
fails if the default's 1080p 10th percentile exceeds 1.0 ms.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_painting.cpp` against the real
`PaintingPlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound with blending on, pictures inside larger magenta-padded textures.
202 checks: PaintMath (incl. source level, flow divisor); defaults; setters
clamp and never fail (NaN Quality → Quarter); every cached uniform location
is valid (not -1) after a main-path and a Mix 0 frame, all 35 names; buffers rebuilt only on size/Quality change; a flat colour
is unchanged ±1/255 at Full/Half/Quarter; with brush + canvas the mean colour
holds; saturation 0/200; alpha 0.5 kept and premultiplied, alpha 0 stays 0;
edge-preserving (in-region variance < ¼ of the input's, edge 10–90 % width
≤ 3 px at every Quality); flow angle within 3° and A > 0.8 for stripes at
0/30/75/120/160° (measured on the half-resolution flow at Full); Radius
4/10/20 → stroke (autocorrelation) length 2/6/11 px; no magenta at the frame
edge at Radius 32 / Stretch 3 at every Quality; Mix 0 bit-exact (the bypass);
resize reallocates; host FBO/viewport/blend; no GL errors; default ≤ 1.0 ms
(10th percentile) at 1080p. The timing blocks check that every timed
`ProcessOpenGL` returned `FF_SUCCESS` and that the default output differs from
the uploaded input at each size, so a failing or bypassed path can never pass
as a fast one.

PNG snapshots in `build/tests/`: `land_*` (synthetic, non-symmetric:
gradient sky, sun, textured hills, red disc, 30° stripes, block letters "P6")
and `photo_*` (macOS's default wallpaper, a Lake Tahoe photo, at 1080p, plus
640×360 1:1 crops at Quarter = default, Half and Full). `land_5_stretch0` shows why the anisotropy matters: round
brushes smear the stripes and letters the default keeps.

## Overlap with Arena

Arena (7.15 and later) has a built-in **Kuwahara** effect — its own
description: "smooths out your content while keeping sharp edges. It gives
visuals a stylized, brush-stroke feel." Its parameters are not documented
anywhere found, and nothing in the binary's strings mentions a structure
tensor, sectors or anisotropy, so it is most likely the classic isotropic
filter: square/round regions that blur across a diagonal edge and leave no
stroke direction. That is roughly this plugin at Stretch 0 with Brush,
Canvas and Edges at 0 — the difference is the strokes following the edges,
the texture, and the edge-aware upsample at reduced cost (0.8 ms at 1080p by
default). **Not A/B-tested
in Arena yet.** Also built in and partly overlapping: Posterize (fewer
colours), EdgeDetect ("looks like a sketch or blueprint"), Saturation,
Sharpen, Dilate.

## Sources

- Kyprianidis, Kang, Döllner, *Image and Video Abstraction by Anisotropic
  Kuwahara Filtering*, Computer Graphics Forum 28(7), 2009
  (umsl.edu/~kangh/Papers/kang_cgf09.pdf)
- Kyprianidis, Semmo, Kang, Döllner, *Anisotropic Kuwahara Filtering with
  Polynomial Weighting Functions*, EG UK TPCG 2010
  (umsl.edu/~kangh/Papers/kang-tpcg2010.pdf)
- Papari, Petkov, Campisi, *Artistic Edge and Corner Enhancing Smoothing*,
  IEEE TIP 2007 (the generalised, 8-sector Kuwahara)
- Acerola (Garrett Gunnell), GarrettGunnell/Post-Processing,
  `AnisotropicKuwahara.shader` — pass layout, `_Hardness`, `_Q`, `_Alpha`,
  `_ZeroCrossing`, `_Zeta`; Godot port at godotshaders.com
- Kopf, Cohen, Lischinski, Uyttendaele, *Joint Bilateral Upsampling*, SIGGRAPH 2007
- Blender's Kuwahara node (Size, Uniformity, Sharpness, Eccentricity), Adobe
  Substance's Anisotropic Kuwahara — for which knobs others expose
- Arena's own effect descriptions, read from the installed `Arena.app`
