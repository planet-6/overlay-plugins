# Glass: P6 Overlay Glass (`P6GL`)

Makes whatever plays below look like it plays behind glass. Built 2026-12-24 for LED walls
(5 x 2 m, 1280x512), aspect-independent. First release: v1.1.0; v1.1.1 is the first one hardened
for shows (see "Live safety").

## Use in Arena

Drop it into an **empty clip slot on a layer above the videos** (Effect Clip): it then gets the
composite of all layers below (Resolume manual, Effects page). Also works on a group, layer or
composition. Blend mode stays Alpha at 100 % opacity: lower opacity mixes the straight picture over
the refracted one and shows a double image. A normal blend mode cannot do this job: it never moves
or blurs the picture below. Several Effect Clips with different settings = glass presets to trigger.

## How it works

Three passes; the first one normally does not run.

1. `glass_geometry.frag` (**only when a setting that shapes the glass or the picture size changes**):
   traces up to 16 subsamples per pixel front to back through up to two panes. `PaneAt` = layout
   (signed distance, edge normal, box for aligning patterns), `SurfaceAt` = glass type (tilt, shift).
   Reflection and refraction come from the SAME tilt. Writes four textures: where to read the video and
   transmission; reflection angle and strength; rim and a packed code (kind, neighbour, footprint);
   number of the front pane (for Chase).
2. `glass_down.frag` + `glGenerateMipmap`: blur pyramid from half size (13-tap, squared = roughly
   linear light, RGBA16F); smallest level has a short side of at least 4 px.
3. `glass.frag` (every frame): reads the record, 1 to 8 video taps, wide blur, rim, moving lights,
   light per pane (Chase).
   `glass_main.vert` averages the picture once per frame for the room colour.
   `glass_types.glsl` holds the per-glass constants shared by 1 and 3.

Units: picture height = 1, so everything looks the same at 1280x512 and 4K.

Rules worth keeping:
- **Edges:** subsamples are grouped by surface (`gKey`). A pixel stores the average of its LARGEST
  group, that group's share, and the direction of the neighbour holding the other surface;
  `glass.frag` blends the two. Never average shifts across a discontinuity. A new pattern with a hard
  break must add its cell index to `gKey`.
- **Change of shape:** one fast full redraw with 4 subsamples, then the 16-subsample version in 16
  horizontal strips, one per frame, so a triggered clip or a released slider never drops a frame.
- Taps follow the compressed axis and the dispersion fan together, in shuffled order; in matching
  order the antialiasing itself paints colour fringes.
- Reflections scale with the average brightness: black in gives exactly black out (tested), so a
  fade-out below really goes dark.
- Curved glass uses soft single-lobe highlights (`gloss`), widened by `fwidth` so fine ribs do not
  flicker; hard bands draw contour lines.
- Ribs are never narrower than 6 px (LED moire).
- `Five Windows` = A/16 grid, half height 0.390625: matches trigger clips drawn on the same grid.
- Output alpha is 1 on purpose (coverage in Transparent mode): an Effect Clip that let the layers
  below through would show the straight picture over the refracted one. Light Drift is wall-clock
  on purpose: a slow ambient drift, not a rhythm.

## Shape File (layout 12, parameter `Shape File`)

`ShapeFile.cpp` turns an SVG or a PNG (white on black) into a distance field (2048 texels on the long
side: distance to the pane's own edge + pane number) and a box per pane. `ShapePane` in
`glass_geometry.frag` reads it in place of a built-in layout, so every glass type and slider works
unchanged, and the per-frame pass does not know the difference.

- Every SVG element is its own pane, even when it touches another; separate pieces of one element are
  separate panes; holes stay holes; strokes become frames. Colours do not matter. An element covering
  the whole artboard is background and skipped, unless it is the only one. Hidden layers are skipped.
- Not supported by nanosvg: live text (convert to outlines) and `<use>` symbols (expand). The log says so.
- The artboard is fitted whole and centred, never stretched. 5 x 2 m wall: artboard 2560x1024.
- Loading runs on a worker thread (about 0.15 s); it also checks the file once a second, so saving
  in Illustrator updates the wall. A broken or missing file keeps the shape already shown; the
  parameter then reads "Shape File (error)", otherwise "Shape File (<panes>)". No file = Full Wall.
- Edge position comes from the SUM of coverage over 4 texels (`Crossing`), not interpolation:
  interpolation wobbles 0.08 texel on near-horizontal edges and reflections show it as a dashed line.
- `vendor/nanosvg` (zlib licence) has marked changes (`VERSION.txt`): 15 subsamples per scanline instead of 5, and
  limits so that a broken or hostile SVG cannot recurse, loop or fill memory (found by review after v1.1.0).
  Loading also gives up after 30 s (asked inside a shape too) or 32 MB (PNG 256 MB or 100 megapixels), and stops when the effect is removed.
- A file parameter works in Arena on this Mac: LightPassMixer loads its `.lpack` through one.

## Window Width / Window Height

100 = as drawn. Width widens all panes by one percentage and shrinks ALL gaps, side margins included, by
one common factor (`Widen` in `glass_geometry.frag`), so equal gaps stay equal; at least 12 % of every gap
stays. Height grows from the middle up to the full wall. Open Centre: wider panes narrow the opening.
No effect on Full Wall, Portal, Shards and Shape File (edit the file instead): hidden there and ignored in
the geometry key (`HasWindowSize`). Elsewhere it costs a redraw only while it moves (1.3 ms at 1280x512).

## Chase (light per pane, on the beat)

`Chase.cpp` has no OpenGL: beat clock, pane order, patterns. The glass is never recomputed for it: the
geometry pass stores the number of the front pane per pixel (4th target, R16), the CPU computes one
brightness per pane per frame into a 2048x1 table, `glass.frag` multiplies. Sweep, Flow and Ripple are
computed per pixel in `glass.frag`, so light also travels inside a pane.

- Off by default (the user: rhythm is never baked into a look). Patterns: Run, Ping-Pong, Rings, Centre Out,
  Odd / Even, Random, Strobe, Impact (step patterns); Wave, Wave Out, Twinkle, Breathe (waves, whole
  panes); Sweep, Flow, Ripple (per pixel). Waves, Sweep and Impact take 4 steps per cycle.
- `Chase Fade In` / `Chase Decay` in percent of a step. The peak is always ON the beat, fade-in starts before it.
  Decay 0 = lit for the whole step, then off; 400 = tail over four steps. On waves they set the ratio of
  rise to fall; on Sweep the softness of the front and back edge.
- `Off Level` = how far an unlit pane goes dark (100 = black, 0 = video stays and only Flash Light shows), `Flash Light` = extra light coloured by the video (black video
  stays black), `Chase Amount` = strength of the whole effect, `Wave Size` 100 = one wave per wall.
- Picking a pattern or a step length starts it at the first pane on the nearest step; patterns with a cycle of 4
  steps stay on the bar. No Trigger (the user does not need it, removed 2026-12-24).
- The number of panes is counted per layout and from the Shape File, and step patterns run over exactly that
  many. No pattern has an empty step at the end (the user's request): Centre Out goes straight back to the
  middle, Sweep re-enters while it leaves. Tested for 1 to 16 panes.
- Pane numbers exist twice: `PaneIndex` in the shader and `BuiltInOrder` / `ShapeOrder` in C++. A new
  layout needs both; the test "all windows lit = chase off" catches a missing one. Shape File panes are
  ordered left to right, panes above each other share a step, at most 16 columns.
- **Clock:** `SetBeatInfo` (bpm, barPhase, assumed 4 beats per bar). Counts BPM and snaps to barPhase each
  time that moves, so a phase that stops, or comes less often than frames, never freezes the light.
  Everything is a function of the position in beats, so dropped frames never shift the rhythm.
  Three seconds after the first chase it logs one line "Glass: chase clock: ..." with what Arena sends:
  "phase moved on N of M frames" or "host sends NO beat info".
  Confirmed in Arena 2026-12-24: "bpm 120.00, bar phase moved on 225 of 225 frames, 6.00 beats in 3.00 s".
- **No flash limit** (removed 2026-12-24 on the user's request: it silently stretched fast steps, so Strobe ignored
  1/2 and 1/4 beat). Steps down to 1/8 beat: 16 flashes per second at 120 BPM. More than 3 whole-wall flashes per
  second can trigger photosensitive seizures: that call is the operator's. For Strobe and Impact full light takes
  at most a third of the step and Decay 100 ends with the step, so the wall goes dark between flashes.

Cost: under 0.1 ms at 1280x512, 0.1 to 0.3 ms at 3240x1080. One more texture, 2 bytes per pixel.

## Panel

`GlassParam` in `GlassPlugin.h` = panel order: layout, look of the glass, and at the bottom the chase in the
collapsible group "Chase / Strobe" (the user, 2026-12-24: a clear border, opened when needed). This one group is a
deliberate exception to the no-groups rule: everything else stays flat. Append-only from the first commit on,
dropdown entries too; `TestPanel` holds names, ranges, defaults, dropdown entries and the group. Arena saves
values BY NAME and only those that differ from the default (seen in a saved composition), so never
rename a parameter.
`UpdateVisibility` hides what does nothing: Shape File unless that layout is chosen, Window Width / Height where
they have no effect, Rainbow except on Prism (elsewhere it changes 0 to 4 % of the pixels), all chase controls but the pattern while Chase is Off, Wave Size outside waves, Chase
Reverse for patterns without a direction. A hidden parameter keeps its value.

## Speed (M3 Pro, wall ms per frame, TouchDesigner open, 2026-12-24)

| Size | Before | Now | While a shape slider moves |
|---|---|---|---|
| 1280x512 | 1.0 to 1.8 | 0.36 to 0.57 | 1.1 to 1.8 |
| 1920x1080 | 2.7 to 6.3 | 1.0 to 1.6 | |
| 3240x1080 | 3.6 to 8.1 | 1.6 to 2.5 | 4.6 to 7.5 |
| 3840x2160 | 5.8 to 12.5 | 3.4 to 5.3 | |

CPU per call about 0.1 ms on an idle machine. Geometry textures: 26 bytes per pixel: 17 MB at 1280x512, 91 MB
at 3240x1080, 216 MB at 4K, per instance. The mirror texture always has four channels, although only Overlap
and Lens need them: switching its format cost a 0.2 s freeze on the first use of those layouts.

What was measured: the glass shape was 70 to 90 % of the old frame, recomputed 8 times per pixel every
frame although it does not change. The pyramid cost followed the number of passes, not pixels, and was
most of the CPU time. Tried without gain: smaller pyramid format (R11G11B10F), a cheaper first
downsample, skipping black gaps early.

Shape File: 0.3 to 0.7 ms at 1280x512, 1.3 to 2.2 ms at 3240x1080 (11 and 640 panes); longest frame while
a file loads 10.8 ms.

## Live safety (v1.1.1, two reviews and a soak test)

- `WarmUp` draws all passes once at the end of `InitGL` (RGBA8 and RGBA16F target, blend off and on): macOS
  compiles a shader only on its first draw, which froze the picture 0.24 to 0.5 s. Now 2 to 5 ms; `InitGL` takes 0.3 to
  0.4 s instead the first time after a change of macOS or shaders.
- `HostState` puts OpenGL into its default state for our drawing and gives the host's back: colour mask, culling, depth,
  stencil, polygon mode, samplers, unpack state, active unit. The cached geometry would otherwise keep a
  foreign state for good; a leftover `ROW_LENGTH` crashed the upload. It also empties units 0 to 6: the SDK's scoped
  bindings do not, when several are open at once.
- No GPU memory (or a picture above the size limit): one log line, the video goes on WITHOUT glass, a new try
  after 1, 2, 4 and then every 8 s. Never a black wall.
- Parsing the SVG has the same time limit (styles times class names took minutes) and at most 256 MB; one shape has at most
  a million points. Over a limit: "the SVG is too complex", the shape before it stays.
- The loader thread shares only `ShapeLoader` with the effect. No exception leaves it, and a disk that does not answer
  cannot hold up Arena: after 0.05 s the effect goes and the thread ends on its own.
- The shape stays in memory, so a new `InitGL` shows it from the first frame.
- Full light lasts at least one measured frame, so a strobe does not lose flashes at 25 or 30 fps.
- Known and harmless: macOS keeps about 0.8 MB per created and removed instance (compiled shaders of any
  plugin, reproduced with a trivial one). Playback itself does not grow.

## Windows (test build, not yet proven in a real Arena)

- `windows.cmake` builds `Glass.dll` (x64). Everything that differs between the systems is in `src/PlatformMac.cpp` and
  `src/PlatformWin.cpp` (paths, file times, pictures: ImageIO or WIC); the rest is shared.
- The shaders are inside the .dll. Characters outside ASCII (comments) become `?`: some drivers refuse them.
- The C++ runtime is linked in, so no Visual C++ package is needed.
- `.github/workflows/glass-windows.yml` builds with MSVC and runs the same tests on Mesa llvmpipe (no graphics
  card there). It keeps a zip as a build artifact and publishes nothing.
- On a Mac: build with llvm-mingw (`-DP6_GLEW_SOURCE=.../glew.c -DP6_BUILD_TESTS=ON`) and run `glass_tool.exe test` and
  `dll_smoke.exe Glass.dll` under Wine, which uses the real GPU.
- Open until someone tests it: NVIDIA, AMD and Intel drivers, speed, first frame, encoding of the path Arena sends.

## Verify

`tools/run_tests.sh` (all 120 glass x layout pairs: padding never sampled, black stays black; grey
stays grey; ribs follow the slant; no halo in Transparent; geometry not redrawn without a change; tiny
pictures; host GL state; SVG parsing, windows from a file against the built-in ones, live
reload, broken files; beat clock, every chase pattern, order of the panes in every layout, window gaps, panel;
foreign GL state, new InitGL, no GPU memory, dead disk), `tools/run_tests.sh bench`, and `glass_tool render W H Glass=2 Layout=1 "Chase Decay=200"`
(rgba frames stdin to stdout) for looking at real videos.

Quality was compared with a 64-subsample reference over all pairs: ribs are closer to it than the old
8-subsample version (Fine Ribs 29 to 38 dB), frost within about 40 dB.

Tested in Arena by the user on 2026-12-24 (chase and its group on the panel,
beat sync). Still to check there: frame rate with the show's other layers.
