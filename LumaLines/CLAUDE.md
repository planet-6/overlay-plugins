# P6 Overlay Lines — the Rutt/Etra scan look (macOS FFGL effect)

Arena name **P6 Overlay Lines**, ID **`P6LL`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

The picture is redrawn as horizontal scan lines. Each line is lifted up by the
brightness under it (Rec. 709 luma of the premultiplied input), and the whole
raster is seen tilted back in a slight perspective. With `Hidden Lines = Hide`
a near ridge hides the lines behind it, so the result reads as a plotted
terrain; `Show` draws every line, like the beam of the original, which hid
nothing.

The 1972 Rutt/Etra scan processor did this in analog: the video's brightness
was added to the CRT's vertical deflection, and the raster itself could be
scaled and rotated by control voltages. Software emulations (vade's v002 Rutt
Etra for Quartz Composer, Felix Turner's WebGL Rutt-Etra-Izer, the Isadora port,
TouchDesigner builds) all became "a grid of vertices displaced by luma, viewed
by a 3D camera"; this plugin is that, in one FFGL effect.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Lines | 8 – 480 | 100 | slider (`FF_TYPE_STANDARD`), rounded where used |
| 1 | Height | 0 – 50 % | 10 | how far a white pixel lifts, % of frame height (at the plane's depth) |
| 2 | Thickness | 0.5 – 12 px | 1.5 | output pixels; below 1 the line stays 1 px and fades |
| 3 | Tilt | 0 – 75 ° | 30 | raster leans back; 0 = face-on, the flat 2D scan look |
| 4 | Rotate | −60 – 60 ° | 0 | turn about the vertical axis |
| 5 | Zoom | 50 – 200 % | 100 | screen-space scale about the centre |
| 6 | Smoothing | 0 – 32 px | 2 | luma averaged along the line (v002's "Z extrude smoothing") |
| 7 | Invert | bool | off | dark parts lift instead of bright |
| 8 | Hidden Lines | Hide / Show | Hide | |
| 9 | Color | White / Source / Luma / Tint | White | Luma = white at the picture's brightness (dark parts fade) |
| 10–13 | Tint Hue/Saturation/Brightness/Alpha | 0 – 1 | phosphor green (0.36, 0.75, 1, 1) | four consecutive HSBA = Arena's single colour swatch |
| 14 | Glow | 0 – 100 % | 30 | half-res Gaussian of the lines, added as light |
| 15 | Background | Black / Clip / Transparent | Black | |
| 16 | Clip Level | 0 – 100 % | 30 | clip brightness behind the lines when Background = Clip |
| 17 | Mix | 0 – 100 % | 100 | against the untouched input |

Ranged params use `AddRangedParam` and speak **real units** (see the Advanced
Output plugins' root CLAUDE.md for the bug that rule came from). Nothing
animates on its own, so there is no Unit / BPM parameter: Arena's own
parameter animation (BPM sync, LFO, envelopes) drives Rotate, Tilt or Height.

## Rendering approach

Four passes per frame, each in its own FBO (attachments set once in
`EnsureBuffers`, never re-attached per frame) except the last. At `Mix 0`
only the last runs:

1. **Luma map** (`lumalines_map.frag`): a Samples × Rows RGBA16F texture, one
   texel per vertex, each the average premultiplied colour of a box: across,
   the gap to the next vertex plus `Smoothing` px either side; up, the whole
   band to the next line. Taps adapt to the box: one per ~2 input px (linear
   filtering averages the pair between), 2–9 across and 2–5 up — 4 × 5 at the
   defaults, 4 × 2 at 480 lines, where the first version always took 9 × 5.
   Samples = one vertex per two output pixels (960 at 1080p), capped at 1024.
2. **Raster** (`lumalines_lines.vert/.frag`), into an RGBA8 texture at the
   host's viewport size plus a 16-bit depth renderbuffer (Hide only; Show uses an FBO without it). **No vertex data:**
   every vertex comes from `gl_VertexID` (an empty VAO is bound because core
   profile refuses a draw without one). The whole raster is **one
   `GL_TRIANGLE_STRIP`**: per row, 2 vertices per sample plus the row's first
   and last vertex repeated, which makes the joins between rows zero-area.
   The first version drew `GL_TRIANGLES` (6 vertices per segment, no index
   buffer, so no vertex reuse) and ran the vertex shader 3× as often.
   - Lines are **quads expanded in screen space**: each vertex projects its
     sample and both neighbours, offsets along the miter of the two segment
     normals (capped at 2.5×) by `Thickness/2 + 1` px. macOS core profile has
     no `glLineWidth > 1`. A `noperspective` edge distance gives a 1 px
     anti-aliased ramp in the fragment shader.
   - **Hidden lines**: pass 0 draws each row's *skirt* (lifted line down to
     the same row lying flat) into depth only, **nearest row first**, so most
     of each skirt lands behind depth already written and is rejected early;
     pass 1 draws the lines farthest first with `LEQUAL` and no depth writes
     (back-to-front "over" blending for Show). Depth is the row index (bottom
     row nearest), not the true z. With Show the depth buffer is not even
     cleared.
3. **Glow**: two 9-tap Gaussian passes (across, up) at half resolution;
   skipped entirely at Glow 0.
4. **Output** (`lumalines_output.frag`) into the host FBO, blending **off**:
   lines over the background, glow added as light, then `Mix` with the input.

The camera (`linemath::Project`, CPU twin of `Project()` in the vertex shader;
change one, change the other): plane x ∈ ±aspect, y ∈ ±1; tilt about X at the
pivot row, then rotate about Y; lift added along the **view's up axis**; 36°
vertical FOV with the camera at the distance where Tilt 0 fills the frame.

## Decisions and traps

- **Lift goes straight up the view, not along the plane's normal.** A normal
  extrude is invisible at Tilt 0 (it only pushes points outward in
  perspective), so the flat 2D look of the hardware — brightness added to the
  vertical deflection — would be unreachable. Lifting along view-up keeps the
  point's depth: it lands exactly above its base on screen, shrinks with
  distance, and makes the skirt a plain vertical strip.
- **Pivot at −0.5** (a quarter of the way up the picture). About the centre,
  tilting pushed the bottom half toward the camera and off the frame; about
  the bottom edge, the picture shrank into the lower half. At −0.5 the default
  frame has the raster's bottom on screen and the top ~17 % free for the lifts.
- **Lines draw half a row nearer than their own skirt.** At exactly the
  skirt's depth the two primitives' interpolated z differs in the last bit,
  and the lower half of every line (which lies over its own skirt) dropped out
  as dark speckles — visible in the first Rotate snapshot. Half a row still
  loses to the next nearer row's skirt, a whole row nearer.
- **Depth = row index.** For any Tilt ≥ 0 and |Rotate| < 90° the rows are
  already in that depth order, and a row depth can never let a line be cut by
  its own lift. The ranges (Tilt 0–75, Rotate ±60) keep inside that.
- **Invert lifts `alpha − luma`, not `1 − luma`**, and Source lines carry the
  clip's alpha: a transparent part of the clip lifts nothing either way.
- **Changing Lines never rebuilds a buffer on the host's thread.** Setters
  only store scalars; the luma map is resized on the render thread when its
  size no longer matches. With no VBO there is nothing else to rebuild, so no
  mutex is needed (unlike the slice plugins' `stateMutex`).
- **Every GL state we touch is saved and restored** by `GLStateGuard`
  (program, VAO, active unit and units 0–2, draw/read FBO, viewport, depth
  test/func/mask, colour mask, blend enable/func/equation, cull, scissor,
  clear colour/depth). The ffglex scoped helpers reset to 0, which is FFGL's
  default but not necessarily what the host had.
- **The output pass disables blending** so `Background = Transparent` really
  reaches the host as transparent.
- **The luma map is RGBA16F**: at large Height an 8-bit map shows 256 terraces.
- Input sampled through `MaxUV`, clamped half a texel inside the picture
  (Difference's padded-texture edge bug).

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_lumalines.cpp` against the real
`LumaLinesPlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound, the picture in a padded power-of-two texture with **yellow padding**
(anything read past MaxUV shows), and **non-default host state** (a program, a
VAO, unit 1 active, a texture on unit 0, depth test `GL_GREATER` with writes
off, blend `SRC_ALPHA, ONE`, a clear colour) that must come back exactly.
306 checks: every uniform location cached at InitGL is valid (not -1, all
38), the unrolled map paths equal to the general loop (`TestMapTapPaths`), LineMath (counts, HSB, the camera), flat lines on black at the
exact rows for 8/20/37 Lines and edge to edge, a white square lifting its
lines by Height, hidden vs shown lines behind a ridge, Invert, transparent
input, Thickness = column coverage sum for 1/3/6/10 px and the 0.5 px fade,
the four colour modes, Tint Alpha 50 % (half the tint on Black, alpha 0.5 on
Transparent), the three backgrounds, Glow, Smoothing, Tilt / Rotate /
Zoom against the CPU camera, Lines changing every frame, Mix 0 bit-exact, host
state, no GL errors, plus the per-pass timing table above. The timing section
checks InitGL, every timed `ProcessOpenGL` (`FF_SUCCESS`) and that the default
output differs from the input and has over 1 % lit pixels (a cleared black
frame fails) at each size; `tools/bench.sh` does the same and
exits non-zero on any failure, so a broken path cannot print a fast time. PNG snapshots of a non-symmetric "face" picture (`s*.png`)
and of the numeric cases (`t*.png`) land in `build/tests/`.

## Performance

**Wall time (2026-12-13), the authoritative numbers.** Measured with a
separate wall-time bench (not in the repo): a fresh instance per setting, 4
rotating moving 8-bit inputs (gradient bands with a bright moving disc and a
dark corner), blocks of 12 frames back to back with `glFinish` after each
block, median of 20 blocks after 4 warm-up blocks, median of 5 rounds
alternating builds in separate processes. ms per frame on the M3 Pro,
submission included; a plain copy pass is 0.16 ms at 1080p, 0.13 at
2048×768, 0.53 at 4K. VRAM = Metal `currentAllocatedSize` after 30 frames
minus before.

| ms per frame | 1920×1080 | 2048×768 | 3840×2160 | VRAM 1080p / 4K |
|---|---|---|---|---|
| **default (100 lines, Hide, Glow 30)** | **0.74** | **0.65** | **2.10** | 17.2 / 65.5 MB |
| 240 lines | 1.15 | 1.04 | 2.65 | 18.2 / 66.5 MB |
| 480 lines | 1.82 | 1.71 | 3.71 | 19.8 / 68.3 MB |
| 480 lines, Show | 1.13 | 1.07 | 2.39 | 15.7 / 51.8 MB |
| default, Glow 0 | 0.60 | 0.54 | 1.54 | 15.1 / 57.5 MB |
| default, Mix 0 | 0.16 | 0.13 | 0.53 | 10.1 / 39.9 MB |

**GL_TIME_ELAPSED timer queries mis-measure on this GPU** (Apple's GL over
Metal): figures from them did not reproduce in wall time, so the earlier
GPU-timer tables and per-pass splits were removed. `tools/bench.sh` (Release
flags, one `GL_TIME_ELAPSED` query per frame; `tools/bench.sh <dir>` links
another folder's `src/` and `shaders/` for before/after) and the
`LUMALINES_PROFILE` per-pass queries of `run_tests.sh` still print timer
figures; treat them as a coarse guard only (the Release bundle has no query
code, checked with `nm`). Benches must use wall time with `glFinish` blocks.

CPU time of the call (GPU drained first, so only driver work is timed):
0.2-0.3 ms, 0.1 ms at Mix 0. It is the driver's submission cost, not ours:
the ~30 `glGet*` of `GLStateGuard` read client-side cached state (no GPU round
trip on macOS GL), and the whole Mix 0 call including the guard is 0.1 ms.

The 2026-12-02 review (look unchanged, all 221 checks green then, snapshots
compared by eye) roughly halved the default and 480-line cost and made Mix 0 a
plain copy, by `GL_TIME_ELAPSED`; the old build was not re-measured in wall
time. What changed: triangle strip instead of triangles; skirts nearest first;
adaptive map taps; one FBO per target; uniform locations looked up once at
InitGL (FFGLShader::Set did 37 `glGetUniformLocation` a frame) and constant
uniforms set once; Mix 0 skips everything but the output pass; depth not
cleared when Show. At 480 lines the skirts are the largest pass.

**4K pass (2026-12-13), output bit-identical** (57 scenario outputs at
1920×1080, 3840×2160 and 2048×768 and all 13 test snapshots compared byte for
byte against the previous build). At 4K every pass is memory- or
latency-bound (1080p mostly fits in the GPU's cache, so 4K costs ~2.8× in
wall time, not 4×). Wall time before (19be531) -> after:
3840×2160 default 2.83 -> 2.10, Glow 0 2.28 -> 1.54, 240 lines 3.19 -> 2.65,
480 lines 4.29 -> 3.71, 480 Show 2.93 -> 2.39, Mix 0 0.78 -> 0.53;
1920×1080 default 0.88 -> 0.74, 480 lines 1.93 -> 1.82, Mix 0 0.22 -> 0.16.
VRAM at 4K 81.5 -> 65.5 MB at the default, 84.2 -> 51.8 MB at 480 Show
(1080p 21.2 -> 17.2 MB). The gains are real in wall time, a little smaller
than the timer query showed.

- **Map taps issued together.** At 4K the map pass spent most of its time
  waiting on one fetch after another. For each TapsV the CPU sends (2..5) a loop with a
  constant bound fetches a column's taps into an array, then sums them in the
  general loop's order. `precise` on the tap positions and the sum pins the
  arithmetic, so the paths agree by the GLSL spec, not by luck of today's
  compiler (without it, other unrolled forms differed by up to 138/255).
  `TestMapTapPaths` renders each TapsV with the unrolled path and with the
  general loop (`generalMapLoopForTests` → uniform `GeneralLoop`) and
  requires the maps and outputs to be equal bit for bit; reversing the sum
  order in the unrolled path makes it fail.
- **16-bit depth** instead of 24: depth is the row index, constant per row;
  at 480 lines rows are ~130 D16 steps apart and a line's bias ~65, so every
  depth test has the same outcome. Half the depth store.
- **Show draws into an FBO without the depth buffer**: depth was not cleared
  there, so the driver loaded and stored it every frame for nothing.
- **Output pass reads only what it uses**: at Mix 0 just the input (bit-exact
  as before), and with Background Black / Transparent at Mix 100 no input
  (`mix( x, colour, 1.0 )` is `colour`, confirmed by the comparison).

Deliberately **not** optimised:

- **Skirt fill.** At 480 lines with Height 10 each skirt is ~50 px tall and
  most of it overlaps the rows in front; nearest-first ordering already turns
  that overlap into early depth rejects. Shortening a skirt saves at most one
  line spacing (any far line sits at or above the next row's flat position),
  and a per-column "floating horizon" prefix-max would be a different
  renderer. A coarser skirt (every other sample) would let far lines peek
  under the peaks of near ones.
- **One vertex per two output pixels.** Coarser shows as straight facets on
  steep edges with Smoothing 0; "invisible" vertices (behind a ridge) are only
  known after the depth pass.
- **RGBA8 lines, full-resolution output pass**: each is a small part of
  the frame and both are needed for the look.
- **`GLStateGuard`'s full save/restore**: measured negligible, and Arena runs
  other effects after us in the same context.

## Overlap with Arena

No built-in Rutt/Etra or luma-extrude effect was found: Resolume's effect
documentation names none and no forum thread mentions one. Effects whose names
suggest scan lines or low resolution (the brief mentions Stripper and LoRez)
are, as far as could be checked, flat 2D image filters, and the 3D-looking
built-ins (e.g. Stingy Sphere) map the clip onto a shape instead of displacing
a raster by brightness. A Wire patch or a third-party FFGL could do it. **Not
verified inside Arena's own effect browser** — the online docs list only a
handful of the 100+ built-ins, so search Arena for "Rutt", "Extrude", "Scan"
and "Line" before relying on this.

## Sources

- v002 Rutt Etra source (inputs Resolution X/Y, Z Extrude, Element Size,
  Draw Mode, Blending, Depth Testing, X/Y/Z rotation…):
  github.com/v002/v002-Rutt-Etra (`v002RuttEtraPlugIn.m`)
- Isadora port (z-extrude, z-translate, wire frame size; "smoothing of the Z
  extrude" existed only in the QC version): troikatronix.com/?p=1494,
  community.troikatronix.com
- Rhizome on Felix Turner's Rutt-Etra-Izer ("z-position of the vertices
  depends on the brightness"; Line Separation): old.rhizome.org/editorial/2011/jun/14/ruttetra
- GPU scanlines from `gl_VertexID` with triangle-expanded thickness because
  drivers ignore wide lines: nas.sr/text/livecoding-scanlines-on-the-gpu
- readymade-ui/rutt-etra (three.js uniforms: displace, multiplier, lineWidth,
  lineOffset, origin) — github.com/readymade-ui/rutt-etra
- Rutt/Etra history: en.wikipedia.org/wiki/Rutt/Etra_Video_Synthesizer,
  videohistoryproject.org/node/6910
