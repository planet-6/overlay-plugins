# P6 Overlay Fluid — the picture flows like liquid (macOS FFGL effect)

Arena name **P6 Overlay Fluid**, ID **`P6DP`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

A smooth displacement field `d(p)` in pixels moves the picture: every output
pixel shows the input at `p + d(p)`, so content moves by `-d`.

```
Noise:  d = Amount * soft( rotate( Angle, grad fBm( p / (2 Scale) - drift, phase ) ) * gain )
Luma:   d = Amount * soft( rotate( Angle, grad luma_smoothed( p ) * Scale ) )
Smear:  history = mix( input( p + d ), history( p + d * advect - driftStep ), keep )
out     = mix( input, Smear ? history : input( p + d ), Mix )
```

Angle 90 turns the noise's gradient into its **curl** — a divergence-free
field, the "curl noise" that moves the picture in eddies without squeezing it
into ridges, which is what reads as liquid. The noise is 3D gradient noise
sliced along z by our own clock, domain-warped once (Inigo Quilez's
`f( p + h( p ) )`). Luma is TouchDesigner's Slope TOP → Displace TOP recipe;
Smear is the Feedback TOP loop around it, done as semi-Lagrangian advection.

Passes: (Luma only) brightness → R16F at ½ resolution + mips; the field →
RG32F at ¼ resolution; (Smear only) warp + carry → RGBA16F ping-pong; output.
Mix 0, or Amount 0 with Smear off, is one pass: the input straight to the
host. Costs and what was deliberately left alone: "Performance" below.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Source | Noise / Luma | Noise | what makes the field |
| 1 | Amount | 0 – 200 px | 24 | the limit on how far any pixel moves; noise RMS is 0.4 × Amount |
| 2 | Scale | 16 – 1024 px | 320 | size of one swirl (Noise) / smoothing of the luma (Luma) |
| 3 | Detail | 1 – 5 | 1.5 | noise octaves, fractional (slider, not stepper); Noise only |
| 4 | Angle | 0 – 360° | 90 | 0 = push (gradient), 90 = curl / along contours, 180 = pull |
| 5 | Period (unit) | 0 – 16 | 4 | time for the pattern to change once; 0 = frozen |
| 6 | Smear (unit) | 0 – 8 | 0 | feedback: time for a smear to fade to 1 %; 0 = off |
| 7 | Unit | Frames / Seconds / Beats | Seconds | for Period and Smear; Beats = Arena's BPM via `SetBeatInfo` |
| 8 | Drift | 0 – 2 | 0 | Scale-widths the pattern (and the smear) travels per Period |
| 9 | Direction | 0 – 360° | 270 | of Drift; 0 = right, 90 = up, 270 = down |
| 10 | Edge | Mirror / Clamp | Mirror | where lookups past the picture land |
| 11 | Mix | 0 – 100 % | 100 | 0 is the input bit-for-bit |

Ranged params use `AddRangedParam` and speak **real units** (see the Advanced
Output plugins' root CLAUDE.md for the bug that rule came from). Setters clamp,
keep the old value on NaN (std::min/max let NaN through, and a NaN in a float
buffer never recovers), and never return `FF_FAIL`. Every parameter is a plain
scalar copied into a local at the top of `ProcessOpenGL`; no setter rebuilds a
container, so there is no mutex.

**Luma, in numbers:** `g = slope × Scale`, so a black→white ramp across Scale
pixels gives `|g| = 1` → Amount. At Angle 0 the picture is sampled uphill, so
content moves **away from bright**: bright shapes swell, dark gaps close
(tested: a disc's area +60 %). 180 shrinks them; 90 slides the picture along
its brightness contours (swirls around bright shapes).

## Decisions and traps

- **The clock is accumulated, not `time / Period`.** `phase += frame / Period`
  each frame (DisplaceMath), so dragging Period or switching Unit changes the
  speed from that frame on without jumping the picture (tested: the frame of
  the switch moves no more than the next one). Same for the drift offset.
- **The noise lattice is periodic (256 cells) and the clock wraps there.** A
  float phase that grows for hours loses the precision the noise needs and the
  flow starts to step. Every octave and the warp use integer multiples of the
  base frequency and of the phase, so the wrap is seamless.
- **Scale = one swirl ≈ Scale px needs 2 Scale-widths per lattice cell**
  (`kCellsPerScale = 0.5`, in DisplaceMath and in the shader). With one cell
  per Scale the snapshots showed eddies a third of the promised size.
- **Octave weights are 4⁻ᵏ, not 2⁻ᵏ.** The field is a *gradient*, which
  multiplies octave k by 2ᵏ; with the usual fBm weights every octave would be
  equally strong in the field and the flow became fizz. All octaves evolve at
  the same rate: faster small octaves read as shimmer. Detail's strength is
  normalised (quadrature sum) so adding Detail adds texture, not distance.
- **Analytic noise derivatives, not finite differences.** The first version
  took a central difference of the potential (4 evaluations per octave).
  IQ's gradient-noise derivatives plus the chain rule through the domain warp
  (`(I + W·Jq)ᵀ ∇f`) is one evaluation per octave, about an order of
  magnitude cheaper (the GL_TIME_ELAPSED figures were removed: they
  mis-measure on this GPU).
- **The field is RG32F, not RG16F.** Half floats step by 1/64 px at 16–32 px
  and 1/8 px at 200 px; the time test's second difference caught the steps.
  At ¼ resolution 32 bits cost ~1 MB at 1080p.
- **Amount is a soft limit** (linear to Amount/2, then a tanh knee into
  Amount). A hard clamp made a pixel whose field swelled past the cap stop dead
  and restart — a kink in time that reads as sticking. The second-difference
  test pointed at exactly `|d| = Amount`.
- **Sample coordinates never reach the padding.** Arena's input is a padded
  hardware texture. `KeepOnPicture` (`displace_common.glsl`, prepended to the
  flow and output shaders) mirrors or clamps the displaced coordinate, then
  clamps half a texel inside. The mirror is written so a coordinate already
  inside comes back bit-identical (`1 - (1 - q) != q` in float), which is what
  keeps Amount 0 an exact passthrough. Tested with 50.0 in the padding at
  Amount 200, every source/edge/smear/angle combination: max output 1.0000.
- **Mirror is the default edge.** Clamp drags the edge row inward as a smear
  (`6_edge_clamp.png`: the white border lines become blobs); Mirror looks like
  more of the same liquid.
- **Smear keeps Amount's meaning.** The history is carried by
  `d × AdvectGain` per frame with `AdvectGain = ln 100 × frame / Smear`: the
  mean age of the history is `Smear / ln 100`, so the average distance a smear
  travels is `d` itself. Longer Smear = slower, longer-lasting streaks, not
  longer ones. Smear decays as `0.01 ^ (frame / Smear)` (Difference's rule):
  tested 10 % at half, 1 % at the full Smear, at 30 and 60 fps, and in beats.
- **Smear 0 → on never jumps.** The first frame with Smear on (and the first
  after a gap > 0.5 s or a resize) uses keep = 0, which is exactly the plain
  warp. A frame step is capped at 0.25 s.
- **History is RGBA16F** (Difference's reason: 8 bits stall the fade). Its
  rounding (2⁻¹¹ near 1.0) is a visible share of the last 1 % in a float test
  (ratio 0.0126 instead of 0.0100) and 0.13/255 in absolute terms: invisible.
- **Luma smoothing is the mip chain**, read as a cubic B-spline (4 bilinear
  taps, GPU Gems 2 ch. 20) at `lod = log2(Scale/8)`, blending two levels by
  the fraction so dragging Scale is continuous. A bilinear sample's gradient
  is piecewise constant and shows as creases. The chain starts at **half**
  resolution (one bilinear tap per 2×2 block = the box average level 1 always
  was): Scale ≥ 16 means level 0 was never read. Same ramp result (10.00 px).
- Premultiplied in, premultiplied out: every path moves and averages whole
  premultiplied texels, so alpha travels with colour (a cut-out wobbles as a
  shape). Luma of a transparent area is 0: it does not push.
- Our passes render into our own FBO with blending off; `OffscreenTarget`
  (copied from Difference) restores the host FBO, viewport and blend state.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_displace.cpp` against the real
`DisplacePlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound (blend left **on**, must stay on), the picture in a padded hardware
texture, time driven by hand through `SetClockForTests`. Displacement is
*measured*: a "coordinate picture" (R = x, G = y, float) comes back holding
where each pixel was sampled from.

199 checks: DisplaceMath; defaults, labels ("Period (beats)"), clamping, NaN,
unknown indices; Amount 0 and Mix 0 bit-exact (float and 8-bit); noise RMS
0.40 × Amount and never past it, linear in Amount; Scale doubles the
smoothness; Detail continuous; curl divergence 0.002 vs gradient 0.13;
per-frame change at the defaults ≤ 0.35 px with second difference ≤ 0.02 px
(smooth, not jitter); same picture after the same number of Periods in
seconds, at 30/60 fps, in beats at 60/120 BPM and in frames; Drift moves the
pattern 20 px in 2 s as set; no padding bleed; luma ramp shift 10.0 px as
computed, Angle 180/90, saturation at Amount, Clamp/Mirror at the border;
bright disc swells/shrinks; Smear decay timing; a gap drops the history; Mix 0
bypass restarts the smear clean; a resize is survived; host state; no GL
errors; the BPM log (captured through `FFGLLog::SetLogCallback`): with Unit =
Beats and no `SetBeatInfo`, one warning after 120 frames that the 120 BPM
fallback is in use ("Displace: WARNING Unit is Beats but the host has sent no
BPM"), and the first `SetBeatInfo` logged once ("Displace: bpm N from the host
(used as N)"). PNG snapshots (960×540, parameters halved from 1080p values) in
`build/tests/`. Timing (below) runs at the end; `DISPLACE_TIMING_ONLY=1` on the
built binary runs only that. Timing also proves the plugin ran: every
`ProcessOpenGL` must succeed, each case's output must differ from the input
(Amount 0: be exactly the input), and each case prints an 8-bit output
checksum plus one over all cases, so an A/B pair of `DISPLACE_TIMING_ONLY`
runs shows whether both builds rendered the same picture.

## Performance

**Measuring.** `run_tests.sh` compiles the plugin with `-DDISPLACE_PROFILE`,
which adds GL_TIME_ELAPSED queries per pass (a ring, read 8 frames late) and
nothing else; the Release bundle has none of it (checked with `nm`: no query,
glFinish or glReadPixels symbols). **GL_TIME_ELAPSED timer queries mis-measure
on this GPU** (Apple's GL on Metal: they moved with changes that wall time did
not see, e.g. a clear), so the suite's printed times and its < 2 ms check are
only a coarse guard; benches must use wall time with glFinish blocks. The
older query-based before/after table and per-pass figures were removed from
this file because they do not reproduce.

Wall time (2026-12-13), ms per frame on the M3 Pro, submission included: a
fresh instance per setting, 4 rotating moving 8-bit inputs, blocks of 12
frames back to back with a glFinish after each block, median of 20 blocks
after 4 warm-up blocks, median of 5 rounds alternating the builds in separate
processes. VRAM is Metal's `currentAllocatedSize` after 30 frames minus
before. Heavy = Amount 200, Scale 64, Smear 2, Drift 1; noise heavy also
Detail 5.

| ms per frame | 1920×1080 | 2048×768 | 3840×2160 |
|---|---|---|---|
| Mix 0 (= a plain copy pass) | 0.16 | 0.13 | 0.54 |
| Amount 0 (bypass) | 0.16 | 0.13 | 0.54 |
| **default** (Noise) | **0.24** | **0.20** | **0.80** |
| Luma | 0.30 | 0.23 | 1.09 |
| Smear 2 | 0.62 | 0.49 | 2.31 |
| Smear 4 | 0.62 | 0.49 | 2.31 |
| noise heavy | 0.66 | 0.52 | 2.48 |
| luma heavy | 0.69 | 0.53 | 2.61 |

The default frame is ~1.5× a plain copy pass. Where the time goes: the
**smear pass** dominates whenever it is on (~0.4 ms of the 0.62 at 1080p: an
8-byte RGBA16F read + write per pixel); the field pass at ¼ resolution and
the half-resolution luma pass are small (Luma adds ~0.06 ms at 1080p).
VRAM per instance: 1.1 MB at the defaults at 1080p (4.2 at 4K), 3.0 MB once
Luma is used (10.0 at 4K), 33 MB once Smear is (132 at 4K); before the
2026-12-02 review everything was allocated up front.

**Done:**
- *Bypass:* Mix 0, or Amount 0 with Smear off, is one pass (the input straight
  to the host), skipping the field / luma / smear passes and the switches away
  from the host framebuffer, which on a tile GPU store and reload the host
  target. Halves the Amount-0 frame. The clock keeps running, the history is
  dropped (the first frame back is the plain warp — tested).
- *Half-resolution luma chain* (see Decisions): the pass writes, and the mip
  build reads, a quarter of the pixels.
- *Lazy buffers:* luma chain and smear history are allocated the first time
  their mode is used and kept (toggling Smear in a show never reallocates).
  Unused samplers get a valid stand-in texture, never 0 — texture 0 made
  Apple's GL log "unloadable … using zero texture" and take a fallback path.
- *Band-limited octaves:* an octave whose noise cell is under 4 field texels
  is faded out (fully gone at 2) and not evaluated. It could not be carried by
  a field sampled every 4 px; it only aliased into a coarser wobble.
- *Uniform locations cached at InitGL* (the SDK's `Set( name )` calls
  `glGetUniformLocation` every time: 29 per frame). CPU only.
- *Output pass reads the untouched input only when Mix < 100.*

- *4K pass (2026-12-13), reverted:* one FBO per render target (attached
  once when the texture was made) and a glClear before every offscreen pass
  were tried. Wall time showed no change in any setting (1.000 ± 0.5 %
  against the build before; the claimed gains were timer-query artefacts), so
  both were reverted on 2026-12-13: one FBO with per-pass attach, no clears.
  Output byte-identical (in-memory FNV hash over every output frame of
  parameter sequences in 10-frame segments, including Smear on/off, Luma,
  Mix 0 -> 100 and Edge Clamp, at 1920×1080 and 1283×721).

**Already optimal, left as is:** no CPU↔GPU sync anywhere on the render path;
no per-frame allocation (buffers only on resize / first use); the field at ¼
resolution in RG32F (~1 MB); Smear and Luma passes only run when on; the
`glGetIntegerv` / `glIsEnabled` calls in `OffscreenTarget` and the SDK's
scoped bindings read client-side state on Apple's GL (no sync, the same
pattern as Difference).

**Deliberately NOT optimised:**
- *Smear history at full resolution, RGBA16F.* It is most of the heavy cost,
  but half resolution blurs the whole picture (the output IS the history), and
  8 bits stalls the fade near black (Difference's trap).
- *A separate output pass after the smear pass.* The history must persist, and
  one draw cannot write both our texture and the host's framebuffer.
- *A coarser or Scale-adaptive field.* The field pass is a small part of the
  0.24 ms default frame (0.16 of which is the copy-pass floor); a
  coarser grid aliases fine octaves at small Scale, and an adaptive size would
  reallocate (or need a sub-rectangle) while Scale is dragged.
- *The field inline in the output pass* (to save the render-pass switch):
  16× the noise work at full resolution, more than the switch costs.

## Overlap with Arena

Checked against Arena itself (effect names, parameters and the shader source
strings embedded in `/Applications/Resolume Arena/Arena.app`, plus the presets
in `default/Presets/Video Effects`):

- **Displace** (built-in effect): `uv + luminance × Factor` — every pixel
  moves along *one fixed direction* by its brightness, with Smooth / Invert /
  Threshold and Repeat / Wrap / Black edges. No animation, no gradient, no
  feedback. P6 Overlay Fluid's Luma source uses the *slope* of the brightness
  (shapes swell or swirl around themselves) instead.
- **Displace** (blend mode): the same luminance offset between two layers.
- **Goo** ("Oozing Goo Effect", Speed / MaxDistortion X/Y/Z / Shade): wobbles
  a coarse mesh — piecewise-linear, no luma source, no feedback.
- **Wave Warp**, **Ripples**: sine waves (periodic, regular), BPM-syncable.
- **Distortion**: brightness-driven horizontal shift.
- Nothing built in does curl-noise flow or advection feedback ("ink in
  water"); people build that in Wire (Arena's Perlin-noise node, third-party
  "Displacement Feedback" patches). P6 Overlay Fluid is that, as one effect with
  pixel-true Amount and BPM time units.
