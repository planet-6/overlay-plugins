# P6 Overlay effects for Resolume Arena (macOS FFGL)

Effects you put on any clip, layer, group or composition in Arena, like a
built-in effect: no camera, no depth sensor, no app, no Advanced Output. Each
works on the picture under it. Specified in
`~/Documents/Planet 6 Resolume Apps/plans/PLUGINS.md` → "P6 Overlay pack";
shared rules in `P6-CONTRACT.md` next to it.

This repo is separate from the Advanced Output plugins
(`~/Documents/resolume_sequance_plugins`, GitHub
`planet-6/advanced-output-plugins`) because none of these read slices. Its
`CLAUDE.md` is still the reference for the FFGL rules below — most of them
were learned there the hard way.

## Layout: one standalone CMake project per effect

| Folder | Arena name | ID | Tests | GPU at 1080p / 4K, defaults (wall time, ms per frame, M3 Pro, 2026-12-13; a plain copy pass is 0.16 / 0.53) |
|---|---|---|---|---|
| `Difference/` | P6 Overlay Diff | `P6DF` | 119 | 0.56 / 2.11 (Clip); Output Difference 0.77 / 2.94 |
| `Film/` | P6 Overlay Film | `P6FM` | 194 | 0.65 / 2.31 |
| `Displace/` | P6 Overlay Fluid | `P6DP` | 199 | 0.24 / 0.80; Smear 0.62 / 2.31 |
| `SlitScan/` | P6 Overlay Slit | `P6SS` | 275 | 0.35 / 1.20, 318 MB VRAM at 1080p |
| `LumaHeat/` | P6 Overlay Heat | `P6LH` | 306 | 0.33 / 1.16 |
| `Painting/` | P6 Overlay Paint | `P6PT` | 202 | 0.64 / 2.37 at Quarter; Half 1.10 / 4.34; Full 3.32 / 13.1 |
| `LumaLines/` | P6 Overlay Lines | `P6LL` | 306 | 0.74 / 2.10; 480 lines 1.82 / 3.71 |
| `LumaPoints/` | P6 Overlay Point | `P6LP` | 293 | 0.56 / 1.71; Density 480 0.94 / 2.11 |
| `Datamosh/` | P6 Overlay Mosh | `P6DM` | 168 | 1.15 / 3.89, about 15 % less on mostly black content; ~50 MB VRAM at 1080p |
| `PixelSort/` | P6 Overlay Sort | `P6PS` | 305 | 1.18 / 4.27 (exact sort), about 15 % less on mostly black content; 45° 1.86 / 7.32 |
| `BlobTrack/` | P6 Overlay Blobs | `P6BT` | 303 | 0.37 / 1.37 + ~0.2 ms CPU (async readback) |
| `Glass/` | P6 Overlay Glass | `P6GL` | 5280 | 1.0 to 1.6 / 3.4 to 5.3 by glass and layout (2026-12-24, TouchDesigner open); 1280x512 0.36 to 0.57 |

Display names were "P6 …", then "Planet 6 …", and became "P6 Overlay …" on
2026-12-02 at the user's request. The prefix leaves 5 of FFGL's 16 characters,
so Liquid became Fluid and Points became Point. IDs did not change.

**The performance review (2026-12-02) found the same host-side costs in every
effect** — check any new one for them first: the SDK's `FFGLShader::Set( name )`
calls `glGetUniformLocation` on every call (cache locations at `InitGL`); one
shared FBO re-attached per pass (an own FBO per target measured no faster in
wall time on the M3 Pro, and in Film it kept the glow pyramid resident, +7 MB
at 4K, so per-pass attach is fine); host FBO /
viewport / blend saved and restored around every pass instead of once per
frame; no Mix 0 early-out; and **unused samplers bound to texture 0**, which
makes Apple's GL log "unloadable texture" and fall back to a slower path (bind
a real stand-in). Painting additionally rebuilt a full RGBA16F mip chain every
frame.

**GL_TIME_ELAPSED timer queries mis-measure on this GPU** (Apple's GL on
Metal: they moved with changes that wall time showed did nothing, e.g. the
2026-12-13 per-pass clears), so benches must use wall time: blocks of frames
back to back with a `glFinish` after each block, builds alternated in separate
processes, compared against a baseline in the same run (Arena and other
processes share the GPU). The table above is such a bench (fresh instance per
setting, 4 rotating moving inputs, blocks of 12 frames, median of 20 blocks,
median of 5 alternated rounds); the suites' own printed timings are timer
queries and only a coarse guard.

All but Glass (2026-12-24, tried in Arena) were built on 2026-12-02 (the last four after the review, with its lessons applied from the start) and verified offscreen only; **none has been
loaded in Arena yet**. Each folder's `CLAUDE.md` has a "what to test in Arena"
list and the overlap with Arena's built-ins (Arena has its own Heat,
Kuwahara, Bloom and Displace effects and a SlitScanner; the reasons these
exist anyway are recorded there).

**Licence: GPL-3.0** (decided by the user, 2026-12-02), because `LumaHeat`'s
Ironbow / Rainbow / Rainbow HC / Glowbow palettes come from the R package
Thermimage, which is GPL-3.0. Anything copied in from elsewhere must be
GPL-3-compatible. GitHub: `planet-6/overlay-plugins` (public).

Each folder has its own `project()`, `build/`, `install_dev` target, sources,
shaders and test suite, and **its own copies** of anything shared-shaped
(the offscreen test harness, the `OffscreenTarget` helper, the BPM/units
maths). That is deliberate, the same independence rule as the Advanced Output
repo: editing one effect can never break another loaded in the same Arena.
Only tooling is shared, reached through `REPO_ROOT = ..`:

- `vendor/ffgl/` — Resolume's FFGL 2.x SDK (submodule, pinned to the same
  commit as the other Planet 6 repos)
- `cmake/Info.plist.in`, `scripts/install_dev.sh` — copies of the Advanced
  Output repo's

Clone with `--recurse-submodules`. Build one effect:

```sh
cmake -S Difference -B Difference/build
cmake --build Difference/build --target install_dev
Difference/tools/run_tests.sh
```

`Difference/` was built first and is the template: its `CLAUDE.md`,
`src/DifferencePlugin.cpp` and `tools/test_difference.cpp` show every pattern
below in working form.

## Rules every effect here follows

- **IDs are permanent.** Arena stores a plugin by its 4-char ID, never its
  name. All use a `P6` prefix; the list is in the table above. Names are
  "P6 Overlay …" and must fit FFGL's 16 characters.
- **Ranged parameters speak real units** (`AddRangedParam`: `FF_TYPE_STANDARD`
  + the default-clamp workaround + `SetParamRange`). No normalise/denormalise
  pairs — that bug hid behind the defaults in five plugins.
- **Counts are sliders** (`FF_TYPE_STANDARD`, rounded where used), never
  `FF_TYPE_INTEGER` (Arena draws an un-draggable stepper).
- **Panel order = index; lists are append-only** from first release. No
  `SetParamGroup` (Arena renders groups collapsed); one exception, the
  user's call: the chase controls at the bottom of Glass.
- **Ranges are what a show uses**, defaults look good the moment the effect is
  added. A slider is dragged, so a wider range is a coarser mouse.
- **Time parameters** offer `Unit` = Frames / Seconds / Beats (that order,
  Seconds default), relabel the slider ("Decay (beats)"), take BPM from the
  SDK's `bpm` (`SetBeatInfo`) through a sanitiser, and are frame-rate
  independent.
- **A declared default is part of every saved show** (Arena only stores values
  that differ from it). Changing one later silently changes old compositions.
- **Setters never return `FF_FAIL`** (the SDK deletes the instance before
  `InitGL`, silently) and run on another thread: anything that reallocates is
  done on the render thread or under a recursive mutex.
- **Input is premultiplied and padded**: sample through `MaxUV`, clamp every
  tap to the picture (Difference's edge trap), keep alpha.
- **Feedback buffers are RGBA16F**; host FBO, viewport, blend (and any other
  GL state) are restored before the output pass.
- **Shaders load from disk at `InitGL`**: after a shader edit the effect has to
  be removed and re-added in Arena (or Arena restarted).
- **Verify offscreen before Arena**: every effect's `tools/run_tests.sh` drives
  the real plugin class and shaders in a CGL context with a padded input and a
  bound host FBO, and writes PNG snapshots to `build/tests/`.

## Working norms

The user (Gregor) writes Slovene; answer in Slovene, code and docs in English.
The user tests in Arena and reports back; what they see is ground truth,
what they think caused it is a hypothesis. Commit only when asked, pathspec-limited.
