# P6 Overlay Point — the clip as a point cloud (macOS FFGL effect)

Arena name **P6 Overlay Point**, ID **`P6LP`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

A grid of points samples the picture. Each point takes the colour of its cell
and comes **toward the camera by its brightness** (Rec. 709 luma of the
premultiplied input), and a 3D camera looks at the cloud. It can orbit by
itself (Swing or Spin), with the period in frames, seconds or beats. Points are
additive light (a glowing cloud) or depth-tested solid dots (the near side
hides the far side), round, square or soft, with optional glow.

This is the Kinect / LIDAR point-cloud look with no depth sensor, or what a
TouchDesigner "image to point cloud" build does: the TOP's pixels become
instances (TouchDesigner's docs: a pixel in a TOP is one point), and a Math TOP
maps luma to z. Here that build is one FFGL effect.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Density | 16 – 480 | 160 | points across; rows follow the aspect (160 × 90 at 16:9). A slider (`FF_TYPE_STANDARD`), rounded where used |
| 1 | Point Size | 0.5 – 16 px | 4 | output px at the picture's plane, Zoom 100. Grows with perspective. Below 1 the point stays 1 px and fades |
| 2 | Size by Brightness | 0 – 100 % | 50 | diameter × `1 + (sqrt(luma) − 1) × amount`: at 100 the dot's area follows the luma |
| 3 | Shape | Round / Square / Soft | Round | Soft = a Gaussian with sigma = radius / 2 |
| 4 | Depth | 0 – 100 % | 30 | how far a white point comes forward, % of frame height |
| 5 | Invert | bool | off | dark parts come forward instead (`alpha − luma`) |
| 6 | Threshold | 0 – 100 % | 8 | points whose drive (luma, or its inverse) is below this are dropped |
| 7 | Jitter | 0 – 100 % | 0 | fixed random offset per point, % of the grid spacing (twice that along depth). Static: it never crawls |
| 8 | Tilt | −90 – 90 ° | 10 | the cloud leans back (top away); the camera elevation |
| 9 | Rotate | −180 – 180 ° | 0 | turn about the vertical axis, before Tilt. A cloud has no back face |
| 10 | Orbit | Off / Swing / Spin | Swing | Swing: a figure eight, Rotate ± Range, Tilt ± Range/3, through the static view at phase 0 and ½. Spin: a full turn per period |
| 11 | Orbit Period (unit) | 0 – 32 | 8 | one Swing or one turn; 0 = frozen where it is. The label follows Unit |
| 12 | Orbit Range | 0 – 90 ° | 30 | Swing amplitude (Spin ignores it) |
| 13 | Unit | Frames / Seconds / Beats | Seconds | for Orbit Period; Beats = Arena's BPM via `SetBeatInfo` |
| 14 | Zoom | 50 – 300 % | 100 | screen-space scale about the centre (positions and sizes) |
| 15 | FOV | 10 – 90 ° | 40 | vertical field of view. A dolly zoom: the flat picture always fills the frame; FOV only sets how strongly depth reads |
| 16 | Color | Source / White / Tint / Luma | Source | Luma = white at the cell's brightness |
| 17–20 | Tint Hue/Saturation/Brightness/Alpha | 0 – 1 | ice blue (0.55, 0.7, 1, 1) | four consecutive HSBA = Arena's single colour swatch |
| 21 | Blend | Additive / Solid | Additive | Solid = depth test + "over", far points first |
| 22 | Glow | 0 – 100 % | 40 | half-res Gaussian of the points, added as light (×2 at 100) |
| 23 | Background | Black / Clip / Transparent | Black | |
| 24 | Clip Level | 0 – 100 % | 20 | clip brightness behind the points when Background = Clip |
| 25 | Mix | 0 – 100 % | 100 | against the untouched input; 0 is the input bit for bit |

Ranged params use `AddRangedParam` and speak **real units** (the Advanced
Output plugins' root CLAUDE.md has the bug that rule came from). Setters clamp,
NaN keeps the previous value, unknown indices are logged, never `FF_FAIL`.
Tilt, Rotate, Depth etc. are also there for Arena's own animation (BPM sync,
LFO); Orbit exists because a smooth figure-eight camera from one slider is
not something a single Arena LFO gives.

## Rendering approach

Four passes per frame, each into its own FBO (attachments set once in
`EnsureBuffers`) except the last. At `Mix 0` only the last runs.

1. **Point map** (`lumapoints_map.frag`): a Cols × Rows RGBA16F texture, one
   texel per point, each the **average premultiplied colour of its cell** (1–5
   × 1–5 bilinear taps, one per ~2 input px, clamped half a texel inside the
   picture). Averaging, not a centre tap: a detail finer than the grid lights
   its points a little instead of flickering in and out, and the depth it
   drives does not shimmer.
2. **The cloud** (`lumapoints_points.vert/.frag`) into an RGBA8 texture at the
   host's viewport size plus a 24-bit depth renderbuffer, created only the
   first time Solid is drawn (Additive renders into a second FBO with no
   depth attachment). **No vertex data:** `glDrawArraysInstanced( GL_TRIANGLE_STRIP, 0,
   4, cols × rows )` with an empty VAO; `gl_InstanceID` is the cell,
   `gl_VertexID` the quad corner. Each point does one `texelFetch`, is placed
   by the camera, and is expanded **in screen space** to a quad of radius + 1
   px; the fragment shader draws an exact disc / square / Gaussian from a
   `noperspective` pixel offset with a one-pixel anti-aliased rim. Dropped
   points (below Threshold, transparent, behind the near limit) collapse all
   four corners outside the clip volume — a zero-area quad, culled before any
   fragment runs.
3. **Glow**: two 9-tap Gaussian passes (across, up) at half resolution,
   skipped at Glow 0 (copied from LumaLines).
4. **Output** (`lumapoints_output.frag`) into the host FBO, blending off:
   points over the background, glow added, premultiplied clamp, then Mix.

The camera (`pointmath::Project`, CPU twin of the vertex shader; change one,
change the other): plane x ∈ ±aspect, y ∈ ±1, z = drive × Depth × 2 toward the
camera; Rotate about Y, then Tilt about X, both about the picture's centre;
camera at distance `focal = 1 / tan(FOV/2)`, so Depth 0 at Zoom 100 fills the
frame exactly at any FOV. Point size is multiplied by `focal / w × Zoom`.

The orbit clock is **accumulated** (`phase += frame / period`, wrapped to
[0, 1)), so dragging the period or switching Unit changes speed from that
frame on and never jumps the camera (Displace's pattern). Each frame step is
capped at 0.25 s (a hitch must not fling the camera), the first frame of an
instance takes no step in any Unit, and the clock runs at Mix 0 too.

## Decisions and traps

- **Depth is along the plane's normal, toward the camera** — not straight up
  the view as LumaLines lifts its lines. A point cloud is a relief: face on,
  depth shows only as perspective (bright parts slightly larger and further
  out from the centre), and the relief appears as the camera orbits. That is
  why the default Orbit is Swing: a static face-on cloud reads as an LED wall.
- **Quads, not `GL_POINTS`.** `gl_PointSize` is capped by the driver (the cap
  differs between GPUs) and macOS core profile needs `GL_PROGRAM_POINT_SIZE`
  state; a screen-space quad has no cap and gives the fragment shader an exact
  pixel offset for the anti-aliased rim. Arena's own Point Grid does the same
  (its vertex shader offsets each corner by `PointSize / RenderSize`).
- **Solid needs `discard` below ~0 coverage.** The quad's corners lie outside
  the disc; without the discard they write depth and punch square holes into
  the points behind. With it, anti-aliased rims can still hide a sliver of a
  farther point drawn later, so the grid is walked **far points first**
  (`pointmath::FarFirst`: the axis along which depth changes most is the outer
  loop, started from its far end; uniforms `ColumnsMajor/FlipX/FlipY`). The
  depth test then only has to fix what the grid order cannot know (relief).
  Tested: white | grey stripe boundaries stay white whichever is drawn first.
- **Depth in Solid is linear in w** over a range that holds the whole cloud at
  any orbit. All four corners of a quad share their w, so there is nothing
  perspective-correct to get wrong, and 24 bits over that range is far finer
  than one point.
- **Additive points can sum past 1**; the output clamps and keeps premultiplied
  rgb ≤ alpha, and glow brings its own alpha over a transparent background
  (LumaLines' rule).
- **Point Size is in output pixels**, like LumaLines' Thickness, so the look
  depends on the composition size: the defaults (160 across, 4 px) were tuned
  on 1920 × 1080, where the dots are 12 px apart. At 960 × 540 the same
  settings are twice as dense. Density is per frame width, so it is not.
- **Jitter is a fixed hash** (Dave Hoskins' "hash without sine", MIT) of the
  cell, not noise in time: a scanner look without the grid, and no crawl.
  Its depth component is the big one visually: ±0.6 spacing of depth moves a
  point near the frame edge by ~5 px.
- **Invert drives `alpha − luma`, not `1 − luma`**: a transparent part of the
  clip has neither and stays dropped either way.
- **Density never rebuilds a buffer on the host's thread.** Setters only store
  scalars; the point map is resized on the render thread when its size no
  longer matches; there is no VBO. No mutex needed (unlike the slice plugins'
  `stateMutex`). `ProcessOpenGL` reads every parameter once into a local.
- **Every GL state we touch is saved and restored** by `GLStateGuard` (copied
  from LumaLines): program, VAO, active unit and units 0–2, draw/read FBO,
  viewport, depth test/func/mask, colour mask, blend enable/func/equation,
  cull, scissor, clear colour/depth. It also turns off a host's culling: the
  test host enables `GL_CULL_FACE` with front culling, which would cut quads.
- **Every sampler has a real texture bound**, also at Glow 0 and Mix 0 (Apple's
  "unloadable texture" slow path).
- **Mix 0 returns the input through an early `return` in the shader**, not
  through `mix( source, colour, 0 )`, so no arithmetic touches it; only the
  output pass runs.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_lumapoints.cpp` against the real
`LumaPointsPlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound, the picture in a padded power-of-two texture with **yellow
padding**, **non-default host state** (a program, a VAO, unit 1 active, a
texture on unit 0, depth test `GL_GREATER` with writes off, blend
`SRC_ALPHA, ONE`, front-face culling, a clear colour) that must come back
exactly, and time driven through `SetClockForTests`. **293 checks**, all green:

- Every uniform location cached at InitGL is valid (not -1, all 40).
- PointMath: grid counts, cell centres, FOV/focal, the camera (depth doubles
  distance and size at FOV 90 / Depth 25; side view turns depth into a
  sideways offset; near-plane drop), far-first order agrees with `Project`,
  colour, Size by Brightness, Unit / BPM sanitiser / phase step / wrap / Swing
  and Spin angles.
- Parameters: every default and declared default (past the 0..1 clamp), types
  (sliders, options, HSBA, boolean), ranges, "Orbit Period (seconds / beats /
  frames)" labels, clamping, NaN, unknown float and text indices.
- Grid: 32 × 18 points at 10 px, every centre within 0.05 px; 47 × 26 for an
  odd count; edge points read the picture, not the padding.
- Point size: disc coverage sums to π d² / 4 within 3 % for 3/6/10/16 px, the
  row chord matches, Square = d², Soft is a Gaussian, 0.5 px fades.
- Size by Brightness at luma 0.25 halves the diameter.
- Threshold 20 % drops 0.1-grey points, 5 % keeps them.
- A white square comes forward: every one of its 36 points lands where
  `pointmath::Project` says (≤ 0.15 px face on; also at Rotate 90 / −35, Tilt
  25), its area grows by exactly scale²; side on, the flat picture is a line
  through the centre and the square stands out of it with nothing between;
  Invert keeps the square on the flat grid and moves the black outward.
- Transparent input draws nothing; Transparent background is alpha 0.
- Colour modes (Source, Luma, Tint; Tint Alpha 50 % gives half the tint on
  Black and alpha 0.5 on Transparent), Clip background at 50 %, Glow lights the
  gaps, Additive overlap adds up, Solid stays ≤ the source and the near point
  wins at both stripe boundaries, Jitter moves points and is identical frame
  to frame, Zoom 200 doubles position and size, Density changing every frame.
- Orbit timing through the real plugin: a quarter of 4 s after 1 s at 30, 60
  and 144 fps; Beats at 120 and 60 BPM at two frame rates (and a NaN BPM reads
  as 120); Frames ignore time; Period 0 freezes; a 30 s hitch moves 0.25 s;
  changing the period or the Unit changes the next step only; Swing at a
  quarter period renders the same pixels as Orbit Off with Rotate + Range;
  Spin at a quarter turn shows the picture edge on; the clock runs at Mix 0.
- Mix 0 is the premultiplied input bit for bit, with a varying alpha.
- Host state restored after every frame, no GL errors.
- Timing (also in `tools/bench.sh`): InitGL, every timed `ProcessOpenGL`
  returns `FF_SUCCESS`, and the default output differs from the input and has
  over 1 % lit pixels (a cleared black frame fails) at each size, so a failing or bypassed path cannot pass as a fast one.

PNG snapshots of the non-symmetric "face" picture land in `build/tests/`:
`s0_input_mix0.png` (the input), `s1_default_phase0..3.png` (the defaults at
four points of the swing, 960 × 540), `s2_solid_turned.png`,
`s3_tint_soft_jitter.png`, `s4_side_view.png`, `s5_invert_clipbg.png`,
`s6_dense_threshold.png`, `s7_1080p.png` (defaults at 1920 × 1080, Rotate 22),
and the numeric cases `t1`–`t7`. `test_lumapoints look out.png 0=160 9=22 …`
renders one 1080p frame with any parameters (index=value) for look
development.

## Performance

**Wall time (2026-12-13), the authoritative numbers.** Measured with a
separate wall-time bench (not in the repo): a fresh instance per setting, 4
rotating moving 8-bit inputs (gradient bands with a bright moving disc and a
dark corner), blocks of 12 frames back to back with `glFinish` after each
block, median of 20 blocks after 4 warm-up blocks, median of 5 rounds
alternating builds in separate processes. ms per frame on the M3 Pro,
submission included; Mix 0 is exactly one full-frame copy pass (0.16 ms at
1080p, 0.13 at 2048×768, 0.53 at 4K). VRAM = Metal `currentAllocatedSize`
after 30 frames minus before.

| ms per frame | 1920×1080 | 2048×768 | 3840×2160 | VRAM 1080p / 4K |
|---|---|---|---|---|
| Mix 0 (= plain copy) | 0.16 | 0.13 | 0.53 | 10.1 / 39.9 MB |
| **defaults** (160 across, Glow 40) | **0.56** | **0.41** | **1.71** | 12.3 / 48.2 MB |
| defaults, Glow 0 | 0.42 | 0.31 | 1.13 | 10.2 / 40.0 MB |
| Solid | 0.57 | 0.43 | 1.74 | 20.4 / 80.6 MB |
| 480 across | 0.94 | 0.71 | 2.11 | 13.3 / 49.2 MB |
| 480 across, size 6, Solid | 0.99 | 0.75 | 2.22 | 21.4 / 81.6 MB |
| 160 across, size 16 Soft | 0.78 | 0.55 | 1.77 | 12.3 / 48.2 MB |

**GL_TIME_ELAPSED timer queries mis-measure on this GPU** (Apple's GL over
Metal), so the earlier GPU-timer columns were removed. `tools/bench.sh`
(Release flags, no `LUMAPOINTS_PROFILE`; the bundle has no query code:
`nm -u` shows no `glBeginQuery`, `glFinish`, `glReadPixels` or mipmap calls;
`tools/bench.sh [other-root] [WxH ...]` takes sizes and an older copy for
before/after) still prints `GL_TIME_ELAPSED` next to its wall-clock column;
use the wall-clock column, and treat the suite's printed timer times as a
coarse guard only. Benches must use wall time with `glFinish` blocks.

**Trap: Apple's GL timer queries do not split per pass.** The per-pass
profile (`run_tests.sh` defines `LUMAPOINTS_PROFILE`, which wraps each pass
in its own stalling query) reports the point pass as **0.000 ms** and puts
most of the frame on the tiny map pass: the tile-based GPU runs a pass's work
when the render target changes, so time lands on the wrong query. Never use
per-pass timer numbers as an absolute.

Glow costs ~0.14 ms at 1080p and ~0.58 at 4K (defaults minus Glow 0). 480
across (130 k instances of 4 vertices) is the expensive case: tiny instanced
draws are inefficient on this GPU. A single `GL_TRIANGLES` draw of 6 vertices
per point from `gl_VertexID` would be the next thing to try if a show needs
480 across cheaper; it was not needed for the defaults.

**4K pass (2026-12-13), output bit-identical** (39 scenario outputs at
1920×1080, 3840×2160 and 2048×768, and all 18 test snapshots, compared byte
for byte with the previous build). At 4K every full-frame pass is
memory-bound, so the wins are bytes not moved:

- **Additive draws into an FBO without depth.** The depth attachment was not
  cleared in Additive, so the driver loaded and stored it every frame
  (2 × 33 MB at 4K).
- **The depth buffer exists only once Solid is used** (kept afterwards, so
  toggling Blend never reallocates): 4K VRAM 80.6 -> 48.2 MB at the default
  (1080p 20.4 -> 12.3 MB). `TestDepthOnlyForSolid` checks Additive allocates
  none and Solid after Additive equals a fresh Solid instance bit for bit.
- **The output pass reads the input only when it is in the result**
  (Background Clip or Mix < 100 %).

Wall time before (19be531) -> after: 3840×2160 defaults 1.96 -> 1.71,
Glow 0 1.40 -> 1.13, Solid 1.99 -> 1.74 (input skip and Additive FBO
change), 480 across 2.35 -> 2.11; 1920×1080 defaults 0.64 -> 0.56, Glow 0
0.48 -> 0.42. Real in wall time, about the size the timer query showed.
Tried and dropped: issuing the point map's five vertical taps
together (LumaLines' 4K win): bit-identical, but no measurable gain here
(160 × 90 map texels, not 1024 × 100).

## Overlap with Arena

Checked by grepping the strings of Arena 7.24's binary
(`/Applications/Resolume Arena/Arena.app/Contents/MacOS/Arena`), **not inside
Arena's own effect browser**:

- **Point Grid** ("Creates grid of points in 3D") is the closest: a grid of
  round, soft-edged dots (`PointSize`, `Smooth Start`) drawn as screen-space
  quads, each coloured by sampling the clip, in a 3D view. Its shaders contain
  **no brightness-driven displacement** (the vertex shader takes its position
  from a vertex buffer and only offsets corners; no texture read), so as far
  as the strings show it is a flat dot grid you can turn, not a relief.
  P6 Overlay Point adds: depth by luma (and Invert), Threshold, Size by
  Brightness, Jitter, Solid depth-tested dots, auto-orbit in beats, glow.
  **Load Point Grid next to it in Arena** — if Point Grid already has a
  luma/extrude control in its panel, that is the overlap to weigh.
- **Particle System** ("Creates a particle system using the content as base
  image"; Spawn Mode, Show Image) — particles spawned from the clip, moving;
  not a static cloud shaped by brightness.
- **Terrain** ("Uses your content for terrain generation, similar to the Line
  Scape source") — luma displacement as a surface (the LumaLines overlap), not
  points.
- **Stingy Sphere** ("Sphere with spikes based on luminance") — luma
  extrusion on a sphere mesh.

Third-party: Resolume's footage store sells "Plexus"-style point/line loops
(e.g. HybridVisuals' Plexus with an FFGL plugin, Luminator's LuPoint — footage,
not an effect); neither is a luma point cloud of the live clip.

## Sources

- TouchDesigner, Point Clouds (a TOP pixel is one point; render point clouds
  straight from TOPs as instances): docs.derivative.ca/Point_Cloud
- TouchDesigner palette `depthProjection` (depth map → point cloud, Z Depth
  mode) and `pointRender` (Point Size; Set Vertex Colors, white when off):
  derivative.ca/UserGuide/Palette:depthProjection, docs.derivative.ca/Palette:pointRender
- Kinect depth point cloud with GLSL Gaussian splats (TOP to CHOP, instanced
  points, soft splats): derivative.ca/community-post/wip-live-streamdiffusion-…-kinect-depth-point-cloud-glsl-mat-splats/72899
- Instancing with TOPs (Derivative curriculum):
  learn.derivative.ca/courses/200-intermediate/lessons/201-converting-data-types-and-instancing/topic/instancing-with-tops/
- Anti-aliased round points: rubendv.github.io/posts/fwidth/ (fwidth-width
  rim), Blender's smooth round point shaders
  (projects.blender.org/archive/blender-archive/commit/25e4dc45e5…), three.js
  forum "GL_POINT_SMOOTH equivalent" (discourse.threejs.org/t/26353). Here the
  rim is a fixed 1 px ramp on an exact pixel offset, which a screen-space quad
  gives for free (LumaLines' line edge).
- Hash without sine, Dave Hoskins, MIT licence: shadertoy.com/view/4djSRW
  (GPL-3 compatible; used for Jitter).
- Arena built-ins: strings of the Arena 7.24 binary (above); Resolume forum /
  footage pages for Plexus and LuPoint (resolume.com/footage/Plexus,
  resolume.com/footage/lupoint).

## What to test in Arena

1. Add it to a clip with a face or bright subject: it should swing slowly
   (8 s figure eight) with the bright parts standing out toward you. Remove
   and re-add after any shader edit.
2. Unit = Beats, Orbit Period 4, Spin: one full turn per bar at the
   composition BPM; drag the period mid-turn — the speed changes, the camera
   does not jump.
3. Density 480 / Point Size 1.5 vs Density 60 / Point Size 12, Shape Soft:
   check frame rate on the real composition size (numbers above are 1080p).
4. Blend Solid with Rotate ~40: the near relief must hide what is behind it,
   with no square holes or dark rims.
5. Background Transparent on a layer over another: only the dots should show;
   Background Clip at 20 % keeps the clip faintly behind.
6. Load Arena's **Point Grid** next to it and note whether it has any
   depth-by-brightness control (see "Overlap with Arena").
