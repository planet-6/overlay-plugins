# P6 Overlay Sort — pixel sorting (macOS FFGL effect)

Arena name **P6 Overlay Sort**, ID **`P6PS`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.

## What it does

Kim Asendorf's pixel sort, live. Every line of the picture (a column at the
default Angle 90°, a row at 0°, any line at any other angle) is cut into
**spans**: runs of pixels whose *Mask By* channel (luma / hue / saturation)
lies inside the **Low..High** band, at most **Length** pixels long. Inside
each span the pixels are sorted by the *Sort By* key, ascending in the
direction of Angle (90° = down: the brightest pixel of each span ends up at
its bottom). Pixels outside the band are walls: never moved, never changed.
Bright runs are pulled into streaks; dark parts stay.

Two modes:

- **Sort** — the exact sort, recomputed from the current frame every frame.
  No state, so a frame looks the same whatever came before it.
- **Progressive** — odd-even transposition sort, a few phases per frame: the
  streaks *grow* over **Settle** (frames / seconds / beats) and the sorted
  order is carried from frame to frame. Restarts from the unsorted picture
  when the effect enters Progressive, after a gap (layer off > 0.5 s), after
  Mix 0, or when the input size changes — so triggering a clip replays the
  growth.

## Approach, and why this sort

The brief offered "a progressive odd-even sort, or a one-pass stretch
approximation; a true sort of 1920-px rows every frame is likely too
expensive". Measured, a true sort is affordable — after three attempts:

1. **Rank count** (first version): each pixel counts the pixels of its span
   with a smaller key → its target; a second pass inverts the scatter into a
   gather. Exact and simple, but quadratic in the span: **3.1 ms** at 1080p,
   Length 256, **12 ms** at Length 1024 on a bright picture.
2. **Merge sort on a composite key** (shipped). The trick that makes one
   ordinary sort of the whole cell respect the spans: sort on
   `spanStart * 2048 + key`, where spanStart is the position at which the
   pixel's span begins. Spans are ordered by position, so nothing can leave its
   span; a wall gets its own position as spanStart and key 0, which puts it
   above the span before it and below the span after it, so it stays put. An
   init pass sorts runs of 16 in registers; then `log2( Length / 16 )` merge
   passes (4 at Length 256), each fragment finding its four output slots on
   the merge path with a binary search (Green, McColl & Bader 2012) and
   merging four steps in registers. Cost per pass is independent of the
   picture.
3. Packing: after the key pass everything is one `uint` per pixel, four per
   RGBA32UI texel — `(composite << 10) | source`. The source in the low bits
   makes every value unique and orders equal keys by position, so a plain
   integer `<` **is** the stable sort, and each pass moves one texture
   instead of two.

A one-pass "stretch" approximation was not built: the exact sort fits the
budget, and the Progressive mode is the animated look a stretch would have
been the cheap stand-in for.

**Progressive state vs live video.** The state is a *permutation*, not
colour: per pixel, the offset of the pixel shown there (State format, with
the key of that source). Each frame a reseed pass re-reads the keys from the
current frame at each source and keeps an offset only while it still makes
sense (this pixel keyed now, its source keyed and in the same cell);
otherwise the pixel shows itself again. Then the odd-even phases run on the
current keys. Consequences, all deliberate:

- Colours always come from the **current** frame: no ghosting, no trails of
  old frames, no blend with history (which would smear and flicker).
- A still picture converges to *exactly* the Sort mode's output (same 11-bit
  keys, both stable) and then never changes — tested bit for bit.
- On moving video, regions whose spans changed restart unsorted locally and
  re-sort over the next frames; the picture "boils" where things move. While
  the input moves the output is not guaranteed to be a permutation (a reset
  offset can duplicate a pixel of the same cell) — it is always pixels of the
  current frame's own line.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | Low | 0 – 1 | 0.30 | band on the Mask By channel |
| 1 | High | 0 – 1 | 1.00 | Low > High selects everything **outside** High..Low (for hue: the band across red) |
| 2 | Mask By | Luma / Hue / Saturation | Luma | which channel the band tests |
| 3 | Sort By | Luma / Hue / Saturation | Luma | the key |
| 4 | Angle | 0 – 360 ° | 90 | clockwise from right: 0 right, 90 down, 180 left, 270 up |
| 5 | Reverse | on / off (`FF_TYPE_BOOLEAN`, SlitScan's precedent) | off | descending; ties keep their order |
| 6 | Length | 8 – 1024 px | 256 | the longest streak (cell length, rounded to 4) |
| 7 | Randomness | 0 – 100 % | 50 | per line: cells up to 75 % shorter, band moved by up to ±0.05, except an end at 0 or 1 (that side is open) |
| 8 | Feather | 0 – 64 px | 0 | fades the sorted result into the input over the span's last pixels |
| 9 | Mode | Sort / Progressive | Sort | |
| 10 | Settle (unit) | 0 – 16 | 2 | Progressive: time for a Length-long span to sort fully; 0 = at once. Label follows Unit; hidden in Sort |
| 11 | Unit | Frames / Seconds / Beats | Seconds | Delayer's order; Beats = Arena's BPM via `SetBeatInfo`, sanitised. Hidden in Sort |
| 12 | Mix | 0 – 100 % | 100 | 0 = the input, bit-exact |

Ranged params use `AddRangedParam` (real units both ways). Settle and Unit are
hidden with `SetParamVisibility` while Mode is Sort (the slice plugins'
Envelope precedent); they keep their values.

## Decisions and traps

- **texelFetch at integer picture coordinates, not `uv * MaxUV`.** Every read
  of the input is `texelFetch` at a pixel the mapping keeps inside
  `[0, W) x [0, H)`; the padding of Arena's hardware texture is never
  addressed, and a sorted pixel is the *exact* input texel (no filtering).
  The test paints the padding magenta and checks it never appears.
- **Work space.** All passes run on lines along x: work pixel (u, v) maps to a
  picture pixel through `PictureSize/2 + (u+.5-cu)·dir + (v+.5-cv)·across`.
  At multiples of 90° the CPU snaps dir/across to exact 0/±1, so the mapping
  is an exact permutation (cos 90° in floating point is 6e-17, which would
  have made it a resampling). At other angles the mapping is nearest-pixel
  both ways: streak edges are stair-stepped, and a pixel whose offset is 0
  returns its own input texel so the untouched parts are still exact.
- **Packed textures are allocated once per input size at the diagonal**
  (`MaxWorkWidth/Height`): turning Angle never reallocates (tested). ~50 MB
  VRAM at 1080p (keys RGBA16F, two RGBA32UI, the wall bitmask); ~200 MB at 4K.
- **Cells = the Length cap.** Each line is cut into cells of Length (a
  multiple of 4, so a packed texel never straddles one), with a random phase
  per line so the cuts never line up into a seam. A span never crosses a cell
  boundary. Randomness shortens each line's cells and jitters its band, which
  breaks the straight edge a smooth gradient would otherwise cut. The hash and
  the cell maths exist in GLSL (`pixelsort_common.glsl`) and C++
  (`SortMath.cpp`) and must agree; the test checks the GPU's spans against
  the C++ copy.
- **A band slider at its end is open on that side** (found 2026-12-02): the
  line jitter moved High 1 down on half the lines, so at the defaults pure
  white was a wall there (and pure black at Low 0). Not for an inverted band.
- **Keys are 11-bit integers** (0..2047), exact in half float and in the
  composite, and the *same* in both modes, which is why Progressive converges
  to exactly the Sort output.
- **Wall bitmask** (R32UI, 32 pixels per texel): a span's start or end is a
  `findMSB` / `findLSB` on one word, rarely a few. The init pass needs the
  span start at each run's first pixel; Feather needs both ends.
- **Progressive runs up to 8 odd-even phases per pass** (each fragment loads
  ±8 pixels, exact for ≤ 8 phases), capped at **32 phases a frame**. Phases
  per second = Length / Settle, with the fractional remainder carried, so 30
  and 60 fps take the same phases in the same time (tested: 32 = 32). Above
  the cap (Settle shorter than Length / (32 · fps) seconds, e.g. 0.13 s at
  Length 256 and 60 fps) it is slower than asked and frame-rate dependent —
  documented, not hidden. The parity restarts with the state, so the same
  phases from the same start give the same picture.
- **Settle 0 in Progressive** runs the exact sort and makes its result the
  carried permutation, so turning Settle up afterwards continues from the
  sorted picture instead of jumping back.
- **Transparent pixels are walls** (alpha < 0.5/255): the clip's shape is
  kept. Pixels are moved whole, premultiplied RGBA, alpha included.
- **Shader traps found on the way:** `float[16]`/`float[20]` arrays indexed in
  nested loops spilled to memory (init 0.5 ms, odd-even 0.55 ms a pass) —
  both are written out in vec4s with fixed swizzles now. GLSL 4.1 has no
  `mix()` for `uvec4` and reserves the word `packed`; both cost a failed
  compile.
- No `SetParamGroup`; setters only store clamped scalars (NaN → low end, never
  `FF_FAIL`, unknown indices logged); everything GL happens on the render
  thread. Logging: create, destroy, InitGL, buffers, first entry, first render.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_pixelsort.cpp` against the real
`PixelSortPlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound with blending left on, a picture inside a larger magenta-padded
texture, time driven by `SetClockForTests`. **305 checks**:

- Uniform locations: every uniform the C++ sets on a program has a location
  (not -1) in that program, except an explicit allow-list of shared uniforms
  (`setCommon`) that a program's shader never reads (the GL compiler drops
  them; `glUniform` at -1 is a no-op). A program's own uniforms are never on
  the list.
- SortMath: units, BPM, settle fractions, phases per frame at 24/30/60/144
  fps, geometry (exact at 0/90/180/270, inside the allocation at any angle),
  cells.
- **Every span of the output against a CPU model** (`CheckSpans`, built on
  SortMath's own geometry and cells): pixels outside the band byte-identical
  to the input, every span a permutation of its own input pixels, keys
  non-decreasing in the sort direction — at the defaults, at 0/90/180/270
  with and without Randomness, Reverse (descending), hue band + saturation
  key, an inverted band, a transparent hole. Pixels within 1e-4 of a band
  edge (where GPU and CPU float maths may disagree) mark their stretch as
  unjudged rather than failing it.
- Direction by construction (a bright→dark row reverses at 0°, is untouched at
  180°), Length bounds the longest span and the longest monotone run, free
  angles (30/135/333°) leave dark areas exact and never show padding.
- Progressive: one phase on the first frame, partly sorted at a third of
  Settle, equal to Sort's output after Settle and stable for 30 frames, a gap
  restarts it, Settle 0 is exact; 30 fps = 60 fps (same phases, same picture),
  Beats at 60 and 240 BPM, Frames.
- Live video: Sort's output for a frame does not depend on the previous one;
  Progressive on a scrolling picture leaves unkeyed pixels exact and only ever
  shows pixels of the current frame's own line.
- Mix 0 bit-exact in both modes, Mix 50 between, Feather, parameter clamps and
  labels ("Settle (beats)"), Settle/Unit hidden in Sort, no reallocation when
  Angle turns, one on a resize, host FBO / viewport / blend / program /
  texture bindings restored, no GL errors.
- GPU timing: every timed `ProcessOpenGL` returned `FF_SUCCESS`, and the
  default output differs from the uploaded input at each size, so a failing
  or bypassed path cannot pass as a fast one.

PNG snapshots in `build/tests/`: `land_*` (a synthetic, non-symmetric
landscape) and `photo_*` (macOS's default wallpaper): input, default, right,
reverse, hue key, Length 1024, feather, 60°, outside band, Progressive half
a second in, and `prog_1_third.png`.

## Performance

GL_TIME_ELAPSED per `ProcessOpenGL`, 80 frames, median (10th percentile),
M3 Pro, measured while other processes shared the GPU (the Mix 0 copy is the
same-run baseline; single numbers move ±20 %). Per-pass times come from a
test-only `PIXELSORT_PROFILE` build (no queries, `glFinish` or readbacks in
the Release bundle).

| | 1920×1080 | 2048×768 |
|---|---|---|
| Mix 0 (one copy pass) | 0.11 (0.09) | 0.10 (0.07) |
| **Sort, defaults** (Length 256: key, walls, init, 4 merges, output) | **1.6 (1.3–1.5)** | **1.2 (1.1)** |
| Sort, Length 8 (no merge pass) | 0.6 (0.5) | 0.5 (0.45) |
| Sort, Length 1024 (6 merges) | 2.0 (1.7–1.9) | 1.6 (1.4) |
| Sort, 45° (2.2× the work area) | 3.0 (2.5–2.7) | 2.6 (2.3) |
| Sort, Feather 16 | 1.6–1.8 | 1.3–1.4 |
| Progressive, Settle 2 s (~2 phases, 1 pass) | 0.7 (0.6) | 0.6 (0.5) |
| Progressive at the 32-phase cap (4 passes) | 1.6–1.7 (1.5) | 1.5 (1.3–1.4) |

Per merge pass ~0.17 ms at 1080p; the merge path's binary search is not the
bottleneck (Length 1024's longer searches cost almost the same per pass).
History at the default, same machine: rank count 3.1 ms → float merge sort
2.1 → vectorised init 1.8 → packed uints 1.3–1.5 (p10).

**Optimisation review (2026-12-02, second pass):** init, merge and step return
early for a texel of four walls -- a wall never moves, so its value is already
final (the shaders say why it is exact). Old and new interleaved in one
process, output byte-identical in every setup. p10 ms, on a busy GPU (compare
the pairs, not with the table above):

| | old | new |
|---|---|---|
| 1920×1080 defaults, full picture in band | 2.07 | 2.01 |
| 1920×1080 shapes on black | 2.01 | 1.25 |
| 1920×1080 45° (empty corners are walls) | 4.21 | 3.09 |
| 2048×768 shapes on black | 1.54 | 0.93 |
| 2048×768 45° | 2.91 | 2.15 |
| 2048×768 Progressive at the cap, shapes on black | 1.86 | 0.96 |

So the cost now DOES depend on the picture: what is outside the band is cheap.
Tried and dropped: skipping a merge whose two runs are already in order (two
more fetches everywhere; 5-15 % slower on full pictures), and clearing each
target before its pass, which helps Mosh (the textures here are
allocated at the diagonal, so a clear costs more than it saves: 3-15 % slower).

**4K review (2026-12-13), nothing kept.** At 3840×2160 the default costs
~4.5 ms (Length 8 1.9, Length 1024 5.9, 45° 7.5); each merge pass ~0.65 ms,
about 1.6× a plain copy of the same bytes. Tried, both bit-identical
(51 scenario outputs at three sizes):
- Final pass into an RGBA16UI target (Sort mode's State has key 0, 12 bits):
  4K default 4.55 → 4.39 ms, 1080p 1.17 → 1.10, no gain at 45° or 0°, for
  +39 MB VRAM at 4K (+10 MB at 1080p, a fifth more). Not worth the memory.
- Init runs of 32 instead of 16 (one merge pass fewer): the init pass alone
  went from ~1.9 to ~3.1 ms at 4K (Length 8), more than the merge it saves.

**Not done, deliberately:** a half-resolution work space (would halve every
pass but resample the pixels, and a pixel sort's whole point is moving exact
pixels); free angles at the axis-aligned price (would need a rotated copy of
the input — a resampling — or a second geometry path).

## Overlap with Arena

No pixel sort. Arena 7's binary contains no effect named or described as a
sort (strings searched for "sort", "pixel", "streak", "smear"). The nearest
built-ins:

- **Blow** — "Smear parts of image": repeats pixels along x/y by UV
  manipulation (Resolume forum: edwin, "it repeats pixels based on their x
  and y coordinates"). A smear, not a sort: no threshold intervals, no key
  order.
- **Shift Glitch** — randomly shifts horizontal/vertical strips.
- **Pixel Blur / Pixel Delay** — unrelated.

## Sources

- Kim Asendorf, ASDFPixelSort (2010), github.com/kimasendorf/ASDFPixelSort —
  the interval logic (modes white/black/bright/dark; column then row
  passes). **No licence file** (GitHub API: `license: null`), so no code was
  copied: only the idea is re-implemented.
- Garrett Gunnell (Acerola), AcerolaFX `AcerolaFX_PixelSort.fx`
  (github.com/GarrettGunnell/AcerolaFX, MIT) and its wiki User Guide — the
  exposed parameter set (low/high threshold, invert, luminance / saturation /
  hue key, reverse, span length limit with random offset). Read for the
  parameters; no code copied (its approach is a compute-shader selection sort
  per span, unavailable in GL 4.1 fragment shaders).
- GPU Gems 2, ch. 46 "Improved GPU Sorting" (Kipfer & Westermann) — odd-even
  transposition in fragment programs with double buffering, sorting spread
  over frames.
- O. Green, R. McColl, D. Bader, "GPU Merge Path" (ICS 2012) — the per-output
  binary search that lets a gather-only fragment shader merge.
- Alan Zucconi, "GPU Sorting" (2017) — parity of the odd-even phases.
- behrmanz, "Pixel Sorting" (TouchDesigner GLSL odd-even with a threshold);
  Derivative forum "Pixel sorter" (a Shadertoy port) — the TouchDesigner
  practice.
- Chris Wellons, hash-prospector "lowbias32" — public domain integer hash.
- Resolume forum, "Resolume Blow effect" (viewtopic.php?p=87080) — what Blow
  does.

## What to test in Arena

1. Add it to a clip with a sky or bright areas: vertical streaks pulled down
   from the bright parts, dark parts untouched. Sweep **Low** and **Length**.
2. **Angle**: 0 / 180 / 270 must sort right / left / up exactly; a free angle
   (e.g. 30°) shows diagonal streaks with stair-stepped edges (expected).
3. **Mode Progressive** with Settle 2 s on a still, then retrigger the clip:
   the streaks should grow again. Try **Unit Beats** with BPM changes.
4. Live camera / moving clip in both modes: Sort should only "flicker" as much
   as the picture itself moves; Progressive boils where things move — judge
   whether that is a look you want.
5. Panel: Settle and Unit should disappear in Sort and come back in
   Progressive; the label should read "Settle (beats)" etc. (`SetParamVisibility`
   has not been tried in Arena on this pack before).
6. GPU load on the real output at 45° and Length 1024 (≈2–3 ms here).
