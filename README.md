# Planet 6 Overlay effects

Twelve FFGL 2.x video effects for **Resolume Arena on macOS** that you put on
any clip, layer, group or the composition, like a built-in effect. No camera,
no depth sensor, no companion app and no Advanced Output: each one works on the
picture under it.

| Effect (name in Arena) | ID | What it does |
|---|---|---|
| **P6 Overlay Diff** | `P6DF` | Only what moves in the clip shows; still parts fade to black. |
| **P6 Overlay Film** | `P6FM` | Film grain, glow, halation (the red-orange fringe around highlights) and short light trails. |
| **P6 Overlay Fluid** | `P6DP` | The picture flows like liquid, pushed by animated curl noise or by its own brightness, with an optional ink-in-water smear. |
| **P6 Overlay Slit** | `P6SS` | Every row (or column, ring, angle or brightness level) comes from a different moment in time. |
| **P6 Overlay Heat** | `P6LH` | Thermal-camera colouring: a gradient map by brightness, with real FLIR palettes, optional heat from movement. |
| **P6 Overlay Paint** | `P6PT` | A live oil painting: anisotropic Kuwahara strokes that follow the edges, brush and canvas texture. |
| **P6 Overlay Lines** | `P6LL` | Rutt-Etra: the picture as horizontal scan lines lifted into 3D by brightness. |
| **P6 Overlay Point** | `P6LP` | The clip as a point cloud in space: brightness pushes points forward, the view orbits on its own. |
| **P6 Overlay Mosh** | `P6DM` | Datamosh: the picture melts into its own motion and snaps clean on an I-frame (button or every N beats). |
| **P6 Overlay Sort** | `P6PS` | Pixel sorting: within a brightness band, pixels are sorted into streaks along any angle. |
| **P6 Overlay Blobs** | `P6BT` | Blob tracking: boxes, lines and labels follow the bright, moving or coloured parts of the clip. |
| **P6 Overlay Glass** | `P6GL` | Everything below plays behind real-looking glass: windows, ribs, prisms, frost or your own SVG shapes, with a chase and strobe on the beat. |

Resolume stores an effect in a composition by its 4-character ID, never its
name, so the IDs above never change.

## Download and use

Ready-made bundles (universal: Apple Silicon and Intel, macOS 11 or later) are
on the **[latest release](https://github.com/planet-6/overlay-plugins/releases/latest)**:
`P6-Overlay-<version>-macOS.zip` has all twelve, the other zips one effect each.

1. Quit Resolume. Unzip the download and double-click **`Install.command`**.
   It copies the bundles into `~/Documents/Resolume Arena/Extra Effects/` and
   `~/Documents/Resolume Avenue/Extra Effects/`, whichever exist (the Arena
   one is created if neither does), moves older copies to the
   Trash, removes the download quarantine and checks the signatures. If macOS
   blocks it as "from an unidentified developer": *System Settings → Privacy
   & Security → Open Anyway* (on macOS 14 and earlier also Control-click >
   Open). Allow Terminal to access the Documents folder if asked.
2. Or by hand: copy the `.bundle` files into
   `~/Documents/Resolume Arena/Extra Effects/` (Avenue: `Resolume Avenue`)
   and remove the quarantine.
   The bundles are ad-hoc signed, **not notarized**, so macOS refuses to load
   them into Arena until you run (in Terminal; "No such file" for an effect
   you did not copy is harmless):

   ```sh
   xattr -dr com.apple.quarantine ~/Documents/Resolume\ Arena/Extra\ Effects/{BlobTrack,Datamosh,Difference,Displace,Film,Glass,LumaHeat,LumaLines,LumaPoints,Painting,PixelSort,SlitScan}.bundle
   ```

3. Start Arena. The effects are under **Effects** as "P6 Overlay ...".
   Another plugin folder can be added in Resolume's Preferences (Video).

Each zip also has `INSTALL.txt` (including uninstalling) and a `USER-GUIDE.md`
(the "Using the effects" part below).

## Build from source and develop

Requirements: **macOS**, **Xcode Command Line Tools** (`xcode-select --install`),
**CMake 3.21+** (`brew install cmake`) and Resolume Arena (or Avenue).

Clone with submodules (the FFGL SDK comes in that way):

```sh
git clone --recurse-submodules https://github.com/planet-6/overlay-plugins.git
cd overlay-plugins
```

Each effect is an independent CMake project with its own `build/` and
`install_dev` target. One effect:

```sh
cmake -S Difference -B Difference/build
cmake --build Difference/build --target install_dev
```

All twelve:

```sh
for p in Difference Film Displace SlitScan LumaHeat Painting LumaLines \
         LumaPoints Datamosh PixelSort BlobTrack Glass; do
    cmake -S "$p" -B "$p/build"
    cmake --build "$p/build" --target install_dev
done
```

Builds are Release (`-O3`) for the Mac you build on, unless you pass
`-DCMAKE_BUILD_TYPE=Debug`, and every build ad-hoc signs the whole bundle
(Arena refuses a bundle with only the linker's signature). `install_dev` (`scripts/install_dev.sh`)
**symlinks** the bundle into `~/Documents/Resolume/Extra Effects/` (add that
folder in Arena's Preferences once), so a rebuild is live without reinstalling. In Arena: *Preferences → Video → rescan
effects*, or restart Arena.

A development build reads its shaders **from the source folder when an effect
instance loads**. After editing a `.frag`, remove and re-add the effect (or
restart Arena); no rebuild needed.

Every effect has an offscreen test suite that runs the real plugin and its
shaders with no Resolume and no window, and writes PNG snapshots to
`<Effect>/build/tests/`:

```sh
Difference/tools/run_tests.sh
```

### Making a release

```sh
scripts/make_release.sh v1.1.0      # --skip-tests skips the suites
```

refuses a working tree with uncommitted changes (unless `--allow-dirty`) and
builds every effect again in its own `<Effect>/build-release/` (the dev
bundles in `build/` that Arena loads through symlinks are not rebuilt; the
test suites still write to `build/tests/`): universal arm64 + x86_64,
macOS 11+, shaders copied into the bundle (`-DP6_RELEASE_BUNDLE=ON`), version
in `Info.plist`. It ad-hoc signs and verifies each bundle (`lipo`,
`codesign --verify --deep --strict`), loads and renders it in a small host
(`scripts/bundle_smoke.cpp`), runs the test suites one after another, and
writes the zips (bundles, `release/Install.command`, `release/INSTALL.txt`
and a `USER-GUIDE.md` cut from this README), `SHA256SUMS` and
`RELEASE_NOTES.md` (from `release/notes/<version>.md`) to `dist/<version>/`. Tagging and publishing the
GitHub release stay manual.

## Using the effects

Everything below is in the effect's own panel, top to bottom. Ranged values are
in real units: the number on the slider is the number the effect uses.

**Time controls** (Decay, Trails, Delay, Period, Smear, Heat Decay, Orbit
Period, Refresh, Heal, Settle, Adapt, Smoothing, Linger) come with a
**Unit**: Frames, Seconds (default) or **Beats**, which follow Arena's BPM. The
slider's label shows the unit, e.g. *Decay (beats)*. Times are the same at any
frame rate.

**Mix** (0–100 %) is the last control of every effect except Glass: 0 gives the
untouched input back exactly.

### P6 Overlay Diff

| Control | Range | Default | |
|---|---|---|---|
| Threshold | 0 – 0.5 | 0.04 | Changes smaller than this are noise (compression, grain) and ignored. |
| Gain | 1 – 10 | 3 | Amplifies the movement so small motion shows. |
| Softness | 0 – 8 px | 1 | Blurs the difference before the threshold: single-pixel shimmer cancels, real movement stays. |
| Decay | 0 – 8 | 0.5 s | How long a moved part stays visible (time to fall to 1 %). 0 = only this frame's movement. |
| Unit | Frames / Seconds / Beats | Seconds | |
| Output | Clip / Difference / Mask | Clip | Clip: the clip where it moved, black elsewhere. Difference: the coloured difference. Mask: white where it moved. |
| Mix | 0 – 100 % | 100 | |

### P6 Overlay Film

| Control | Range | Default | |
|---|---|---|---|
| Grain | 0 – 100 % | 30 | Strongest in the mid-tones; pure black and white stay clean. |
| Grain Size | 1 – 4 px | 1.5 | |
| Grain Color | 0 – 100 % | 15 | 0 = monochrome grain, 100 = separate grain per channel. |
| Threshold | 0 – 1 | 0.65 | What counts as a highlight for Glow, Halation and Trails. |
| Glow / Glow Size | 0 – 100 % | 30 / 50 | Bloom, screened over the picture. |
| Halation / Halation Size | 0 – 100 % | 40 / 35 | Red-orange fringe *around* highlights, not on them. |
| Halation Hue | 0 – 100 % | 35 | 0 = deep red, 100 = orange. |
| Trails | 0 – 4 | 0.15 s | Afterimage of highlights only; 0 = off. |
| Unit | Frames / Seconds / Beats | Seconds | |
| Mix | 0 – 100 % | 100 | |

### P6 Overlay Fluid

| Control | Range | Default | |
|---|---|---|---|
| Source | Noise / Luma | Noise | Animated flow noise, or the clip's own brightness. |
| Amount | 0 – 200 px | 24 | How far the picture moves (a soft limit). |
| Scale | 16 – 1024 px | 320 | Size of one swirl (Noise) / smoothing of the brightness (Luma). |
| Detail | 1 – 5 | 1.5 | Noise octaves (Noise only). |
| Angle | 0 – 360° | 90 | 0 = push away from bright, 90 = swirl / slide along outlines, 180 = pull. |
| Period | 0 – 16 | 4 s | Time for the pattern to change once; 0 = frozen. |
| Smear | 0 – 8 | 0 | Ink-in-water feedback: time for a smear to fade; 0 = off. |
| Unit | Frames / Seconds / Beats | Seconds | Applies to Period and Smear. |
| Drift / Direction | 0 – 2 / 0 – 360° | 0 / 270 | Lets the pattern and smear stream in one direction (270 = down). |
| Edge | Mirror / Clamp | Mirror | What a lookup past the picture edge shows. |
| Mix | 0 – 100 % | 100 | |

### P6 Overlay Slit

| Control | Range | Default | |
|---|---|---|---|
| Delay | 0 – 16 | 1 s | How late the most delayed part plays. 0 = passthrough. |
| Unit | Frames / Seconds / Beats | Seconds | |
| Map | Rows / Columns / Radius / Angle / Luma | Rows | What picks each pixel's time. Rows: top live, bottom Delay late. Luma: brightness picks it. |
| Reverse | on / off | off | Flip the map. |
| Curve | −1 – 1 | 0 | Bends the ramp; 0 = linear. |
| Steps | 0 – 32 | 0 | Below 2 = smooth; above = that many hard bands. |
| Center X / Y | 0 – 100 % | 50 / 50 | Centre for Radius and Angle (Y from the top). |
| Quality | 10 – 100 % | 75 | Resolution of the stored history; lower = less video memory. |
| Mix | 0 – 100 % | 100 | |

Right after it starts, the delayed part holds the oldest frame it has until
enough history exists — a freeze, never a black flash. Stopping the clip for
more than half a second clears the history.

### P6 Overlay Heat

| Control | Range | Default | |
|---|---|---|---|
| Palette | Ironbow, Rainbow, Rainbow HC, White Hot, Black Hot, Arctic, Lava, Glowbow, Inferno, Magma | Ironbow | |
| Low / High | 0 – 1 | 0.05 / 0.95 | Which brightness is "cold" and which "hot". High below Low inverts. |
| Gamma | 0.25 – 1.75 | 1 | |
| Blur | 0 – 32 px | 4 | Thermal sensors are soft. |
| Noise | 0 – 100 % | 10 | Sensor grain. |
| Motion | 0 – 100 % | 0 | Moving parts get hotter. |
| Heat Decay | 0 – 8 | 1 s | How long movement stays hot. |
| Unit | Frames / Seconds / Beats | Seconds | |
| Mix | 0 – 100 % | 100 | |

Transparent parts of the clip stay transparent.

### P6 Overlay Paint

| Control | Range | Default | |
|---|---|---|---|
| Radius | 2 – 32 px | 10 | Brush size. |
| Stretch | 0 – 3 | 1 | How long the strokes are along the edges; 0 = round brush. |
| Sharpness | 1 – 16 | 8 | |
| Hardness | 1 – 32 | 8 | |
| Brush | 0 – 100 % | 40 | Bristle streaks along the strokes. |
| Canvas | 0 – 100 % | 15 | Canvas weave. |
| Edges | 0 – 100 % | 30 | Dark accents on edges. |
| Saturation | 0 – 200 % | 115 | |
| Quality | Full / Half / Quarter | Quarter | Resolution the painting is computed at. Quarter is the cheap default; Half is a little crisper on outlines; Full costs about 4× Quarter. |
| Mix | 0 – 100 % | 100 | |

### P6 Overlay Lines

| Control | Range | Default | |
|---|---|---|---|
| Lines | 8 – 480 | 100 | |
| Height | 0 – 50 % | 10 | How far white lifts a line, as a share of the frame height. |
| Thickness | 0.5 – 12 px | 1.5 | |
| Tilt | 0 – 75° | 30 | 0 = flat, face-on. |
| Rotate | −60 – 60° | 0 | |
| Zoom | 50 – 200 % | 100 | |
| Smoothing | 0 – 32 px | 2 | Brightness averaged along the line. |
| Invert | on / off | off | Dark lifts instead of bright. |
| Hidden Lines | Hide / Show | Hide | Hide: ridges hide the lines behind them. Show: every line visible, like the original hardware. |
| Color | White / Source / Luma / Tint | White | |
| Tint | colour | phosphor green | Used when Color = Tint. |
| Glow | 0 – 100 % | 30 | |
| Background | Black / Clip / Transparent | Black | |
| Clip Level | 0 – 100 % | 30 | Brightness of the clip when Background = Clip. |
| Mix | 0 – 100 % | 100 | |

### P6 Overlay Point

| Control | Range | Default | |
|---|---|---|---|
| Density | 16 – 480 | 160 | Points across; rows follow the picture's shape. |
| Point Size | 0.5 – 16 px | 4 | |
| Size by Brightness | 0 – 100 % | 50 | Bright points bigger. |
| Shape | Round / Square / Soft | Round | |
| Depth | 0 – 100 % | 30 | How far white comes forward, as a share of the frame height. |
| Invert | on / off | off | Dark comes forward instead. |
| Threshold | 0 – 100 % | 8 | Points darker than this are dropped. |
| Jitter | 0 – 100 % | 0 | Fixed random offset per point. |
| Tilt / Rotate | −90 – 90° / −180 – 180° | 10 / 0 | |
| Orbit | Off / Swing / Spin | Swing | Moves the view on its own: a slow figure eight, or a full turn. |
| Orbit Period | 0 – 32 | 8 s | Time for one orbit; 0 = frozen. |
| Orbit Range | 0 – 90° | 30 | How far Swing turns. |
| Unit | Frames / Seconds / Beats | Seconds | |
| Zoom / FOV | 50 – 300 % / 10 – 90° | 100 / 40 | FOV is a dolly zoom: the picture always fills the frame. |
| Color | Source / White / Tint / Luma | Source | |
| Tint | colour | blue | Used when Color = Tint. |
| Blend | Additive / Solid | Additive | Solid: near points hide the ones behind. |
| Glow | 0 – 100 % | 40 | |
| Background / Clip Level | Black / Clip / Transparent, 0 – 100 % | Black, 20 | |
| Mix | 0 – 100 % | 100 | |

### P6 Overlay Mosh

| Control | Range | Default | |
|---|---|---|---|
| I-Frame | button | | One clean frame now (map it to MIDI). |
| Refresh | 0 – 16 | 2 s | Automatic I-frame interval; 0 = button only. In Beats it lands on Arena's beat grid. |
| Heal | 0 – 16 | 0 | Average time before a block snaps back to the clip at random; 0 = never. |
| Unit | Frames / Seconds / Beats | Seconds | |
| Amount | 0 – 200 % | 100 | How far the picture is pushed by the motion. |
| Bloom | 0 – 100 % | 0 | Motion memory: 100 keeps applying the last motion (the classic "bloom"). |
| Bleed | 0 – 100 % | 30 | How much of the clip's own change shows through. |
| Threshold | 0 – 0.2 | 0.12 | Blocks the motion can't explain snap back to the clip; 0.2 = never. |
| Block Size | 8 – 64 px | 16 | Macroblock size. |
| Motion | Blocks / Smooth | Blocks | |
| Mix | 0 – 100 % | 100 | |

A hard cut in the clip counts as a deleted I-frame: the old shot stays and is
dragged around by the new shot's motion until the next I-frame.

### P6 Overlay Sort

| Control | Range | Default | |
|---|---|---|---|
| Low / High | 0 – 1 | 0.30 / 1.0 | The band of pixels that get sorted. Low above High sorts the outside of the band. |
| Mask By | Luma / Hue / Saturation | Luma | What the band measures. |
| Sort By | Luma / Hue / Saturation | Luma | What the pixels are ordered by. |
| Angle | 0 – 360° | 90 (down) | Direction of the streaks, clockwise from right. |
| Reverse | on / off | off | |
| Length | 8 – 1024 px | 256 | Longest streak. |
| Randomness | 0 – 100 % | 50 | Varies streak length and the band per line. |
| Feather | 0 – 64 px | 0 | Fades the ends of each streak. |
| Mode | Sort / Progressive | Sort | Progressive sorts gradually and keeps going. |
| Settle | 0 – 16 | 2 s | Progressive only: time to reach a full sort. |
| Unit | Frames / Seconds / Beats | Seconds | Progressive only. |
| Mix | 0 – 100 % | 100 | |

### P6 Overlay Blobs

| Control | Range | Default | |
|---|---|---|---|
| Source | Brightness / Motion / Color / Darkness | Brightness | What counts as a blob. |
| Threshold | 0 – 1 | 0.5 | |
| Softness | 0 – 4 | 1 | Blurs the mask first so blobs don't break up. |
| Key Hue | 0 – 360° | 0 | Color source only. |
| Adapt | 0 – 8 | 1 s | Motion source only: how fast the background is learned; 0 = frame difference. |
| Min Size / Max Size | 0 – 20 / 5 – 100 % | 2 / 60 | Of the frame height. |
| Max Blobs | 1 – 64 | 16 | |
| Max Move | 1 – 50 % | 20 | Further than this between frames counts as a new blob. |
| Smoothing | 0 – 2 | 0.05 s | Calms jitter without trailing fast moves. |
| Linger | 0 – 4 | 0.3 s | A lost blob keeps its ID this long. |
| Unit | Frames / Seconds / Beats | Seconds | |
| Style | Box / Corners / Circle / Crosshair | Box | |
| Fill | None / Tint / Invert | None | |
| Lines | None / Nearest / All / Chain | Nearest | Connections between blobs. |
| Labels | None / ID / Coordinates / Size / All | ID | |
| Color | colour | white | |
| Line Width | 0.5 – 8 px | 2 | |
| Font Size | 1 – 6 | 2 | |
| Background | Clip / Dimmed / Black / Transparent | Clip | |
| Mix | 0 – 100 % | 100 | |

The marks follow the picture one frame late: the mask is read back from the
GPU asynchronously so Arena never waits for it.

### P6 Overlay Glass

Drop it into an **empty clip slot on a layer above the videos**: it then gets
everything below it and draws it as if it played behind glass. Keep the blend
mode on Alpha at 100 % opacity. It also works on a group, a layer or the
composition.

| Control | Range | Default | |
|---|---|---|---|
| Glass | Clear, Prism, Wide Ribs, Fine Ribs, Cross Ribs, Water, Glass Block, Soft Frost, Heavy Frost, Smoked | Wide Ribs | |
| Layout | Full Wall, Five Windows, Eight Slabs, Overlap, Lamellas, Slanted, Lens, Portal, Shards, Long Strips, Open Centre, Five Arches, Shape File | Five Windows | |
| Shape File | .svg / .png | | Layout = Shape File: your own windows. SVG: every shape is one pane. PNG: white panes on black. Saving the file again updates the wall. Convert text to outlines and expand symbols first. |
| Window Width / Height | 40 – 160 % | 100 | Shown only for layouts where they do something. |
| Between Panes | Black / Dim Video / Video / Transparent | Black | |
| Refraction | 0 – 200 % | 100 | How far the glass bends the picture. |
| Pattern Size | 50 – 200 % | 100 | Width of ribs, waves and blocks. |
| Frost | 0 – 100 % | 0 | Adds frost to any glass. |
| Rainbow | 0 – 200 % | 100 | Prism only: colour fringes. |
| Edges / Reflections | 0 – 200 % | 100 | |
| Light Drift | 0 – 100 % | 25 | How fast the reflections wander. |
| Darken | 0 – 100 % | 0 | |

**Chase / Strobe** is a group at the bottom of the panel; click its name to open
it. It lights the panes on Arena's beat (four beats per bar), over exactly as many panes as
the layout or your file has. The other controls appear once a pattern is chosen.

| Control | Range | Default | |
|---|---|---|---|
| Chase | Off; Run, Ping-Pong, Rings, Centre Out, Odd / Even, Random, Strobe, Impact; Wave, Wave Out, Twinkle, Breathe; Sweep, Flow, Ripple | Off | Steps from pane to pane; waves over whole panes; light that also travels inside a pane. |
| Chase Step | 4, 2, 1, 1/2, 1/4, 1/8 Beat | 1 Beat | Waves, Sweep and Impact take four steps per cycle. |
| Chase Fade In | 0 – 100 % | 0 | The peak is always on the beat; the fade starts before it. |
| Chase Decay | 0 – 400 % | 100 | In steps: 0 = hard off, above 100 leaves a tail over several panes. For the sharpest strobe use 0. |
| Wave Size | 25 – 300 % | 100 | |
| Chase Reverse | on / off | off | |
| Chase Amount | 0 – 100 % | 100 | |
| Off Level | 0 – 100 % | 100 | How far an unlit pane goes dark: 100 = black, 0 = the video stays and only Flash Light shows. |
| Flash Light | 0 – 200 % | 30 | Extra light in the colour of the video. |

> **Warning: flashing light.** Strobe and other fast patterns can flash the whole
> wall far more than three times per second (16 per second at 1/8 Beat and 120
> BPM). That can trigger seizures in people with photosensitive epilepsy. The
> effect does not limit it: warn the audience and keep it short.

## Repository layout

```
Difference/ Film/ Displace/ SlitScan/        twelve standalone
LumaHeat/ Painting/ LumaLines/ LumaPoints/   projects, each
Datamosh/ PixelSort/ BlobTrack/ Glass/
  src/  shaders/  tools/  CMakeLists.txt  CLAUDE.md
vendor/ffgl/                                 FFGL SDK (submodule)
cmake/Info.plist.in   scripts/                shared tooling
release/                                     Install.command, INSTALL.txt, notes
```

Each effect's `CLAUDE.md` holds the reasoning behind it, the traps found on the
way and how it was verified.

## License

GPL-3.0 — see `LICENSE`. P6 Overlay Heat's Ironbow, Rainbow, Rainbow HC and
Glowbow palettes come from the R package
[Thermimage](https://github.com/gtatters/Thermimage) (GPL-3.0), which extracted
them from FLIR camera files; Inferno and Magma are matplotlib's (CC0). P6
Overlay Glass reads SVG files with [NanoSVG](https://github.com/memononen/nanosvg)
(zlib licence, one marked change, `Glass/vendor/nanosvg`). The
FFGL SDK in `vendor/ffgl` is Resolume's, under its own BSD-style licence.
