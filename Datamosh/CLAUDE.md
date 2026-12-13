# P6 Overlay Mosh — the picture melts into its own motion (macOS FFGL effect)

Arena name **P6 Overlay Mosh**, ID **`P6DM`** (never change it: compositions
store the ID, not the name). Effect (`FF_EFFECT`), one input. Reads nothing
off disk except its shaders; works on a clip, layer, group or composition.
Folder, bundle and class are `Datamosh` / `Datamosh.bundle` / `DatamoshPlugin`.

## What it does

A datamosh is a video whose I-frames (whole pictures) were deleted, so its
P-frames (motion vectors + a small correction, the residual) are applied to a
picture they were never meant for: the old scene keeps getting dragged by the
new scene's motion and the new scene's changes smear across it as colour.
Repeating one P-frame ("P-frame duplication") keeps applying the same vectors:
the picture keeps streaming the same way — the "bloom".

The effect does what a decoder of such a file does, live:

```
vectors  = block matching of this frame against the last (GPU, per macroblock)
mosh(p)  = lastOutput( p - push )                           // vector (or Bloom's memory * dt) * Amount
         + Bleed * ( this(p) - last( p - vector ) )          // the residual
```

`lastOutput` is the effect's own previous output, not the clip, so nothing
ties the picture to the clip until an **I-frame**: the `I-Frame` button, the
`Refresh` interval, or a reset (gap > 0.5 s, resize, Mix back from 0).
A **scene cut is deliberately not an I-frame**: it is detected and treated as
the deleted keyframe (the old picture stays and the new scene's motion moves
it), because that is the moment a datamosh is made for. Single blocks can
still snap back to the clip as **intra blocks** — when their best match is
worse than `Threshold` (new content motion cannot explain, as a real encoder
would intra-code it) or at random with `Heal`.

## Pipeline

Per frame, all on the GPU, nothing read back:

1. **Luma pyramid** (`datamosh_luma.frag`, three small passes): input → 1/4
   (smooth 8×8 tent, read through `MaxUV`, every tap clamped to the picture),
   → 1/8, → 1/16, all R16F, ping-ponged so last frame's pyramid is kept.
2. **Block motion** (`datamosh_motion.frag`, one fragment per block, MRT):
   exhaustive ±2 texels at 1/16 (±32 px, 5×5 window) → ±2 at 1/8 → ±1 at 1/4
   over the block → half- and quarter-texel steps on the bilinear 1/4 level
   (1 px). Zero vector preferred unless clearly better (an encoder's skip
   block). Writes the **field** (RGBA32F, px per *second*, ping-pong: Bloom's
   memory, plus the frame-repeat count), the **push** (RGBA32F, px this frame,
   plus the clip's frame time, ping-pong) and the **info** (RGBA16F: raw vector px/frame, best-match error,
   block contrast).
3. **Cut detector** (`datamosh_cut.frag`, 1×1): share of non-flat blocks whose
   best match is not well under their own contrast, on a 12×12 lattice.
4. **Mosh** (`datamosh_mosh.frag`, full resolution, MRT): the decode above,
   writing the new history (RGBA16F, stored as *output − input*, see traps)
   and a clean copy of this input (RGBA8, next frame's "last" for the residual).
5. **Output** (`datamosh_output.frag`) into the host's FBO: `input + history`,
   blended by Mix.

Mix 0 is one pass (the input copied exactly) and marks the history stale.

## Parameters (append-only: panel position = index)

| # | Name | Range | Default | |
|---|---|---|---|---|
| 0 | I-Frame | button (`FF_TYPE_EVENT`) | — | clean picture on the next frame; a flag consumed in `ProcessOpenGL` |
| 1 | Refresh (unit) | 0 – 16 | 2 (s) | automatic I-frame interval; 0 = only the button. Beats: on Arena's beat grid when the bar phase is live |
| 2 | Heal (unit) | 0 – 16 | 0 | mean time before a block refreshes on its own (random intra); 0 = never |
| 3 | Unit | Frames / Seconds / Beats | Seconds | for Refresh and Heal; labels follow ("Refresh (beats)") |
| 4 | Amount | 0 – 200 % | 100 | push = measured motion × Amount; 0 = the picture holds, >100 tears ahead of the clip |
| 5 | Bloom | 0 – 100 % | 0 | motion memory (P-frame duplication); 100 = vectors held for good |
| 6 | Bleed | 0 – 100 % | 30 | how much of the clip's own change (the residual) is added; 100 + Amount 100 + no cut = invisible |
| 7 | Threshold | 0 – 0.2 | 0.12 | mean luma error above which a block is intra (snaps to the clip); 0.2 = never |
| 8 | Block Size | 8 – 64 px | 16 | macroblock edge, used rounded to a multiple of 4 |
| 9 | Motion | Blocks / Smooth | Blocks | whole-pixel per-block copies (macroblock tearing) / interpolated sub-pixel field (a liquid melt) |
| 10 | Mix | 0 – 100 % | 100 | 0 is the input bit-for-bit |

Ranged params use `AddRangedParam` (`FF_TYPE_STANDARD` + the default fix +
`SetParamRange`) and speak **real units** both ways. Block Size is a slider,
not an integer stepper. Setters clamp, keep the old value on NaN, log unknown
indices and never return `FF_FAIL`; `SetTextParameter` likewise. Setters and
`ProcessOpenGL` share a `std::recursive_mutex`; no setter touches GL —
Block Size is stored and the block grid is reallocated on the render thread.

**Bloom in numbers:** keep per 1/60 s = `1 − (1 − Bloom)²` (50 % → 0.75,
90 % → 0.99, 95 % → 0.9975), raised to `dt × 60` so it is the same per second
at any frame rate; 100 % is exactly 1. The memory is a *max* blend: this
frame's motion replaces the remembered one when it is stronger, otherwise the
remembered one keeps pushing and fades. A `mix()` was tried first and a long
Bloom then took seconds to pick up any motion at all (tested: 20 frames at
4 px/frame built up 0.2 px/frame, which rounds to nothing).

**Beats and Arena's bar phase:** in Beats, Refresh follows Arena's grid when
`barPhase` (from `SetBeatInfo`) is seen moving — Refresh 4 fires on every
downbeat, 1 on every beat, 2 on beats 1 and 3 — assuming 4 beats to the bar.
A phase that has not moved for a second (host not sending it, transport
stopped) falls back to counting `bpm` time from the last I-frame. A phase jump
backwards (resync, tap) fires nothing. **Not yet seen in Arena**: how often
Arena calls `SetBeatInfo` and whether `barPhase` is 0..1 per bar is the open
"clock spike" in `plans/ROADMAP.md`; the fallback keeps this usable either way.

## Decisions and traps

- **The history is output − input, not the output.** Half floats step by
  1/2048 near 0.5; adding `Bleed ×` a ±1/255 noise residual to a stored 0.5
  every frame rounded the same way each time and a still noisy clip drifted
  to 0.009 mean error in 40 frames. Stored as a difference from the clean
  frame (0 after an I-frame) the same test stays at 0.0016 over 600 frames.
  The output pass adds the input back; the mosh pass rebuilds the last output
  as `lastClip + history` at the pushed position.
- **A cut keeps the old picture.** An encoder-style "intra when the match is
  bad" alone would refresh every block at a cut and play it through clean.
  `datamosh_cut.frag` counts failed blocks; above half, the mosh pass keeps
  the history, adds no residual and refreshes nothing. It runs and is read on
  the GPU — no readback. It is one fragment, so its fetches are serial: a
  32×32 lattice cost more than the motion search (timer query, not
  re-measured); 12×12 is negligible.
- **"Reliable" is relative to the block's contrast** (`error ≤ 0.5 × contrast
  + 0.01`). An absolute error limit could not tell a cut between two
  low-contrast scenes from motion in a high-contrast one — the first cut test
  failed exactly that way. Flat blocks are left out of the cut count.
- **The search is a pyramid with small steps per level.** Jumping from 1/16
  straight to a whole-texel ±2 search at 1/4 got half the blocks of a 22 px
  shift wrong: a true offset half way between two 1/4 texels matched every
  whole-texel candidate badly and a spurious one won. Sub-texel by measured
  half/quarter steps, not a line or parabola fit through the integer costs
  (that was off by up to 2 px: SAD is not symmetric around its minimum).
- **The 1/4 level is a smooth 8×8 tent, not a 4×4 box.** A box aliased 4 px
  detail into patterns that did not move with the picture.
- **Fixed 4×4 samples per block per level.** With a per-block count the
  shader's arrays spilled to memory and the motion pass cost 2–3× more. Big
  blocks are sampled every 2nd / 4th texel; an 8 px block uses a 16 px window.
- **Zero vector preferred** by 0.004 mean luma error, and a tiny distance cost
  breaks ties towards short vectors: a still clip with ±1/255 sensor noise
  gets exactly 0 everywhere (tested), so it never crawls.
- **A clip slower than the host shows frames twice** (found 2026-12-02): its
  vector belongs to several host frames, and Bloom keeps pushing on the
  repeats. Divided by one host frame, Bloom 100 ran 2× too fast at 30 fps,
  2.5× at 25, 4× at 15. Now the speed is vector / time since the block last
  changed (an exact repeat, under 0.1 s), the px Bloom pushed on the repeats
  come off the next vector, and the longest recent interval is used because
  24/25 fps alternate 2 and 3 host frames. A block with no interval of its own
  takes its neighbours'. Within about 8 % at 24 and 25 fps, exact at 30 and 15.
  Bloom 0 was never affected.
- **16-bit input** (found 2026-12-02): the history was a difference from the
  full-precision input but added back to the RGBA8 clip copy, so a still clip
  drifted 8 % in two seconds. Both sides use `Clip8` now (mosh and output
  shader have the same line); no extra VRAM.
- **The field is in px per second** (RGBA32F), so a remembered (Bloom) field
  moves the same distance per second at 30, 60 or 144 fps. The residual uses
  the raw per-frame vector, not the bloomed one — it is the encoder's residual.
- **Blocks mode rounds the push to whole pixels**: a texel-exact copy, so the
  moshed blocks stay sharp instead of blurring a little on every frame of
  bilinear resampling. Smooth mode is fractional and bilinear by design.
- **Unreliable blocks add no motion** to the field (garbage vectors from a cut
  frame would otherwise live on in Bloom's memory).
- **Edges:** every tap is clamped half a texel inside the picture, so Arena's
  padding never shows (tested with magenta padding at Amount 200, Smooth).
  Content pushed in from outside the frame is the edge row repeated — the
  same streaks a real decoder produces from edge-referencing vectors.
- **Premultiplied:** every path moves and adds whole RGBA texels, clamps to
  0..1 and keeps `rgb ≤ a`.
- **Gap > 0.5 s, resize, Mix back from 0:** an I-frame with no motion history
  (this frame compared with itself, Bloom memory dropped). A frame step is
  capped at 0.25 s. A Unit switch restarts the Refresh count (50 frames are
  not 50 seconds).
- **The I-Frame press is a flag**: the setter (host input thread) only sets
  it; `ProcessOpenGL` consumes it. Only a non-zero value counts, so a
  press + release fires once (tested).
- **Host state:** captured once per frame (`HostState`, LumaHeat's pattern)
  and restored once before the output pass; every render target has its own
  FBO with attachments (and `glDrawBuffers` for the two MRT FBOs) fixed at
  creation. Uniform locations are cached at `InitGL`, sampler units set once.
  Every sampler a pass declares gets a real texture, never 0 (in the Mix 0
  pass the input stands in for the history).
- **Fresh float textures are cleared** (the field): one NaN in it would
  survive `mix( v, NaN, 0 )` and spread for good.

## Verifying without Resolume

`tools/run_tests.sh` builds `tools/test_datamosh.cpp` against the real
`DatamoshPlugin` and its real shaders in an offscreen CGL 4.1 context: a host
FBO bound with **blend left on** (must stay on), a 320×180 picture in a padded
512×256 texture whose padding is **magenta**, time driven by hand through
`SetClockForTests`. The per-block estimate is read back by the test
(`InfoTextureForTests()`), never by the plugin.

168 checks: a still 16-bit and half-float clip without an I-frame, and Bloom 100
on a 60 / 30 / 25 / 15 fps clip; MoshMath (units, BPM, reset, Heal survival = 1/e at 24/60/144 fps,
Bloom per-second invariance, Refresh at 30/60/144 fps / frames / beats, the
bar-phase grid firing on the exact wrap frame, backwards jumps, unit switch);
parameter types, defaults in real units, labels per unit, clamping, NaN,
unknown indices; the **motion estimate** of a textured, non-symmetric picture
shifted by (+8, −4), (−12, +6), (+6, +3) and (+22, −14) px — median error
0.00 px, 119–127 of 128 interior blocks within 1.5 px (98/112 at 26 px, the
misses mostly flat blocks); a still frame gives exactly 0; **a still clip with
±1/255 noise for 600 frames** stays within 0.0016 mean error; **a cut keeps
the old picture** (background stays A, 0.0002 vs 0.13 to B) while a moving
object drags A's pixels 40 px along (0.0000 vs A moved, 0.21 vs A in place);
Amount 0 holds; the **I-Frame button** restores the clean input on the next
frame, once per press; Threshold 0 vs off; Heal 0.1 s heals everything within
a second; Bloom 95 keeps moving after the clip stops, Bloom 0 does not;
**auto I-frames** at 0.5 s at 60 and 30 fps (6 in 3 s), 2 beats at 120 BPM,
10 frames, and on a live bar phase (2 downbeats in 3 s), each restoring the
clean input exactly on time (frame 15 at 0.25 s); **Mix 0 bit-exact**, back
to 100 clean, Mix 50 half way; Smooth carries the object; 8/32/64 px blocks
recover the shift; no padding bleed; a gap and a resize restart clean; host
FBO / viewport / blend kept; no GL errors; the BPM log (captured through
`FFGLLog::SetLogCallback`): with Unit = Beats and no `SetBeatInfo`, one
warning after 120 frames that the 120 BPM fallback is in use, and the first
`SetBeatInfo` logged once with the value used.

PNG snapshots in `build/tests/`: `0_clip` (scene A), `1_cut_kept`,
`2_object_drags_old_picture`, `3_iframe_clean`, `4_smooth`, `5_seq_*` (I-frame
on A, then a cut into a panning scene B with a crossing object, at the
defaults: frames 1/10/30/60 plus `5_seq_30_clip` for the clean B), `6_self_*`
(one continuous clip melting into its own motion), `7_bloom` (Bloom 90,
Amount 150).

## Performance

**Wall time (2026-12-13), the authoritative numbers.** Measured with a
separate wall-time bench (not in the repo): a fresh instance per setting, 4
rotating moving 8-bit inputs (gradient bands with a bright moving disc and a
dark corner; "black" = a black background with a moving disc and square),
blocks of 12 frames back to back with `glFinish` after each block, median of
20 blocks after 4 warm-up blocks, median of 5 rounds alternating builds in
separate processes. ms per frame on the M3 Pro, submission included; a plain
copy pass is 0.16 ms at 1080p, 0.13 at 2048×768, 0.53 at 4K. VRAM = Metal
`currentAllocatedSize` after 30 frames minus before.

| ms per frame | 1920×1080 | 2048×768 | 3840×2160 | VRAM 1080p / 4K |
|---|---|---|---|---|
| Mix 0 (= plain copy) | 0.16 | 0.13 | 0.53 | 0 / 0 MB |
| **defaults (16 px)** | **1.15** | **0.97** | **3.89** | 49.9 / 197.5 MB |
| 8 px blocks | 1.53 | 1.16 | 4.28 | 51.9 / 204.3 MB |
| 64 px, Smooth | 1.06 | 0.83 | 3.84 | 49.1 / 195.0 MB |
| defaults, black scene | 0.98 | 0.77 | 3.33 | 49.9 / 197.5 MB |

**GL_TIME_ELAPSED timer queries mis-measure on this GPU** (Apple's GL over
Metal): figures from them did not reproduce in wall time, so the earlier
timer tables and per-pass splits were removed. The suite's own
`run_tests.sh` bench still times isolated frames with `GL_TIME_ELAPSED`
(per-pass timers compiled in only with `-DDATAMOSH_PROFILE`, which
`run_tests.sh` sets); treat its printed times as a coarse guard only.
Benches must use wall time with `glFinish` blocks. The Release bundle has no
`glFinish`, `glReadPixels`, `glGetTexImage`, query or mipmap symbols (checked
with `nm -u`). The suite's bench is also a check that the plugin ran: it fails
the suite if `InitGL` or any `ProcessOpenGL` fails, or if a setup's output
equals the input (Mix 0: if it differs from it).

The defaults cost about 7 copy passes in wall time at 1080p and 4K: the luma
pass reads the input once, the mosh pass reads input + last clip + history
and writes history + clip, the output pass reads input + history. That is the
floor for this design; the motion search itself is a small part of it.

**Done:** search at 1/16-1/4 resolution with fixed unrolled sample counts;
cut lattice 32×32 -> 12×12 (the 32×32 lattice cost more than the motion
search); Mix 0 early-out (one pass, = a copy in wall time); uniform locations
cached; one FBO per target; host state saved/restored once; no per-frame
allocation (buffers on resize / Block Size change only); no mipmaps; no
CPU↔GPU sync on the render path.

**Optimisation review (2026-12-02, second pass):** old and new interleaved in
one process, output byte-identical in every setup. Timed with
`GL_TIME_ELAPSED`, so its numbers were removed; the old build was not
re-measured.

- The motion pass skips the search for a block the zero vector already matches
  within `kZeroMargin` (nothing can beat it by the margin, so the result is the
  same). Free on moving content, most of the pass on still or black content:
  in wall time the black scene is about 15 % cheaper than the moving one
  (1080p 0.98 vs 1.15 ms, 4K 3.33 vs 3.89).
- `BindTarget` clears each target, so the tile-based GPU does not load its old
  contents. The ~7 % this was credited with came from the timer query; the
  same clears in Difference, Displace, Film and LumaHeat showed no wall-time
  effect (2026-12-13), so treat it as unproven here.

**4K (2026-12-13):** the bench also runs 3840×2160: defaults 3.89 ms against
a 0.53 ms copy pass, unchanged from before the 4K work (19be531: 3.88; black
scene 3.33 -> 3.33). The mosh pass moves 28 bytes a pixel and the output 16:
both at the bandwidth floor of this design. Nothing lossless was left to take.
VRAM 198 MB at 4K (none while Mix has been 0 from the start).

**Deliberately NOT optimised:** history at full resolution in RGBA16F (the
output IS the history; 8 bits would band and stall); the separate clean-clip
copy (the residual needs last frame's colour at full resolution); a separate
output pass (the history must persist, and one draw cannot write our texture
and the host's framebuffer). VRAM at 1080p: ~50 MB (2× RGBA16F history, 2×
RGBA8 clip, small pyramids and block textures; 49.9 MB measured).

## Overlap with Arena

Checked against Arena itself (effect names and descriptions in
`/Applications/Resolume Arena/Arena.app/Contents/MacOS/Arena`, presets in
`default/Presets/Video Effects`):

- **Shift Glitch** (Frequency, Vertical, Horizontal, Size, Black BG): shifts
  strips of the picture sideways — a digital-glitch look with no motion and
  no memory.
- **Blow** ("Smear parts of image": X, Y, Width, Height): stretches one
  rectangle's edge across an area — a static smear, not motion-driven.
- **Freeze** ("Freezes part of image"), **Stop Motion**, **Trails**
  (feedback), **LoRez** (pixelate), **Twitch**, **Delay RGB**: freezing,
  feedback and blockiness separately; none estimates motion or carries an old
  picture by the clip's motion.
- No built-in datamosh, optical flow or motion-vector effect was found (no
  "mosh", "optical" or "motion vector" strings), and no FFGL datamosh plugin
  for Arena turned up on the web; the nearest is *huff*, a standalone
  datamosh app feeding Arena over Spout (Windows only).

## Sources

Nothing was copied; the algorithm is written from these descriptions (all
code here is original, GPL-3.0 like the repo):

- Chris Careaga, Mahesh Kumar Krishna Reddy, Yağız Aksoy, "Datamoshing with
  Optical Flow", SIGGRAPH Asia 2023 Posters —
  https://yaksoy.github.io/papers/SIGa23p-Datamosh.pdf (remap the previous
  result by the clip's flow, fill only where the flow cannot explain it).
- Codrops, "Breaking the Frame: Building a Real-Time Datamosh Effect with
  Three.js" (2026) —
  https://tympanus.net/codrops/2026/09/02/breaking-the-frame-building-a-real-time-datamosh-effect-with-three-js/
  (new frame = previous *decoded* frame warped by motion vectors + residual).
- The Interactive & Immersive HQ, "Datamoshing in TouchDesigner, part 2" —
  https://interactiveimmersive.io/blog/touchdesigner-resources/datamoshing-in-touchdesigner-part-2/
  (opticalFlow → GLSL Multi with a Feedback TOP; after ompuco's Unity work).
- 80.lv on ompuco's (Sam Blye) real-time Unity datamosh —
  https://80.lv/articles/learn-how-this-datamoshing-glitch-effect-was-made-in-unity
- shaders.com DataMosh component (intensity, block size, drift, churn, blend,
  speed, seed) — https://shaders.com/docs/components/datamosh — the "churn"
  idea became Heal.
- keijiro/KinoDatamosh (Unity, motion vectors; Unlicense) —
  https://github.com/keijiro/KinoDatamosh
- I-frame removal and P-frame duplication ("bloom"): moshy —
  https://github.com/wayspurrchen/moshy ; Epidemic Sound, "How to datamosh" —
  https://epidemicsound.com/blog/how-to-datamosh ; PremiumBeat —
  https://www.premiumbeat.com/blog/datamoshing-make-footage-look-trippy

## What to test in Arena

1. Add to a clip with camera motion: it should melt for ~2 s and snap clean
   on each refresh. Then to a clip with **hard cuts**: at each cut the old
   shot should stay and be dragged by the new shot's motion (the classic
   look). If cuts play through clean, the cut detector is too strict for real
   footage (`kCutShare` / `kReliableShare` in the shaders).
2. **I-Frame** button (and MIDI-mapped): one press = one clean frame.
3. **Unit = Beats, Refresh 4**: I-frames should land on Arena's downbeats. If
   they drift against the beat display, `barPhase` is not what we assume
   (0..1 per 4-beat bar). The log says "Arena bar phase seen moving" once per
   instance when it arrives; without that line Refresh counts BPM time from
   the last I-frame instead. "Datamosh: bpm N from the host (used as N)" is
   logged once when the BPM first arrives; "WARNING Unit is Beats but the host
   has sent no BPM" means Beats runs on the SDK's 120 BPM default. A
   "WARNING framebuffer incomplete after allocation" line means a target is
   unusable on this GPU.
4. A **still clip** (a logo, a held frame): it must stay put, no crawling.
5. Threshold and Heal on real footage: does intra kick in where new content
   appears (Threshold 0.05–0.12), do random blocks pop clean with Heal ~2 s?
6. GPU load at the show resolution with a few instances, and Block Size 8.

After a shader edit remove and re-add the effect (shaders load at `InitGL`).
