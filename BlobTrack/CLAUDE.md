# P6 Overlay Blobs — the TouchDesigner blob-tracking overlay (macOS FFGL effect)

Arena name **P6 Overlay Blobs**, ID **`P6BT`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

The "blob tracking" look of TouchDesigner visuals: thin boxes, corner
brackets, circles or gun-sights follow the bright (or moving, or coloured, or
dark) parts of the clip; thin lines connect them; small pixel-font labels give
each one an ID, its coordinates or its size. Everything sits over the clip, a
dimmed clip, black or nothing (Transparent). Optionally each box is tinted or
shows the clip inverted inside it.

In TouchDesigner this is a Blob Track TOP on a shrunk, blurred, thresholded
copy of the video, its Info DAT feeding instanced rectangles, lines and Text
TOPs. Here it is one effect.

## Pipeline

Per frame, in `ProcessOpenGL`:

1. **CPU, first** — take the newest *finished* readback (see 3), label it,
   filter it, update the tracker; then glide every box toward its target and
   age the lost ones (`Tracker::Advance`, every frame, readback or not).
2. **GPU, two tiny passes** (`blobtrack_value.frag`, `blobtrack_mask.frag`):
   - **value grid**, 2 × the mask (320 × 180 for 16:9): each sub-cell averages
     the input under it (1–4 taps per axis, linear filtering, every tap clamped
     inside the picture) into one number per Source (`R16F`). Its second
     output (MRT) is the motion background, ping-ponged between two `R16F`
     textures.
   - **coverage mask**, 160 × (160 × H/W) cells, `R8`: each cell = four
     sub-cells, each blurred by Softness, then a narrow soft threshold; the
     byte is the fraction above it.
3. **Asynchronous readback** — `glReadPixels` from *our* mask FBO into one of
   **three pixel-pack buffers**, then `glFenceSync`. Next frame (step 1) the
   newest pending fence is polled with `glClientWaitSync( …, 0 )` (the flush
   bit on the first poll only); only a signalled buffer is mapped. Older
   pending ones are dropped as superseded. If all three are in flight the
   frame is simply not read (`skipped`). Nothing ever waits.
4. **CPU** (`BlobMath`): two-pass union-find labelling (8-connected),
   sub-cell boxes from the coverage, Min/Max Size, the Max Blobs largest,
   greedy nearest-neighbour matching, then `BuildOverlay` → one 32-byte
   instance per box edge / ring / connection / glyph / fill.
5. **GPU overlay** — one `glDrawArraysInstanced` (4-vertex strip per mark,
   `blobtrack_overlay.vert/.frag`) into an output-sized `RGBA8` (`RG8` with Labels None) coverage
   buffer with **`GL_MAX` blending**: R = lines + text, G = fill, B = the dark
   halo round the text.
6. **Output** (`blobtrack_output.frag`) into the host FBO, blending off:
   background, fill, halo, lines/text in the one colour, then Mix.

**Latency: the boxes describe the picture one frame ago** (two at worst, when
the GPU runs behind) — the same trade TouchDesigner's Blob Track TOP offers
as "Download Type: Next Frame (Fast)". At 60 fps a blob crossing the 1080p
frame in two seconds is drawn ~16 px behind; Smoothing adds a little on top
(see below). Not compensated by prediction: a predicted box overshoots every
time a blob stops, which looks worse than a box that is one frame late.

## Parameters (append-only: panel position = index; every option list too)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Source | Brightness / Motion / Color / Darkness | Brightness | what counts as "blob" |
| 1 | Threshold | 0 – 1 | 0.5 | of the Source value (Motion: of 4 × the luma change) |
| 2 | Softness | 0 – 4 cells | 1 | blur before the threshold; a cell is 12 px at 1080p |
| 3 | Key Hue | 0 – 360 ° | 0 (red) | Color only (hidden otherwise); full weight ±30 °, none past ±60 ° |
| 4 | Adapt (unit) | 0 – 8 | 1 | Motion only (hidden otherwise): background 99 % caught up after this; 0 = plain frame difference |
| 5 | Min Size | 0 – 20 % | 2 | side of the equal-area square, % of frame **height** |
| 6 | Max Size | 5 – 100 % | 60 | same measure; drops the "whole frame is one blob" case |
| 7 | Max Blobs | 1 – 64 | 16 | slider, rounded; the largest are kept |
| 8 | Max Move | 1 – 50 % | 20 | farthest a blob may move between two readbacks and keep its ID, % of height |
| 9 | Smoothing (unit) | 0 – 2 | 0.05 | adaptive (see Decisions); 0 = boxes snap |
| 10 | Linger (unit) | 0 – 4 | 0.3 | a lost blob keeps its box and ID, fading, this long; revived if it comes back in reach |
| 11 | Unit | Frames / Seconds / Beats | Seconds | for Adapt, Smoothing, Linger; labels follow |
| 12 | Style | Box / Corners / Circle / Crosshair | Box | |
| 13 | Fill | None / Tint / Invert | None | inside each box: the colour at 25 %, or the clip inverted |
| 14 | Lines | None / Nearest / All / Chain | Nearest | centre to centre; Chain follows the IDs |
| 15 | Labels | None / ID / Coordinates / Size / All | ID | "ID 12" / "512,300" (px from top-left) / "120x80" / all three |
| 16–19 | Color Hue/Saturation/Brightness/Alpha | 0 – 1 | white (0, 0, 1, 1) | four consecutive HSBA = Arena's single colour swatch |
| 20 | Line Width | 0.5 – 8 px | 2 | output pixels; below 1 the line stays 1 px and fades |
| 21 | Font Size | 1 – 6 | 2 | one font pixel = this many output pixels, rounded (crisp only at whole numbers) |
| 22 | Background | Clip / Dimmed / Black / Transparent | Clip | Dimmed = the clip at 30 % |
| 23 | Mix | 0 – 100 % | 100 | last; 0 returns the input bit-exact and skips all work |

Ranged params use `AddRangedParam` and speak **real units** (Advanced Output
plugins' root CLAUDE.md for the bug that rule came from). Counts are
`FF_TYPE_STANDARD` sliders. BPM comes from the SDK's `bpm` through
`SanitizeBpm`.

## Decisions and traps

- **Readback without a stall is the whole design.** A synchronous
  `glReadPixels` of the current frame waits for the GPU to finish everything
  queued — milliseconds, in Arena's render thread. The PBO ring + zero-timeout
  fence poll costs one frame of latency instead. The test proves it: the
  plugin's translation unit is compiled with `tools/gl_spy.h` force-included
  (test build only; the bundle is unchanged), which counts every
  `glReadPixels` (must have a pack buffer bound and a non-zero read FBO),
  every `glClientWaitSync` (timeout must be 0), and any `glFinish`,
  `glWaitSync`, query read or `glGetTexImage` (must be none). `nm` on the
  Release bundle: no `glFinish`, no query reads.
- **Poll before issuing.** Polling this frame's own fence would only ever say
  "not yet" and cost a flush. Polling last frame's first makes the latency a
  clean one frame whenever the GPU keeps up.
- **The mask is 160 cells wide whatever the input**, as many rows as keep the
  cells square. Blob tracking needs shape, not detail (the TouchDesigner
  advice is to shrink hard); 14 400 cells label in a few microseconds.
- **Coverage, not 0/1.** At 12 px per cell a binary mask makes every box edge
  jump in 12 px steps. Each cell stores the fraction of its four sub-cells
  above the threshold; a partly covered edge cell puts the box edge `cov`
  into the cell, from the blob's side. A blob one partial cell wide has no
  "blob's side" (the rule crosses its own edges), so it is centred on the
  cell with the coverage as its width. A cell joins a blob from coverage
  64/255 up, so a soft edge that only grazes a cell does not glue two blobs.
- **Blur before the threshold** (Softness), the "blur, threshold" advice of
  every blob-tracking tutorial: specks fall under it, a ragged shape stays one
  blob.
- **Inputs are padded and premultiplied.** Every value tap is clamped half a
  texel inside the picture (Difference's edge trap). The test pads the input
  texture with bright **yellow**: any leak would show up as a blob along the
  edge, and none does. Brightness is the luma of the premultiplied colour, so
  transparent counts as dark; Darkness is `alpha − luma`, so transparent is
  not "dark" either; Color un-premultiplies before taking the hue.
- **Motion is background subtraction**, not frame difference: a running
  average (`Adapt`, 99 % after that time, frame-rate independent through
  `KeepFactor`) that a change is measured against — the TD Blob Track TOP's
  own method, with the background learned instead of given. A frame
  difference only lights the leading and trailing edge of a moving shape and
  its size depends on the frame rate. Adapt 0 still gives the frame
  difference for those who want it. The background is `R16F`: at long Adapt
  the per-frame step is below 8-bit resolution.
- **Greedy matching, not Hungarian.** All (track, blob) pairs inside Max Move
  are sorted by distance and taken shortest first. With a distance gate and
  blobs that move a fraction of their size per frame the two agree; greedy
  needs no cost matrix and is O(n² log n). When they disagree (two blobs
  crossing) neither knows which is which anyway. Tie-breaks are by index, so
  the result is deterministic.
- **IDs count up and are never reused** (like the Blob Track TOP: "the blob ID
  increases for every new blob"), wrapping at 9999 so a label never grows past
  four digits. A gap > 0.5 s (layer stopped, column switched), a mask-size
  change or Mix 0 resets the tracker: IDs start at 1 again.
- **Smoothing is adaptive and integrated exactly.** Plain exponential
  smoothing trails a moving blob by speed × Smoothing (≈ 50 px at 0.1 s for a
  fast blob at 1080p, clearly visible in the first snapshots). The box instead
  obeys `d' = −d (1 + d/k) / Smoothing`, k = 0.01 frame heights (about one
  cell): full smoothing for sub-cell jitter, much less for a real move (the
  idea of the 1€ filter, in its simplest form). Stepped per frame, that
  equation gave a 30 fps box **four times** less lag than a 120 fps one; it
  has a closed form (`u/(1+u)` decays as `exp(−t/Smoothing)`, u = d/k), which
  is what `AdaptiveRemaining` uses, so it is frame-rate independent (tested
  at 30 and 120 fps to 1e-4). Position and size adapt separately.
- **Axis-aligned edges snap to the pixel grid**: a 1 px line centred on a
  pixel edge is two grey pixels, not one white one. Odd widths sit on pixel
  centres, even widths on pixel edges. Hence the default of 2 px (1.5 snapped
  into two 75 % pixels).
- **`GL_MAX` into a coverage buffer, colour applied once.** With "over"
  blending, the corners of a box, a connection crossing a box, and every
  faded (lingering) mark are drawn twice where they overlap and light up.
  MAX keeps the brightest coverage per pixel. Box fill, line coverage and the
  text halo are three channels of the same buffer.
- **Labels have a one-font-pixel dark halo** (80 % black, own alpha): white
  text over a white blob was invisible in the first snapshots ("ID 3" over the
  bouncing square). The label sits above the box's top-left corner, below the
  box when there is no room, and is kept inside the frame.
- **The font is our own**: 5 × 7, authored as `'#'` strings in
  `src/BlobFont.cpp` (digits, A–Z, `x`, `. , : - + = # % ( ) /`), uploaded as
  a 768 × 8 `R8` atlas at `InitGL`, read with `texelFetch`. No font file, no
  licence question. Lower-case letters other than `x` have no glyph.
- **Threads:** every setter stores a scalar (and flags a host event for the
  relabelled/hidden sliders, like the other effects). The blob list, tracker,
  instances and every GL object belong to the render thread and are only
  touched in `ProcessOpenGL` / `InitGL` / `DeInitGL`, so no mutex is needed
  (unlike the slice plugins' `stateMutex`, whose setters rebuild containers).
- **No per-frame allocation:** the labeller reserves its worst case (every
  cell a provisional label; one blob per 2 × 2 block) once per mask size, the
  tracker reserves 128 tracks and their pairs, the instance vector 16 384
  instances (64 blobs with All lines, Crosshair and three-line labels fit).
  The instance upload is `glBufferData` orphan-and-fill, so the driver never
  waits for last frame's draw.
- **Every GL state touched is saved and restored** once per frame
  (`GLStateGuard`, LumaLines' plus the pixel-pack buffer, pack alignment and
  array buffer). Every sampler is bound to a real texture in every pass (Apple's
  GL takes a slower path for a sampler left on 0). Uniform locations are cached
  at `InitGL`, sampler units set once; each target has its own FBO with
  attachments, draw buffers and read buffer set once.
- **Linger counts from the first frame a blob is missing in a readback**, so in
  Frames it is Linger + 1 render frames after the shape left the picture (the
  readback latency). Unit = Frames gives the same 0–2 / 0–4 ranges in frames,
  which is short; that is the same compromise as Difference's Decay.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_blobtrack.cpp` against `BlobMath`,
`BlobFont` and the real `BlobTrackPlugin` (spied, see above) and its real
shaders in an offscreen CGL 4.1 context: a host FBO bound, the picture in a
padded power-of-two texture with yellow padding, non-default host GL state
(program, VAO, array buffer, pack alignment 8, unit 1 active, a texture on
unit 0, depth test, blend `SRC_ALPHA, ONE`, a clear colour) that must come back
exactly, time driven by hand. **303 checks**, 0 failures:

- time units, BPM, smoothing composition, KeepFactor at 24/60/144 fps, reset;
- labelling: exact boxes and centroids, both diagonals, U and comb shapes
  (late merges), the on-level, sub-cell edges, a lone partial cell, **200
  random masks against a flood-fill reference**, no reallocation when warm;
- Min/Max Size, Max Blobs keeps the largest;
- tracker: IDs persist over 120 updates of three moving blobs, revival within
  Linger, release after exactly 18 frames (0.3 s), released IDs not reused,
  Linger 0, a jump past Max Move is a new ID, greedy takes the nearest pair,
  adaptive smoothing (jitter ≈ exp, real moves followed, 30 = 120 fps), snap,
  the 128-track cap, reset;
- label strings, glyph coverage and distinctness, overlay instance counts per
  style / lines / labels / fill, lingering fade, the instance cap, label
  placement;
- the plugin: frame 1 tracks nothing (readback just started), frame 2 has two
  boxes at the squares' centres (±1 px) and sizes (±2.5 px), **latency
  exactly one frame**, box edges drawn at the squares' edges; IDs stable over
  40 frames of movement with the box one frame behind; linger and release;
  Linger in Frames and in Beats at 120 BPM; the label rendered **pixel for
  pixel** against the font; the halo; Chain line and Circle ring; Fill Invert,
  Dimmed, Transparent alpha, a red colour; Darkness, Color (key hue picks red,
  then green), Motion (a still square is absorbed, a moving one tracked); Min
  Size and Max Blobs; a 2 s gap resets IDs; **Mix 0 bit-exact** and with no
  readback issued; the no-stall spy checks; host state; no GL errors;
- readback failures are counted and logged, not silent: the spy injects a
  null `glMapBufferRange` (counted in `mapFailures`, not in `consumed`) and a
  null `glFenceSync` (counted in `fenceFailures`, not in `issued`), each
  logged once; the counter log is one "health" line ~10 s after start, then
  silence while healthy (22 s checked), a "periodic" line once a problem
  counter changes (an injected map failure), and a `DeInitGL` line; after
  `DeInitGL` + `InitGL` on the same instance the health line comes again, and
  the pending readback `DeInitGL` drops is counted in `resetDiscards` (not
  `discarded`) and logs nothing;
- the log is not spammed by a GPU that runs behind: the spy's
  `notReadyEveryN` makes every Nth frame's fence polls say "not yet". Mix
  strobing 4 frames on / 4 off for 40 s on a healthy GPU (~300 reset
  discards) stays silent, and so does the same strobe with the spy's
  `fenceLatencyFrames` = 2 (a GPU steadily two frames behind: the first frame
  after each reset finds its one readback not ready, counted in
  `notReadyAfterReset`; readbacks still arrive with latency 2, and with Mix
  held up that GPU gives no not-ready at all); every 20th frame late (5 %, 30 s) stays silent;
  every 2nd (50 %, the older readback superseded in `discarded` every other
  frame) logs one "periodic" line, the next 60 s later, the next 600 s after
  that (checked at 50, 85, 655 and 685 s); after 10 min healthy an injected
  map failure logs in the next window, and a second one 70 s later logs too
  (the gap really went back to 10 s, then 60 s; with the reset removed it
  stays at 600 s and that check fails);
- BPM: with Unit = Beats and no `SetBeatInfo` the plugin warns once after 120
  frames that it runs on the 120 BPM fallback; the first `SetBeatInfo` is
  logged once with the value used. The test captures the host log through
  `FFGLLog::SetLogCallback`.

PNG snapshots land in `build/tests/`: `t1_*`/`t2_*` for the numeric cases and
`s_<look>_f12/f32/f50.png` of a non-symmetric moving scene (a big disc on a
Lissajous path, a sliding bar, a bouncing square, a fourth disc that appears at
frame 20 and leaves after 45, a grey bar under the threshold) in four looks:
defaults; Corners + All lines + Coordinates on Dimmed; Circle + Chain + Size on
Black; Crosshair + Fill Invert + All labels at Font Size 1. `s_input_f32.png`
is the scene itself.

## Performance

**Wall time (2026-12-13), the authoritative numbers.** Measured with a
separate wall-time bench (not in the repo): a fresh instance per setting, 4
rotating moving 8-bit inputs (gradient bands with a bright moving disc and a
dark corner), blocks of 12 frames back to back with `glFinish` after each
block, median of 20 blocks after 4 warm-up blocks, median of 5 rounds
alternating builds in separate processes. ms per frame on the M3 Pro,
submission included; a plain copy pass (Mix 0) is 0.16 ms at 1080p, 0.13 at
2048×768, 0.53 at 4K. VRAM = Metal `currentAllocatedSize` after 30 frames
minus before. The bench scene has only a few blobs, so "Max Blobs 64" below
means the setting, not 64 tracked blobs.

| ms per frame | 1920×1080 | 2048×768 | 3840×2160 | VRAM 1080p / 4K |
|---|---|---|---|---|
| Mix 0 (= plain copy) | 0.16 | 0.13 | 0.54 | 8.6 / 32.5 MB |
| **defaults** | **0.37** | **0.36** | **1.37** | 8.9 / 33.0 MB |
| Labels None | 0.30 | 0.32 | 1.10 | 4.9 / 17.1 MB |
| Lines None, Labels None | 0.30 | 0.32 | 1.10 | 4.9 / 17.1 MB |
| Max Blobs 64, All lines, All labels | 0.37 | 0.36 | 1.38 | 9.0 / 33.0 MB |
| + Crosshair, Fill Invert | 0.43 | 0.36 | 1.60 | 9.1 / 33.1 MB |

**GL_TIME_ELAPSED timer queries mis-measure on this GPU** (Apple's GL over
Metal): figures from them did not reproduce in wall time, so the earlier
GPU-timer tables were removed. `tools/bench.sh` (run at the end of
`run_tests.sh`) still prints `GL_TIME_ELAPSED` times next to a plain copy;
treat them as a coarse guard only. Benches must use wall time with `glFinish`
blocks. Its CPU figures (submission time per frame, not a GPU timer) stand:
defaults with 12 discs ~0.24-0.31 ms with the GPU busy (p90 0.5-0.64), ~0.12-0.17
with the GPU idle (a readback ready every frame, so labelling and tracking
included); 64 blobs with All lines and All labels ~0.57-0.60 busy, ~0.21-0.25
idle; Mix 0 ~0.01-0.1.

"GPU idle" drains the GPU before each call (`glFinish` in the bench only), so
a readback is ready every frame; "GPU busy" includes whatever the driver
blocks on when the command queue is full. In the busy loop the ring is often
full (~550 of 600 frames skip their readback) because the bench submits frames
far faster than real time; in a host paced at 60 fps the GPU finishes a
frame's tiny passes long before the next poll, and the latency is one frame.

That last claim is checked, not assumed: after the timed cases the bench runs
**90 frames paced at ~60 fps** (sleep to 16.7 ms, `glFlush`) at the defaults
and fails (exit 1, which fails `run_tests.sh`) unless at least half the frames
consumed a readback, every consumed one had a latency of 1 to ring-size (3)
frames, nothing failed to map or fence, and blobs are tracked. The latency
distribution is printed (`latency 1:89` = 89 readbacks one frame late); the
gate is loose on purpose so a loaded GPU does not turn the suite red. It also fails if `InitGL` or any `ProcessOpenGL` fails, or if the
output at the defaults equals a plain copy of the input (the boxes must really
be drawn).

Where it goes: the value and mask passes are ~0.06 Mpx in total and cost
nothing measurable; the GPU time is the overlay clear + instanced draw at
output size and the output pass (two full-frame reads, one write): the
defaults cost about 2.3 copy passes in wall time at 1080p, 2.5 at 4K. Many
All-lines segments are oriented quads, so a long diagonal only shades its own
few pixels.

**4K pass (2026-12-13), output byte-identical** (A/B against HEAD in separate
processes, 11 settings incl. Labels toggling every 4 frames and a blob count
that empties and moves the marks, every output frame at 1080p and 4K compared
byte for byte):

- **The coverage buffer is RG8 while Labels is None**: only glyphs write the
  halo channel (B), so it is exactly 0 then, and RG8 reads it as 0. Half the
  overlay's memory and traffic; switching Labels on or off reallocates it in
  the right format. VRAM with Labels None 9.0 -> 4.9 MB at 1080p,
  33.0 -> 17.1 MB at 4K.
- **The marks' bounding box** (`BlobMath::OverlayBounds`, conservative: each
  instance's quad from `blobtrack_overlay.vert` plus a margin, clipped to the
  frame) scissors the overlay clear and draw, and the output pass skips the
  coverage fetch outside it (`OverlayBox`), where the buffer would read 0.
- Wall time before (19be531) -> after: Labels None 1080p 0.37 -> 0.30 ms,
  4K 1.35 -> 1.10; Lines and Labels None 4K 1.38 -> 1.10. **The defaults
  (labels on) did not move** (1080p 0.37 -> 0.37, 4K 1.37 -> 1.37): the
  timer query's 0.42 -> 0.38 / 1.38 -> 1.22 did not reproduce. Neither did
  the setting with every mark and label on (unchanged, as expected when the
  marks cover the frame).

Not optimised, deliberately: the output-sized coverage buffer (drawing the
marks straight into the host FBO would save one full-frame clear + read,
but loses the `GL_MAX` overlap handling and Fill Invert would need the input
in that pass anyway).

## Sources

- TouchDesigner Blob Track TOP (parameters: threshold, min/max blob size, max
  move distance, revive time/distance, "Download Type: Next Frame (Fast)",
  IDs increasing per new blob): docs.derivative.ca/Blob_Track_TOP
- Preparing the input (shrink hard, blur, contrast, threshold, blur again):
  interactiveimmersive.io/blog/touchdesigner-resources/blob-tracking-tricks-in-touchdesigner/
- The look (boxes, lines between blobs, text labels): derivative.ca community
  tutorial "Make the viral blob tracking effect in TouchDesigner for free"
  (derivative.ca/community-post/tutorial/make-viral-blob-tracking-effect-touchdesigner-free/74680),
  alltd.org blob-track tutorials ("Blob Tracking with Custom Text", "Edge &
  Blob Tracking Visuals")
- Two-pass connected-component labelling with an equivalence table:
  Rosenfeld & Pfaltz, "Sequential operations in digital picture processing",
  JACM 13(4), 1966; en.wikipedia.org/wiki/Connected-component_labeling;
  union-find with path halving: en.wikipedia.org/wiki/Disjoint-set_data_structure
- Greedy vs Hungarian association (greedy: local optimum, faster; Hungarian:
  global): deepwiki.com/adipandas/multi-object-tracker/3.6-data-association-methods
- Speed-adaptive smoothing: Casiez, Roussel, Vogel, "1€ Filter", CHI 2012
  (gery.casiez.net/1euro) — the idea only; the closed-form integration here is
  our own.
- Asynchronous readback with pixel-pack buffers and fences:
  khronos.org/opengl/wiki/Pixel_Buffer_Object, songho.ca/opengl/gl_pbo.html
- Nothing was copied: the code, the font and the shaders are written for this
  repo (GPL-3.0).

## Overlap with Arena

Checked against the installed **Arena 7.24.1** (strings of the binary, the
effect descriptions are in it). **No built-in tracks anything**: no blob,
object or motion tracking effect, nothing that draws boxes or IDs that follow
the picture. The only "Blob" strings are SQLite's (Arena embeds it); the
"Track" strings are DJ-deck tracks and audio beat/onset tracking. Nearest
neighbours, none of which replaces this:

- **Edge Detection / Sobel / the outline effect** ("Finds the outlines of the
  content by highlighting areas where colors or brightness change sharply") —
  draws edges, not boxes; no IDs, no connections.
- **Text / Text Block / Text Animator** ("Overlays text on top of your content…
  Useful for adding a label") — static text placed by hand, not attached to
  moving content.
- **Trails** ("Creates ghosting trails from the movement within your
  content") — a motion look, no tracking.
- **Grid / Point Grid / Lines** patterns — static geometry.

A Wire patch could in principle build some of it, but Wire has no connected
components or ID tracking that was found. **Not verified inside Arena's own
effect browser** — search it for "Blob", "Track" and "Detect" before relying on
this.

## What to test in Arena

1. Add it to a clip with bright moving content (a dancer on black, stage
   lights): boxes with "ID n" labels and Nearest lines should appear at once and
   follow without visible jitter. Note anything that looks one frame late —
   expected — or more than that (would mean the readback is running 2–3 frames
   behind on Arena's GPU).
2. Watch Arena's frame time with the effect on and off (and the Arena log for
   "BlobTrack: first render" and the mask size); it should not move. About
   10 s after start the log has one line "BlobTrack: readback (health) --
   issued, consumed, not-ready, skipped, discarded, reset-discards,
   not-ready-after-reset, map-failures, fence-failures, last latency"; after
   that the counters are checked every ~10 s and a "(periodic)" line comes
   only for a real problem in that window: `skipped`, `map-failures` or
   `fence-failures` changed, or `not-ready` or `discarded` (readbacks
   superseded by a newer one) above ~10 % of the readbacks issued in it and
   above 3. `reset-discards` (pending readbacks dropped when Mix comes back
   from 0, after a gap, a size change or at `DeInitGL`) never count, nor does
   `not-ready-after-reset` (a frame with no readback ready within 3 frames of
   such a reset, while the ring refills: normal on a GPU running two frames
   behind), so a strobed Mix stays quiet. A frame or two of latency now and
   then is the normal state (the latency note under "Pipeline") and is not
   logged. A problem that keeps going is logged again after 60 s, then every
   10 min; the gap goes back to 10 s once the readback has been healthy for
   as long as the current gap. So a healthy instance stays quiet all show,
   and even a GPU-bound show logs
   a handful of lines an hour at most; a "(DeInitGL)" line closes it (a
   re-initialised instance starts over with a new health line). In a show
   `consumed` should track `issued`, with `skipped`, `map-failures` and
   `fence-failures` at 0; a "WARNING glMapBufferRange failed" or "glFenceSync
   returned null" line is logged once, the first time it happens. A
   "WARNING ... FBO incomplete" line after an allocation means a target is
   unusable on this GPU.
3. Source = Motion on a static-camera shot; then Color with Key Hue on a
   coloured light; then Darkness on a bright background. Confirm Key Hue /
   Adapt show and hide with Source.
4. Let a blob leave and re-enter within Linger (same ID) and after it (new
   ID); switch Unit to Beats and check the labels say "(beats)". The log
   should show "BlobTrack: bpm N from the host (used as N)" once per
   instance; "WARNING Unit is Beats but the host has sent no BPM" means Beats
   is running on the SDK's 120 BPM fallback.
5. Background = Transparent on a layer above another: only the marks (and the
   label halo) should show. Fill = Invert on a busy clip.
6. Try 2048×768 and an LED-wall composition: Line Width 2 / Font Size 2 should
   read; check whether labels are big enough at the wall's pixel pitch.
