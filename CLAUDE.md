# Working notes for this repo

Hard-won context. Most of these cost real time to discover.

## Build

`make -j4`. Header dependencies ARE tracked (`-MMD -MP`), so a `.h` change
rebuilds its dependents — `make clean` is no longer needed. Before that fix,
editing a header silently left stale objects linked against an old struct
layout, which did not fail to build, it **segfaulted at runtime**.

Build artefacts (`*.o`, `bin/`) are gitignored and untracked. They used to be
committed, which is what caused segfaults on other machines after a pull.

## The goal is the ILLUSION of a galaxy, not a model of one

We are not simulating a galaxy. We are building something that LOOKS like one,
cheaply, and those are different jobs with different right answers.

A real galaxy has a hundred billion stars; a scene here has 20 000. At five
million times under-sampled, no particle in this renderer "is" a star, and no
sprite "is" a dust cloud — each one stands in for an enormous number of things
it is not. So a rule that would be correct for the thing being depicted is not
automatically correct for the thing being drawn. **You cannot treat dust as
dust.** Dust here is a texture on the star field, and its job is to read as dust
at a glance, not to obey an extinction law per sample.

What the picture is actually made of:

- Brightness comes from sprites OVERLAPPING, not from any 1/d² term.
- Dust is a field sampled per particle in the vertex shader, not a medium.
- Distance falloff is a look dial, chosen for how deep you can see.
- An object too small to resolve is drawn with fewer points on purpose.

None of that is an approximation waiting to be improved. It IS the rendering
model, and it is what makes 20 000 points read as a galaxy.

**Cheap is part of the goal, not a constraint bolted on afterwards.** A
technique that looks right and costs too much has failed at the actual task.
The reason the sprite dust works is that the field is evaluated once per
particle in a vertex shader and nothing per pixel; the reason marched volumetric
dust keeps losing is that it costs per pixel for structure that averages away.

Every physics-first idea tried here has been deleted after the fact: volumetric
dust (twice), dark-matter particles, `uSampleWeight`, arc ribbons (flux-exact to
3.1% and rejected on sight, because thin exact arcs lost the sprite overlap that
makes dust read as solid), lighting dust from `vRim`, and the ridged dust field
below. Every one of them was more faithful to the real thing and made the
picture worse.

So: when correctness and the picture disagree, the picture wins, and the correct
thing is the one to throw away. Do not offer "more realistic" as a reason on its
own — say what it will look like, and what it will cost.

## Run the harness WHEN ASKED — the user decides, not you

**The user says when to test.** They almost always ask explicitly, and that ask
is the trigger. Deciding on your own that a change "needs verifying" is how a
two-line edit turns into forty minutes of captures the user is waiting through.

Default otherwise: build it, and either open the app or hand it over. This is a
renderer; the product is the picture, and the person who can judge it is the one
reading this to you.

Where it genuinely earns its place is a long unattended run — the user is away
for hours and something has to notice a change that broke the picture while
nobody was watching. Even then the instruction is usually "check it yourself
before you give it to me", which means LOOK at the render, not compute a
statistic about it.

Things that are NOT required before handing work over, and that have wasted
real hours of the user's time when treated as if they were:

- Building a control from HEAD and byte-comparing against it.
- Rendering the three reference scenes and quoting their mean luminance.
- Sweeping a constant against a target number.
- Re-running anything "to be sure" once it already built and ran.

A mean luminance is not the look and cannot tell you whether an image got
better — that judgement is the user's, and on this project their reading has
been right and mine wrong every time the two disagreed. Measure only when there
is a specific number in question (a memory ceiling, a frame time, "did this
change a scene it should not have touched"), and say what the number is FOR.

Also: **a capped measurement proves nothing.** A `--compare` run that takes 90 s
for 90 frames is bound by swap, not by work, so timing it cannot detect added
GPU cost. This was reported as "costs nothing" once; it did not.

## Headless verification harness

```
./bin/blackholesim --compare [dx dy dz]      # renders to /tmp/cmp_*.png, then exits
```
Writes `/tmp/cmp_raster.png` (640x360), `/tmp/cmp_rt.png`, and a geodesic parity
pair at 256x144. Optional args offset the camera.

Env gates:
| var | effect |
|---|---|
| `RASTER_ONLY=1` | skip all RT captures |
| `SKIP_GEO=1` | skip the geodesic pair |
| `SKIP_RASTER=1` | skip the raster capture (RT isolation) |
| `RIM_DEBUG=1` | dump the dust density map to /tmp/dens_sharp.pgm |
| `STARDEBUG=1` | log starfield chunks visible / stars drawn |
| `STARDEBUG2=1` | log the top LOD allocations |
| `STARDEBUG3=1` | log draw counts for galaxies holding dynamic detail |
| `PROJECT=<path>` | load a specific project |
| `COMPARE_FRAMES=<n>` | capture at frame n instead of 90 (90 is past the settling event — see the traps below) |
| `SAVE_PROJECT=<path>` | save the scene as a project at compare-exit (round-trip tests) |
| `CLOUD_DRAW_SORT=0` | keep list-order cloud draws (measure the far-to-near sort) |
| `UNIVERSE_TEST=<n>` | build a procedural universe at startup |
| `UNIVERSE_RADIUS=<Gly>`, `UNIVERSE_STARS=<n>` | override universe params |
| `UNIVERSE_DETAIL=<n>` | dynamic star density: star count up close, 0 = freeze LOD |
| `UNIVERSE_ROT=x,y,z` | rotate every generated galaxy (degrees) |
| `UNIVERSE_TEMP=<K>` | recolour every generated galaxy at creation |
| `UNIVERSE_PHYS=<n>` | enable physics on the first n galaxies (promote path). NOTE: the camera is never parked at those, so this cannot reproduce anything that needs materialised contents |
| `UNIVERSE_PHYS_IDX=<gi>` | physics on ONE named galaxy (gi = the number in its name minus 1) |
| `UNIVERSE_PHYS_CAM=1` | physics on the galaxy the camera was parked at |
| `SIM_SPEED=<x>` | set the time step headlessly (it lives behind a UI slider and a Save modal, so PLAY alone could never move the clock) |
| `SIM_AUTO=1` | press Auto: dt = the largest simulated cloud's T / autoStepsPerOrbit, then Save |
| `UNIVERSE_DEMOTE=1` | drop physics again at frame 2 (promote->demote round-trip) |
| `UNIVERSE_CONTENTS=1` | pool occupancy per frame: holes / nebulae / stars / planets, nearest body, edits |
| `UNIVERSE_BODY=star:<AU>` or `planet:<AU>` | park the camera that far from the galaxy's first notable star, or its first planet |
| `UNIVERSE_MOVE=1` | nudge the nearest generated body at frame 6 (exercises the edit-and-remember path) |
| `IMPOSTOR_DEBUG=1` | log each far-object point sprite: screen size, sprite size, fade, colour |
| `EDIT_TEMP=<K>` | set every cloud's temperature MID-SESSION at frame 2 (live-edit test) |
| `EDIT_TEMP_OUT=<K>` | same, but only clouds outside the universe |
| `CAM_ANCHOR=0` | freeze the camera anchor at 0 (pre-anchor absolute-double camera) |
| `UNIVERSE_CAM_DIST=<AU>` | park the camera this far from the galaxy (8 = inside the core) |
| `LOD_JUMP=<frac>` | view share above which a galaxy jumps straight to its target rung (default 0.15; 0 = old pure-doubling ladder) |
| `DUST_DEBUG=1` | log the dust/star-hash scale each cloud renders with |
| `BRING_TEST=1` | "Bring to me" the first cloud at frame 2 and log the framing it produced |
| `SCALE_DEBUG=1` | log the scene scale: focus distance, nearest surface, near plane |
| `NEAR_PIPE=<frac>` | view share above which a galaxy uses the real pipeline (default 0.10; 9 = always sample, 0.001 = never) |
| `STARDEBUG4=1` | far-field ledger per visible chunk: screen radius, samples its size is worth, built, drawn, flux correction |
| `FAR_FALLOFF=<g>` | override the project's Distance Falloff for an A/B (1 = exact flux, which makes anything past a few Gly invisible) |
| `PAUSE_AT=<n>` | pause again at frame n (look at a moment held still) |
| `PLAY=1` | unpause at frame 1 so physics steps between captures; pair `COMPARE_FRAMES=n` with `n+1` to measure temporal flicker |

**The harness uses `harness_imgui.ini`, not `imgui.ini`.** Viewport height feeds
the LOD star budget, and the live app rewrites `imgui.ini` as the user works —
so a shared file makes the same binary render differently depending on what was
happening in another window. That produced a 52.86–55.01 spread on one scene and
a phantom regression hunt. The harness now loads a frozen layout and never
writes it back; universe.json is stable across runs.

**universe.json's saved camera sees NO galaxies** — `STARDEBUG=1` reports "0
chunks visible" on every frame, so its mean luminance measures the rest of the
scene, not the universe. It is a fine determinism check and useless as a
far-field check. For anything about how galaxies look at distance, generate one
and park the camera: `UNIVERSE_TEST=200 UNIVERSE_STARS=20000
UNIVERSE_CAM_DIST=<AU>` (1e10 ≈ the real-pipeline switch, 1e11 ≈ a few pixels,
1e13 ≈ the deep field).

### Traps in the harness

- **Project settings OVERRIDE `settings.json`.** The loader fills missing keys
  with defaults, so editing `settings.json` for an A/B does nothing. Always edit
  `projects/<name>.json` (back it up and restore).
- **Reruns are byte-identical BACK-TO-BACK** (milky_way and UNIVERSE alike,
  verified with `cmp` on the same binary), so a byte compare against a control
  built from the committed source is the test — a mean can hide a large local
  change.
- **The scene is NOT settled after three frames — capture at 90.** Something
  flips ONCE at about frame 41 and then holds forever. A capture taken before
  it and one taken after differ by **33 549 px on milky_way** (59 427 on
  universe), concentrated on the softest edge in the frame: Saturn's ring
  boundary. Frames 2–40 are identical to each other and frames 42+ are
  identical to each other, so it is one discrete event, not drift. It is
  FRAME-driven, not wall-clock — making frames four times slower does not move
  it. This is what used to be blamed on "the environment moving" between a
  control and a candidate captured 20 minutes apart: both were unsettled and
  landed on different sides of frame 41. The harness default `COMPARE_FRAMES`
  is now **90**, which is past it with margin at 720p and 1440p, and a settled
  capture matches across directories, commits and hours. **The mechanism is
  still unidentified** — the obvious suspect, `updateCloudRimFactors`, was
  disproved (`rimConverged` is true from frame 2). Do not lower the default to
  save time; the cost is ~1.2 s on milky_way and ~4.8 s on universe, and a
  33k-pixel phantom is worth far more than that.
- **A blocked run leaves the PREVIOUS run's `/tmp/cmp_raster.png` in place.**
  Renders can block on vsync while the user's live app holds the display; a
  `cp` after that grabs stale data and fabricates a result. `rm -f` the capture
  before each run and check the `[IMG] Saved` line (this trap has produced two
  wrong diagnoses).
- **Pipes hide crashes.** `./bin/blackholesim ... 2>&1 | grep X` swallows the
  "Aborted (core dumped)" line and grep's exit code masks the failure. Run with
  `2>/tmp/log` and check `$?` when results look impossible.
- **Only ever `pkill -f 'blackholesim --compare'`.** A bare pkill kills the
  user's live session.
- **If `--compare` blocks forever right after "Loaded N objects", run it with
  `env -u WAYLAND_DISPLAY`.** Under sway a window that receives no frame
  callbacks blocks in `eglSwapBuffers` (the process sits in `do_poll`); GLFW
  falls back to X11 through Xwayland, which presents on its own. This cost most
  of a day of "the harness is stuck" before it was understood. Renders are
  byte-identical either way.
- **Discard the FIRST run after a rebuild.** It lands outside the noise band
  (46.745 against a 46.67–46.69 baseline; 19.43 against 20.98 on a universe
  scene) and every run after it is stable. Seen twice, both times mistaken for a
  regression. Run twice, keep the second.

## Reference numbers (for the unattended case only — see "When to test at all")

`RASTER_ONLY=1 SKIP_GEO=1 ./bin/blackholesim --compare` on
`projects/milky_way.json` gives a raster mean luminance of **25.318** at the
harness default of **1280x720**, captured at the default frame **90** (at the
old frame-3 default the same scene read 27.704 — see the settling trap above).
Companions: `blackhole.json` **43.939**, `universe.json` **19.444**. The
universe number moved a long way (was 14.538) because its GALAXIES changed
shape — bulge, bar, wider discs, a wider radius range — not because anything
regressed. Back-to-back reruns are byte-identical (`cmp`), so the right test is a
BYTE COMPARE against a control built from the committed source — not a mean,
which hides a large local change.

**The capture height is part of the baseline.** Sprite sizes scale with render
height (see "Sprite sizes are a FRACTION OF RENDER HEIGHT"), so a capture at a
different height is a different picture: thinner dust, weaker haze. 1280x720 is
the user's viewport and the height every project is calibrated at, so a harness
capture and what the user sees are the same image. Changing `CMP_H` changes the
look; an A/B must hold it fixed.

**The number tracks the PROJECT FILE, not just the code.** Before calling a mean
shift a regression, check `git diff projects/milky_way.json` — a retune is not a
bug. The same applies to `projects/universe.json`, which the user re-saves from
the live app: its camera, keyframes and look settings change under you.

`projects/universe.json` is the cost check: ~710 MB peak, ~8.0 s to frame 90.

## Pointing the camera from a script

`camRotation` / `camPitch` / `camRoll` are **RADIANS**, not degrees, and they
are unwrapped for continuity — a saved -18.04 is a camera that was spun round
several times, not 18 of anything. The camera POSITION is `camX/Y/Z = -P`
(position = anchor - translate, and the anchor is 0 in a saved project).

`camMatrix` is the view rotation Rx(pitch)·Ry(yaw), row-major, and the world
direction the camera looks is **minus its third ROW**:

```
forward = ( sin y,  -cos y · sin p,  -cos y · cos p )
```

Inverting that has TWO solutions (`cos y = ±sqrt(fy²+fz²)`); they differ by the
camera being upside down, so take the one with the smaller `|pitch|`. Both
branches reduce to `(0,0,-1)` at yaw = pitch = 0, so a test aimed straight down
-Z will not catch a wrong derivation — always rebuild the forward vector from
the angles you solved and compare it against the one you wanted.

## Keyframes are ONE evaluator, and "smooth 0" means the CHORD, not zero

Every keyframe lane — freecam, spawned cameras, non-simulated planets and
clouds — is played back by `Renderer::EvalKeyframes` (renderer.cpp). It used to
be four separate copies of the bracketing-search-and-lerp, so a change to how
playback feels had to be made four times; there is now exactly one, and the
serializer likewise has ONE writer/reader (`keyframeToJson`/`jsonToKeyframe`)
for all five save sites — two of them used to inline their own copies, which is
how a new per-key field would silently have gone missing from a lane.

The interpolant is cubic Hermite through the keys. Each key carries `smooth`
in [0,1]. **The diamond IS the control**: drag it sideways to retime, drag it
up/down to set smoothness (up = smoother, 90 px for the full range, relative
to the grab so the value never jumps), click to jump. The gesture locks to
whichever axis wins past a 4 px dead zone. There is deliberately NO selection
state — the first version had click-to-select + wheel/slider, and a mode is
what makes every adjustment cost a click. While a drag is live the lane turns
into a curve editor: the path's value against time is drawn THROUGH the
diamonds (which move onto the curve for the duration), so a sharp key reads as
a kink and a smooth one as a bend, and the readout rides above the dragged
diamond. Value = position along the keys' principal axis (power iteration on
the keys' covariance); a lane whose keys share a position falls back to the
angle/zoom with the widest swing. Held ends outside [first, last] are drawn
dim. It lives on the foreground draw list so neighbouring lanes' text cannot
cover it, and it is only visible during the drag. **The drag is applied
BEFORE the curve is sampled** — sampled after the diamond loop it would trail
the mouse by a frame. Its tangent for a segment blends between the
segment's **chord** `(P1 - P0)` at 0 and the Catmull-Rom estimate through its
neighbours at 1, scaled by segment length so a short segment next to a long
one does not overshoot.

- **The 0 end is the chord, NOT a zero tangent.** A Hermite segment whose two
  tangents both equal the chord IS the straight line at constant speed, so a
  project whose keys all load at 0 plays back bit-for-bit as the old lerp did
  (checked to 2e-6 against the old code, all channels, every frame). A zero
  tangent does something else entirely: an ease-in/ease-out S-curve — same
  endpoints, different timing — which was the first version and is why the
  standalone check exists. If a "sharp" key ever looks like it decelerates,
  that is what went wrong.
- **Loaded keys without the field default to 0; NEW keys default to 1.** Old
  projects are untouched until you touch a key; new paths are smooth because
  that is what smoothing is for. `jsonToKeyframe` and `CameraKeyframe{}` hold
  the two defaults respectively — do not unify them.
- Re-capturing on an existing key **keeps its smoothness** (all three insert
  paths copy it across before overwriting).
- The angles ride the same interpolant as position with no shortest-path
  fixups. That is safe ONLY because `syncEulerFromMatrix` unwraps them for
  continuity — a saved -18.04 is a camera that spun round several times.
- **Smoothing an END key changes nothing visible** — the Catmull-Rom estimate
  at an endpoint has only one neighbour, so it collapses to the chord and the
  blend is chord-to-chord whatever the value. The graph says "end key: no bend
  yet"; the value is kept and takes effect once a key exists past it.
- The bundled font (DejaVuSansMono, default glyph range) has no arrow glyphs
  — UTF-8 arrows in a tooltip render as `?`. Use words.

## NEVER add a small offset to a large absolute position

This is the single trap that cost most of a day. Past ~1e14 AU a double's step
is bigger than the thing you are adding, so **the small part vanishes and no
error is raised**:

```
frame origin      2319000000000000.000000
+ orbit 0.417  -> 2319000000000000.500000     (ULP here is 0.5 AU)
round-trip error           0.083 AU
```

Every symptom below was the SAME line of arithmetic wearing a different coat:

- A planet stored as one absolute position had **two positions in its entire
  orbit** at 46 Gly. Hence per-object frames (below).
- `LocateCamera` framed a body with `target + direction * standoff`. At 2e15 AU
  a 0.0002 AU standoff rounded away entirely, so the camera landed INSIDE the
  planet — back faces culled, nothing on screen. Stars survived because they
  are a hundred times larger than their own standoff, which is exactly the kind
  of partial success that hides a bug.
- `PhysicsObject::truePosition()` (origin + offset) collapses the split back
  into one absolute double. It was on every geometry path — locate, picking,
  the selection ring, the name/distance readout, camera focus — and each one
  silently lost half an AU. **It is for DISPLAY ONLY.** For geometry use
  `Renderer::CameraRelative(origin, offset)`, which differences the origin
  first and adds the exact offset after.
- The `--compare` harness parked its camera by putting the whole 2e15 into
  `cameraTranslate` with the anchor at 0. `UpdateInputs` never runs headless, so
  the rebase never happened and **every deep-universe measurement was quantised
  to 0.5 AU** — including ones that had been reported as verified.
- The debug logging had the same disease: it used `truePosition()`, so it
  disagreed with the renderer and sent the investigation round in circles for
  several rounds. **If a measurement contradicts itself, suspect the
  instrument.**

The shape to grep for is any `bigAbsolute + smallThing`. The fix is always the
same: difference against an anchor FIRST, add the small part after.

**And verify by LOOKING.** A "236 px planet" was reported from arithmetic while
the rendered frame was empty space. The number described what should have
drawn, not what did. Scan the actual image for a contiguous bright run.

## Per-object local frames

`RenderedObject::localOffset` / `PhysicsObject::localOffset`: `coordinates` is
the frame ORIGIN and this is an exact small offset inside it. Zero for
everything the user makes, so that path is unchanged.

A star shares its origin with its planets, so the origin carries the coarse
position (the whole system sits half an AU from where the seed said, which
nothing can tell) while a planet's place inside it stays exact. Measured on a
real system at 2.3e15 AU: an orbit of 0.41 AU came out at 0.50 AU as a single
double, a 21% error that would jump as the planet moved.

Every world->camera difference for a framed body is
`(coordinates - gCamAnchor) + cameraTranslate + localOffset`, in that order.
`transformPerspectiveMesh` does it once for the mesh path; the impostor, scene
scale, picking and the overlays each do it too. Saved as `localOffset` only
when non-zero, so ordinary projects are byte-for-byte unchanged.

## Large-world coordinates

The scene spans ~1 AU to ~1e15 AU, which no single float frame can hold.
The rules:
- World positions are **double** (`dvec3`): `RenderedObject::coordinates`,
  `CloudObject::position`, `StarChunk::center`.
- **The camera is anchor + local** (`gCamAnchor` + `cameraTranslate`; true
  camera position = anchor − translate). A single absolute double at 2.6e15 AU
  has an ULP of 0.5 AU, and 8 AU from a galaxy centre one pixel is 0.006 AU —
  so the smallest possible camera step was **80 pixels wide**. The anchor
  absorbs the large part (rebased in `UpdateInputs` when the local part exceeds
  1e6), leaving movement at full precision anywhere.
  **Every world→camera difference must be `(pos - gCamAnchor) + cameraTranslate`.**
  Anything that stores or restores a camera position (save/load, keyframes,
  record-camera swaps, RT dirty check) converts to the ABSOLUTE translate
  (`translate - anchor`) so a rebase can never shift it. Verify with
  `CAM_ANCHOR=0` — that reproduces the old quantised behaviour exactly.
  NOTE: object positions are still single doubles, so an object's own placement
  keeps ~0.5 AU granularity out there; per-object local frames (the hierarchy
  in docs/universe.md) are the next stage.
- Camera-relative differences are computed in **double on the CPU**, then handed
  to the GPU as small floats. Never subtract two large numbers in a shader.
- Cloud placement is a uniform (`uCloudOrigin` + `uCloudRot`), not per-particle
  CPU work. Positions upload once (static VBO) and only re-upload when
  `cloudGpuDirty` is set (physics readback, CPU integrate, snapshot restore).
  Starfield chunks apply the SAME rotation: chunk centres rotate about the
  cloud origin in double on the CPU, `uCloudRot` rotates the stars on the GPU.
- GPU physics runs in a **cloud-local frame**: particle SSBOs hold cloud-local
  floats; the octree/big bodies live in a shared sim frame bridged per dispatch
  by `uFrameOffset`, differenced in double. Float WORLD positions at 1e15 AU
  resolve to ~1e8 AU — physics there was silently garbage before this.
- The grid overlay is still float and shreds past ~1e15 AU (open task).

## GL traps

- **Never `glGetUniform*` into a small stack local.** It writes the WHOLE
  uniform at that location — a mat4 through a `float`/`GLint` pointer is a
  stack smash. This has now crashed the app twice (renderCloud's render-mode
  read-back, and a debug probe). Use the `cached*` mirror values instead.
- **Per-object uniform-location caches go stale.** `setupRender` fills them;
  anything that makes an object skip its first-draw `setupRender` (e.g. a
  builder setting `hasBeenRendered = true`) leaves locations at 0 and uploads
  write to the WRONG uniform. `uniformsCached` guards this — keep it true only
  when `setupRender` actually ran for the current program.
- Shader programs are shared via `s_programCache` (one per vert|frag pair).
  Never `glDeleteProgram` on re-setup, and remember uniforms are program-wide:
  the last upload before a draw wins.

## The look is the contract

The rendered image is the product. **Never change how anything looks without
being asked**, even to fix something that is technically wrong. Two examples
that were caught only because the user noticed: making the dust-density pass
draw chunked galaxies "correctly" brightened them ~25% up close, and giving
chunked galaxies a CPU sample silently pulled them into the RT accumulator.
Before touching a shared pass, capture a before/after on BOTH a near view and
an in-galaxy view (`UNIVERSE_CAM_DIST=8`) and diff them — a scene-average
mean can hide a large local change.

## The star field is 3.6 stops dimmer than planets, on purpose

`cloudFrag.glsl` multiplies every star point, haze lobe and glowing-gas sprite
by `uStarFieldGain` = 2^-6.851 = **0.008661** (was -3.6 when first found; retuned by
the user once auto exposure worked). Nebula volumes take the same gain on their
emission (`DrawNebula` -> `renderMesh`, cinematic view only): a nebula is part
of the galaxy's diffuse light, and left on the planet scale it blew out and
pulled the exposure down in any frame of stars. Planets, star objects and
the raytracer are untouched. The empty SKY is dimmed by the same stops
(`ClearSceneTarget(true)`, only in the two cinematic raster clears:
`CineBeginIfActive` and `BeginRecordRaster`), because the sky is part of what a
frame of stars looks like. It is a live slider (Rendering Settings -> Light &
Exposure -> Advanced -> **Star Field vs Planets**, in stops,
`Renderer::starFieldStops`, default -6.851), saved in projects like every other
look setting. The upload lives in `renderCloud`; an unset uniform reads 0 and
would black out every star.

**Manual exposure applies the same lift.** With Auto Exposure off, the tonemap
and the spike onset use `Renderer::ManualExposure()` = Exposure x
`StarFieldLift()` (2^-starFieldStops, 1 in the raytracer) — exactly what auto
gives a frame of stars. Without it, turning auto off left the star field
6.85 stops dark with no slider able to reach it (Exposure tops out at 4).

Everything used to be tuned to sit at ONE brightness, so a sunlit planet and the
galaxy behind it came out equally bright, and no exposure could favour either:
auto exposure had nothing to choose between. The ratio was found BY EYE with a
temporary slider against a reference photograph of a sunlit planet in front of
the Milky Way. It is a look decision, not a derived number, so do not "correct"
it analytically.

Consequence: at a fixed exposure, a view of stars alone reads dark. That is what
exposure is for, not a regression — do not raise the constant to compensate.

## A far planet or star drawn as a DOT sits on the star scale

`DrawObjectImpostor` multiplies a planet or star dot by
`2^(starFieldStops + pointObjectStops)` when it is far below a pixel, fading back
to 1 (in log apparent size, smoothstep) between `kImpostorStarLikePx` (0.25 px)
and the mesh handover (`kImpostorFadeHi`, 1.6 px).

The star field and sky are dimmed against sunlit planets so a RESOLVED planet
outshines the galaxy. A planet far enough away to be a point is not a lit surface
any more, it is a light source like a star (Mars from Earth is about as bright as
the brightest stars). Left on the planet scale the dot peaked near the soft cap
(~60) while a star particle's core peaks around 0.03, so Mars threw Sun-sized
crosses and dragged the exposure down.

- Ending the fade AT the handover is what keeps it from popping: when the mesh
  takes over, the dot is exactly as bright as it always was. Dimming the dot
  alone at every size would have made a planet jump ~115x on resolving.
- The mesh is untouched — only the dot path knows the on-screen size.
- **A far STAR object is never dimmer than a star particle.** A particle's core
  does not dim with distance; the dot's flux falls as d^-0.64, so the Sun sank
  below the faintest particle at ~16 ly and was ~300x under it from half across
  the galaxy. The dot's integrated flux is floored at a particle of magnitude
  `kImpostorStarMag` (0.512, brighter than ~80% of particles), computed from the
  particle's own core terms so Dynamic Range, Star Size and Star Field vs
  Planets move both together. The floor takes over at ~1e4 AU (0.15 ly).
  Planets are not floored.
- The black-hole marker is excluded. **A far nebula is not a point light at
  all**: its dot carries the volume's own radiance (star-field gain included)
  over the dot's disc at the handover, then dims with `farFalloff` like a
  galaxy. Run through the flux law it peaked ~1000x above the stars around it
  and threw a cross over the whole galaxy. **Point Objects vs Stars** (Light & Exposure -> Advanced, stops, saved) sets how
  much brighter than a star a dot comes out. Default **+1.7** (tuned by the user; +4 and +3 were too bright): at 0 the user found
  planets nowhere near as bright as stars, while an estimate from the impostor
  constants had predicted the opposite — tune it by eye, not from the formula.

## Auto exposure: overall light AND the brightest region, then one exposure

On by default (Rendering Settings -> Light & Exposure). Per frame, in
`RunPostProcess`, BEFORE the bright-pass:

1. `aeMeterFrag.glsl` reduces the HDR source to 1x1, carrying per texel the
   EXACT mean luminance (R), the pixel count it stands for (G) and the brightest
   REGION of at least Highlight Size found below it (B).
   B is the POWER MEAN of region brightnesses, `(mean of region^p)^(1/p)` with
   p = Highlight Strictness (default 3.6, clamped 1..8): the single brightest
   region let one planet corner at the frame edge darken everything and flip it
   back in one frame when it slid off. A planet filling the frame still reads at
   full brightness; a corner covering a few regions barely counts.
2. `aeExposureFrag.glsl` turns that into ONE exposure in a 1x1 R32F texture:
   ```
   exposure = Exposure * clamp(min(limit / (mean * Exposure),
                                   highlightLimit / (brightestRegion * Exposure)),
                               2^maxDarkening, 2^-starFieldStops)
   ```
3. The tonemap multiplies the whole image by it; `spikeSourceFrag` divides Spike
   Onset by it.

Why each part exists — every one of these was a version the user rejected:
- **The mean alone** cannot see a small blazing object. Saturn at half a percent
  of the frame barely moved it, so exposure stayed high and Saturn blew out: the
  camera-pointed-at-the-Moon failure.
- **The brightest pixels alone** would expose for star cores, which are points
  that are SUPPOSED to saturate, and crush every star frame. SIZE separates them:
  a star averaged over a region of Highlight Size (default 2% of frame height)
  spreads to nothing; a planet or a near Sun disc keeps its brightness. A far star
  OBJECT draws as a 1.6 px impostor dot, also a point, so it does not count
  either; a star PARTICLE grown to its size cap next to the camera does.
- **A fixed grid of regions** would flicker: an object split across four blocks
  reads up to 4x dimmer than the same object centred in one. The region is a
  SLIDING window — at the highlight pass every 2x2 group of source texels
  starting inside the output texel is tried, including groups reaching into the
  next one.
- **A centre spot** ignored a planet off to one side.
- **`glGenerateMipmap` for the mean**: non-power-of-two halvings DROP the odd last
  row/column, so ~20-30% of the frame was silently unmetered — position-dependent
  metering, felt as flicker. Levels here round UP and carry a count.
- **Rising exposure with an undimmed sky**, and **exposing the sky separately
  in the tonemap**: both left the sky navy (bloom at threshold 0 is a blurred
  copy of the sky too). The sky is dimmed at its SOURCE instead, by the star
  field stops (`ClearSceneTarget(true)`), so a frame of stars rises back exactly.
- **Only darkening**: with stars 3.6 stops below planets, star frames stayed dark.

**Spike Onset is a saturation level on the EXPOSED image.** Spikes are a
saturation artefact and a sensor saturates on exposed light, so exposed for
Saturn only Saturn and the Sun spike, and exposed for a star field the bright
stars do. At 0 it is 0 either way, so the default look is unchanged. **Dynamic
Range** then decides how many stars cross that line at a given exposure: at 0
star brightnesses are bunched and it is all-or-none; raising it gives a few
blazing crosses over many plain points. The meter runs before the spike pass for
exactly this reason.

Mechanics worth knowing:
- The highlight pass is chosen from the SOURCE height (`aeHiSize * height`), so an
  SSAA buffer picks a pass one deeper and the region stays the same share.
- `aeLive` (auto on AND both programs AND the textures exist) gates both readers;
  a failed shader compile falls back to the manual exposure instead of reading an
  unbound texture.
- `RunAeMeter` saves and restores `GL_BLEND`; with spikes off the composite
  inherits the caller's blend state.
- It reaches everything through `RunPostProcess`: live raster, the raytracer
  (ceiling 1, it never dims), Snap (instant) and recordings (eased in video time, see
  Transitions). An object shrinking through Highlight Size as you fly away still
  switches from counting to not counting; the transition turns that into a fade.
- The Sun-to-planet brightness ratio in this renderer was tuned by eye, not
  physically, so how dark planets get with the Sun in frame is a look call.
- **Transitions.** Exposure never jumps: `aeSmoothFrag.glsl` steps the shown
  exposure toward the metered target by at most Transition Speed x dt, in STOPS
  (exposure spans ~2^-16..2^7, so a raw-unit step would crawl at one end and
  jump at the other), landing exactly once within a step. Both values are 1x1
  R32F textures ping-ponged on the GPU: the scene is never redrawn for it, and a
  settled exposure costs one pixel a frame. The caller sets `aePostRole`:
  - **Live** (`CineResolveIfActive`, `BlitRaytracerToScreen`): wall-clock dt,
    advanced at most ONCE per frame (`aeFrameCounter`, bumped in `EndFrame`);
    a second live run in a frame reuses the value and skips the meter.
  - **Record** (`CaptureRecordRasterVideo`, `CaptureFrame`): its own state,
    dt = 1/recordFps, from the recording's own image — recordings render far
    slower than real time, so wall-clock easing would compress every transition
    in the video. Reset whenever nothing is recording, so a new take jumps.
  - **Snap** (`CaptureRecordRasterImage`, `CaptureImage`): the image's own target,
    instantly. A still must not freeze a transition half way, and the `--compare`
    harness goes through `CaptureImage` — wall-clock smoothing would make it
    non-repeatable.
  Re-enabling Auto Exposure resets both states so it jumps rather than fades in.
- Settings are saved in projects (`SceneSettings`, same path as every look
  setting); loading a project resets the transition so it jumps to its exposure.
  The dials sit under Light & Exposure -> Advanced, closed by default.
  Code defaults are the user's tuned milky_way values: Brightness Limit 0.18,
  Max Darkening -16 stops, Highlight Limit 0.09, Highlight Size 1.6%,
  Highlight Strictness 3.6, Transition Speed 8 stops/s.
- **Highlight Limit values do not carry across metering changes.** It was first
  tuned to 0.48 against the single brightest region; the power mean reads far
  lower for a small object, so the same 0.48 darkened much less and came out
  too bright. Retuned to 0.09 under the power mean. Re-tune it by eye whenever
  what the meter measures changes.

## A dim lit body raises the exposure ceiling, and the star field steps aside

The ceiling (2^-starFieldStops, ~115x) is what a frame of STARS needs. Sunlight
falls as 1/d^2, so that also covers a planet out to about Saturn; past it a body
just stayed dark (Pluto a tenth of the exposure it needs, Eris an eightieth).

`Renderer::NoteLitBodyForExposure` (called from `DrawPhysicsObject` for every
mesh-drawn planet or small body) raises the ceiling by `aeBodyLift` = what the
body's sunlight is short of 10 AU's, capped at 128x, faded in by the body's size
in the frame (radius 0.8% to 3% of frame height) so it does not snap.

The lift is for the BODY. `StarScaleGain()` = 2^starFieldStops / the eased lift
(`aeBodyLiftShown`, stepped in `EndFrame` at the exposure's own speed) is what
stars, haze, nebulae, far dots and the sky are drawn with, so the raised exposure
brings them back to exactly the look they had. Two versions that failed first:
- **Ceiling only**: the sky went bright blue and the stars blew out.
- **Compensating by the exposure actually shown** (CPU readback): in front of
  the Milky Way the star band held the exposure under the old ceiling, so the
  compensation never started and Pluto stayed black. It has to follow the lift
  that is WANTED, not the exposure that was reached.

Anything new on the star-field scale must use `StarScaleGain()`, not
`pow(2, starFieldStops)`. With no dim body in view the lift is 1 and nothing
changes.

## Two limits on how far over white a point can go

Exposure climbs to its ceiling (x115) in a near-empty frame, points are
deliberately not metered, and neither the spike pass nor a near star particle
had an upper bound. One star dot in a dark frame came out ~40x over white and
its spikes crossed the screen; parked next to Sagittarius A* it never recovered.

- **Glare Limit** (`glareLimit`, default 6, Light & Exposure -> Advanced): times
  over white, on the EXPOSED image, a pixel may hand to the bloom and spike
  passes. Applied in `bloomPrefilterFrag` (the spike source reads that pass's
  output, so one limit covers both). Unchanged below 0.75x the limit, then a
  smooth roll-off. The scene itself is never touched. 0 = off;
  `GLARE_LIMIT=<x>` overrides headlessly.
- **Near Star Limit** (`nearStarStops`, default 4 stops): caps `vDistGain` in
  cloudVert, the brightness a star particle gains once it can no longer grow.

6 was chosen as the tightest value that leaves milky_way and blackhole
byte-identical (their glare sources sit under 4x white; at a limit of 4 with
the old 0.5 knee, blackhole moved 1125 px). Lower it and the tuned crosses
start to shrink. Both are saved in projects.

## Look defaults: two back at 0, two taken from the tuned milky_way

`resolvedCut` and `popColour` default to **0**, the pre-2026-09-06 look.
`starLumSpread` (Dynamic Range) **1.84** and `spikeThreshold` (Spike Onset)
**0.21** were set on 2026-09-13 at the user's request, copied from the milky_way
project they tuned alongside auto exposure — the onset is now a saturation level
on the EXPOSED image, which is what makes a non-zero default sensible. The history
below is why all four were once reset to 0. Each was landed at a non-zero default
(0.75 / 1.0 / 4.6 / 0.85), each changed the picture on every project at once
because no project file carries the keys, and the user asked for all four back.
Setting any of them to 0 restores the old behaviour EXACTLY — the code paths
collapse to what was there before, they are not approximations.

`spikeThreshold` is the one to know about: it changed the diffraction spikes in
three ways at once (an absolute floor most stars could not clear, a
`log(1+L)/L` compression that squashed the bright ones toward each other, and a
wider star brightness range feeding the pass). That is why the spikes read as
different rather than merely fewer.

Do not change these defaults again without being asked.

## Defaults live in ONE place

`SceneSettings` (projectSerializer.h) holds the default look. The JSON loader's
fallbacks now read `SceneSettings{}.field` instead of repeating a literal —
they used to be a second, silently diverging copy, so changing a struct default
did nothing for any project file that omitted the key. `Renderer`'s own members
carry the same values for the pre-project startup state; keep the two in sync.

The current defaults ARE the tuned milky_way look (2026-09-13): rtExposure 0.56,
bloom 1.2, unresolvedStrength 3.4, unresolvedSize 63.37, spikeStrength 1.38,
spikeLength 0.4205, spikeDecay 0.30, spikeSecondary 0.40, spikeChroma 0.30,
spikeThreshold 0.21, starLumSpread 1.84, resolvedCut 0, popColour 0,
farFalloff 0.08, edgeLight 2.5 (was 0.45 until dust was lit as a body, see
"Edge Light lights dust as a BODY"), background 0.005/0.005/0.030 at level 1.2.
Verified: stripping those keys from a project renders the same image the
explicit values do.

## A view-cone test must subtract the object's SIZE, not treat it as a dot

`offScreen` (main.cpp) decides which galaxy is "the one you are looking at", and
that choice gates BOTH the LOD rebuild ladder and `nearPromoted` — whether a
galaxy renders through the real particle pipeline or the sampled stand-in.

It used to return early on `cosA <= 0` ("behind the camera"), which skipped the
very line below it that subtracts the object's angular size. That is a dot test.
A galaxy you are parked INSIDE has its centre behind you for half of every turn
while it still fills the whole sky, so it lost `nearPromoted`, fell back to the
stand-in, and recovered when you turned round: **"the galaxy phases in and out
depending on which angle I look at it from"**, worst exactly where it was
reported — deep inside, at a star.

- **Pass the RADIUS, not a precomputed angle.** `2*atan2(extent, d)` saturates,
  so it can never say "this thing is all around me". `d <= radius` says it.
- **Clamp `acos` at BOTH ends.** It was clamped only above; a rounding overshoot
  below -1 makes `acos` return NaN, and every comparison against NaN is false —
  which reads as "on screen" and hides the mistake instead of raising it.
- `drawStarfieldChunks`'s own frustum cull is CORRECT for comparison: it tests
  `depth < -r` against the chunk's half-diagonal, so a chunk enclosing the
  camera is kept.
- Same shape still present in `considerForward` (renderer.cpp, the deep-zoom
  forward target): `tc <= 0` skips a galaxy the camera is inside. Different
  symptom — zoom targeting, not visibility — and fixing it changes camera feel,
  so it was left alone deliberately.

## ONE rendering model

A cloud is a cloud. Anything you can actually see — a hand-made formation, a
procedural cloud, a generated galaxy, inside a universe or outside one — is
drawn by the ORDINARY cloud pipeline: every point, standard passes. There is no
second look to keep in sync, and no brightness compensation to tune.

The chunked starfield is a SAMPLED STAND-IN, and only that: it exists because
3555 galaxies x 50000 stars is 178M points, so objects too small to resolve are
drawn with fewer. A galaxy switches to the real pipeline once it covers 10% of
view height (`NEAR_PIPE=<frac>` to move the line, `nearPromoted` on the cloud),
and back below half that. Under 10% it is a small smudge where sampling cannot
be told apart.

Do NOT try to make the stand-in match the real path by scaling brightness or
re-thresholding stars. That was tried (a `uSampleWeight` uniform) and it is the
wrong shape: brightness in this renderer is proportional to points drawn, so a
sampled object is a different look, not a coarser one. Either draw the object
properly or accept it is a distant smudge.

## Time step, playback, and the multi-scale regimes

`simSpeed` is the TIME STEP: dt per recorded frame = `kDtYears (0.0005 yr) x
simSpeed`, log range 0.01..1e11 (minutes to tens of Myr). `playbackSpeed` is
frames per tick / 5, INDEPENDENT of dt (it used to hold world-time-per-tick
constant across sim speeds — meaningless across ten orders of dt, and it forced
Play off its own slider). Consequence for old projects: changing the step now
also changes wall speed proportionally; the Play tooltip shows the world rate.
**Auto** sets dt = T / autoStepsPerOrbit for the selected object/cloud, else
the largest simulated cloud, else the fastest body. Numbers that motivated all
of this: milky_way_5k orbits in ~113 yr; milky_way_real_20k in 5.6e7 yr — at the
old max (Sim 10x, Play 10x) one galactic orbit took **43 days** of wall time.

One dt cannot resolve a moon and a galaxy at once, so `dynamics.h` gives every
simulated body a REGIME from its own dynamical time T against dt:
- **Numeric** (dt <= T/200): integrated as always.
- **Analytic** (otherwise): the orbit cannot be integrated at this dt (Euler at
  a few steps per orbit does not get it wrong, it EJECTS it — measured: a
  planet at 1 AU flung to 2e10 AU in 30 frames at a 5e4 yr step), so the body
  rides its PARENT on an exact two-body Kepler orbit (universal variables,
  handles hyperbolic too; verified to 1e-9 over 1e5 orbits). Same test with
  the regimes: 1.0000 AU after 1.5 Myr.
- Clouds whose internal T is unresolved are **rigid**: particles frozen (they
  are phase-mixed — thousands of internal orbits per frame), the centre of mass
  on a Kepler orbit around its parent, or coasting.
- Parent = the HEAVIER attractor with the largest mass / distance^3 (never a
  lighter one — that gave Sun-orbits-Jupiter cycles), with 1.5x hysteresis.
  NOT the largest pull: the Sun pulls on the Moon twice as hard as Earth does,
  so ranking by mass / distance^2 made the Sun the Moon's parent and an
  analytic Moon drifted off on its own solar orbit. milky_way.json has a Moon
  to keep this honest. Cloud parents
  are its centre of mass. Regime and parent are derived every frame, never
  saved.
- **A numeric body skips gravity from its analytic satellites.** A planet
  whose orbit is unresolved delivers an impulse per step that is garbage
  (dt >> its period) and would fling its star; its mass rides with the parent.
- **Objects update parents-first** (`objectOrder` from UpdateSceneDynamics), so
  an analytic satellite reads its parent's position for THIS tick — from the
  parent's recorded frames at each sub-step, so it never lags by one step
  (at galactic dt a one-step lag is millions of AU).
- **A numeric body reads every other body at the START of its own step**
  (`PhysicsObject::Update`, from the other's recorded frames). Bodies step one
  after another, so reading `other.data.position` pulled each planet toward
  where an already-stepped Sun was GOING. Invisible until the solar system was
  given the galaxy's 45 AU/yr drift; after that Mercury fell from 0.387 to
  0.157 AU in 0.2 yr and Earth wandered 9%. Same 400 frames after the fix:
  0.3847 and 1.0001. Any new force loop over bodies needs the same care.
- **`clearRecording` drops the regime** (epoch, elapsed): the analytic epoch was
  taken from a state that a reset/Apply erased; re-enter from the new state or
  the body jumps.
- Softening is per cloud now: `max(0.001, (0.25 x RMS / N^(1/3))^2)`. The old
  constant 0.001 AU^2 was spacing/4 for a 3 AU formation and 1e16x too small
  for a real galaxy (spacing 1.4e7 AU). The floor keeps small clouds
  bit-identical (verified); the CPU O(n^2) path still has no softening.
- The cloud inspector shows T, steps per orbit, regime, and v/v_circ with a
  **Virialize masses** button (explicit, clears the recording). Neither
  bundled formation is self-consistent: the 5k has 400x too much gravity for
  its speeds and collapses; milky_way_real_20k has 2e4 Msun for a 6 kly disc
  and is unbound 1000x — under simulation it flies apart until virialized.
- Harness: `DYN_DEBUG=1` logs regime transitions. `PLAY=1 COMPARE_FRAMES=n
  SAVE_PROJECT=...` and reading positions back is how the ejection test above
  was measured; when comparing physics across builds match FRAMES PER TICK, not
  Play values (Play's meaning changed).

## Calibrating a new noise field: match the DEPTH, not the area

Replacing the dust field's smooth 3-octave FBM with a 6-octave ridged
multifractal changed the look as intended and quietly multiplied extinction
**eightfold**. `projects/blackhole.json` went from mean 45.5 to **4.3** — a
reference scene rendered essentially black.

The mistake: I fitted the new threshold so the AREA of dusty space matched the
old field (13.5% vs 13.1% at the default coverage) and never checked the mean
optical depth. Ridged noise **saturates near 1 inside a ridge**, where smooth
FBM only just cleared its threshold — so every dusty sample carried far more
depth even though the same fraction of space was dusty:

| coverage | old mean tau | new mean tau | ratio |
|---|---|---|---|
| 0.30 | 0.0162 | 0.1376 | **8.5x** |
| 0.33 | 0.0245 | 0.1700 | **6.9x** |

**When swapping a noise function, the invariant to preserve is the integral it
feeds, not the fraction of space it covers.** The two curves are shaped too
differently to reconcile by threshold alone, so the per-sprite depth ceiling
(`uDustDepth`, cloudFrag) absorbs the difference at **0.22** — a small number
for exactly this reason, with the sweep recorded beside it in renderedObject.cpp.

## Dust settles toward the cloud's OWN plane — and a sphere is the identity

Dust is thin because gas is dissipative: it collides, radiates its energy away
and sinks to whatever plane the object's rotation defines, while stars are
collisionless and keep their vertical motion. An object with NO preferred plane
has nothing to settle into — which is why real ellipticals are dust-poor.

`RenderedObject::measureDustShape` therefore measures the distribution's
principal axes (Jacobi on the 3x3 covariance, on the `cloudGpuDirty` trigger
next to `cloudRmsRadius`) and hands the shader `uDustAxis`, `uDustFlatten`,
`uDustScaleH`, `uDustAxisQ`. **It never branches on "is this a disc".** A sphere
measures q = c/a = 1, at which every term in `dustLane` collapses to the
identity.

- Verified: `globular_cluster_real_2k` measures **q = 0.932** and renders
  **BYTE-IDENTICAL** with `dustSettle` 0 or 1. milky_way's disc measures
  q = 0.122 and gets a 519 ly dust scale height (real MW: 325-490 ly).
- The measurement found the milky_way formation's disc normal on the **Y** axis,
  because that Python-generated file is Y-up while the C++ generator is Z-up.
  A hardcoded normal would have been wrong for one of the two.
- **TRAP:** the vertical window must be weighted by `(1 - q)` as well as the
  dial. Every other term is already the identity at q = 1, but a bare Gaussian
  window would still carve a sphere into a slab along an arbitrary axis.

## Volumetric dust has been tried TWICE — read this before a third

`DrawCloudDust` carries a one-line verdict: *"the honest column through a galaxy
is smooth saturated fog — the granular look lives in the sprites."* The pass was
added in `a61c154` and deleted in `5597302`. It is worth knowing WHY, because
the idea is very appealing and the reasoning that leads to it is sound.

The appeal is real. The sprite model's ceilings are hard, not tunable: a fixed
**1,463 ly** sprite size, point sampling at the **724 ly** particle spacing, and
dust that exists only where stars exist. Real filaments are 1-30 ly. So "make it
a real 3D medium and march it" is the obvious answer.

**Attempt 2 (2026-09-06) reached the same wall from the other side.** The field
recipe was prototyped offline first, against the reference photograph:

- Tileable ridged multifractal + domain warp + log-normal density, sampled at
  three periods with an inter-scale warp. As a FIELD this is right — slices show
  torn branching filaments with no dominant feature size, which is exactly what
  the sprite dust cannot do.
- Integrated as a column from OUTSIDE, it renders **a featureless black lens**.
  The central limit theorem: a line integral through a statistically uniform
  medium averages its own structure away.
- The obvious rescue is depth: attenuate each star only by the dust in FRONT of
  it (a froxel volume), since the deleted pass multiplied the whole scene by the
  whole column. **Tested, and it does not rescue it.** Front-to-back ordered
  compositing and a flat multiply produce nearly identical external edge-on
  images. The rejection is general, not an artefact of how it was applied.

**What IS true, and is the one thing worth keeping:** structure is resolved when
the medium is NEAR. The reference photograph is the view from INSIDE the Milky
Way, where the nearest clouds are a few hundred ly away and subtend large
angles; the same prototype viewed from inside DOES produce branching filaments.
That is physically correct behaviour at both ends — a distant galaxy's dust lane
really is smooth — so a volumetric medium would help the inside-the-galaxy view
and change little else. Whether that one case justifies the build is a judgement
call; it has now twice looked like a bigger win than it is.

Prototype and images: `/tmp/dustproto` is not kept. The recipe is written out in
full above; rebuilding it is an hour, and the negative result is the expensive
part, which is why it is written down here.

**Do not commit the medium bake without a consumer.** The first attempt was
deleted partly because "its draw call had no callers — ticking the box built a
3D texture nothing ever marched". The second attempt's bake was written, built,
measured and then deleted for the same reason rather than left in place.

## Thresholding smooth noise can only make ISLANDS — and it is still what ships

**REVERTED 2026-09-06. `dustLane` uses the smooth 3-octave `dcFbm3` again.**
Everything below is true about the two fields and was still the wrong trade:
ridged noise models how real dust is SHAPED, and on screen it read as thin torn
threads where this renderer's look wants soft overlapping masses. `dcRidged` is
kept in dust_common.glsl, unused, for anyone who wants to try again with the
rest of the pipeline changed to suit it.

**The two fields are paired with different ceilings and they must move
together**: smooth wants `uDustDepth` **1.5**, ridged wants **0.22** (it carries
7-11x the mean optical depth at the same nominal coverage). Swap one without the
other and the dust either vanishes or renders the scene black.



Why dust read as a string of beads and never as branching filaments: the
excursion set of a SMOOTH random field above a high level is a collection of
isolated, roughly convex islands. That is a property of the operation, not a
parameter — no value of coverage, contrast or patch size turns it into threads.

Folding the field, `r = 1 - |2n - 1|`, puts a crease on the LEVEL SET n = 0.5.
A level set is codimension-1 — a connected surface — so ridges fork and rejoin
the way real dust does. Multifractal weighting (each octave scaled by the
previous) then puts fine structure only where coarse structure already is.

**Octave count is nearly free here.** `dustLane` is evaluated ONCE PER PARTICLE
in the VERTEX shader (cloudVert.glsl), never per fragment, so 3 -> 6 octaves
costs ~3 hash evaluations per particle per frame and nothing per pixel.

**Known ceiling of the sprite model** (this is why the volumetric column work
exists): every dust sprite is a fixed **1,463 ly** across (`worldR = 1.5 x
uDustInfluence`), and the field is point-sampled at the **724 ly** particle
spacing, against real filament widths of 1-30 ly. So a characteristic blob size
is literally a constant in the code, and structure finer than the star spacing
is not representable at any noise quality.

## resolvedCut CONSERVES light — it used to just delete it

The haze pass draws every star unconditionally (cloudVert's final `else` has no
`uResolvedCut` gate), so total = haze(all) + cores(resolved). Raising the cut
used to remove core sprites and move nothing into the sheet: the galaxy got
dimmer and duller rather than smoother, which is why the slider "did nothing
good" and sat at 0.

A star that does not resolve now hands its core's flux to its own haze lobe
(`vUnresGain`). Profile integrals over the unit disc, in sprite-radius² units:
core `exp(-3.5 r2)·smoothstep(1,0.5,r2)` = **0.82746**, haze `exp(-1.4 r2)` =
**1.69063**. Measured on an edge-on capture: mean **20.78** at cut 0 against
**19.20** at cut 0.9, where sparkle falls from 1.95% to 0.66%. Default **0.75**
(the brightest ~9% still resolve).

**This is NOT the `vHazeBoost` that was removed** (see "Light falls off because
objects get SMALLER"). That one gave back the light a DISTANCE-capped lobe had
lost, up to 48x, so per-pixel brightness climbed as d². The gain here is computed
from the UNCAPPED lobe size, so it is a pure function of the star's own
magnitude — identical at every distance, and bounded at about 1.1x to 2.8x.

## Do not try to LIGHT the dust with vRim — it is a scalar, not a direction

Attempted 2026-09-06 and reverted. The reasoning was sound and the result was
not: pure extinction cannot look three-dimensional (an absorbing medium is only
darker or lighter, never MODELLED), and what makes the Horsehead read as solid
is shading — bright rim, dark interior, gradient between.

`updateCloudRimFactors` looked like the answer: it already bakes a per-particle
factor and the visible dust ignores it. Measured, the data is real and full
range (milky_way: mean 0.054, p90 0.163, max 1.0, but **70.8% near zero**;
`RIM_STATS=1` prints this).

**It does not work, and the reason is structural.** `vRim` is a SCALAR surface
term — "am I on an exposed surface" — with no direction. So every dust clump
lights up around its whole perimeter, and a ring of light around a dark core
reads as GLOWING, not as lit. Magnified, it is the ember problem straight back:
the same warm halo the old `vec3(0.14, 0.038, 0.016)` floor produced, which is
what made dust look like fire in the first place. Lit means bright on ONE side
and dark on the other.

Two things worth keeping from it:

- The old fiery floor and the "3D" quality had the SAME cause. Removing the
  floor fixed the fire and took the depth with it. Anyone re-adding warmth to
  dust is re-adding the fire unless the warmth is DIRECTIONAL.
- What would actually work is per-particle light DIRECTION plus self-shadowing
  along it, which is what `updateCloudDustLight` already does — five steps
  toward the light accumulating optical depth, on a 48³ illumination field. It
  is RT-only. Porting it to raster is the real job; repurposing `vRim` is not a
  shortcut to it.

## Diffraction spikes are a SATURATION artefact, so stars need a real range

The renderer could not do a Milky Way band (fine points, almost no spikes) AND a
JWST cluster (a few blazing crosses over many small points), and the reason was
not the spike pass. It was the luminosity function:

```
coreI = 0.30 + 3.5 * vMag        // vMag in [0,1)  ->  12.7x, ~250x in flux
```

Real stellar populations span four to six orders of magnitude. At 12.7x there is
no population sitting ABOVE a saturation threshold while the rest sit below, so
either every star spikes or none does. Both reference looks obey one rule — a
spike appears when a source overwhelms the sensor — and they differ only in how
much of the field is over that line.

`uStarLumSpread` (Stars → **Dynamic Range**, ln of the range, default 4.6 ≈
1000x) widens it. `uSpikeFloor` (Stars → **Spike Onset**) makes spikes require
a saturation level rather than merely beating their neighbours. Both defaults are
now 0 (see "Four look defaults"), and the onset is measured on the EXPOSED image
(see "Auto exposure").

- **TWO pivots, not one.** `Renderer::starLumPivot(coreWeighted)` solves the
  offset that holds MEAN flux constant. The core's base rises with vMag and the
  haze's is a constant, so they need different pivots — using the core's for the
  haze made the whole scene 26% brighter.
- **Mean LINEAR flux constant does NOT mean the image is unchanged.**
  Concentrating light into a few saturating sources feeds bloom and spikes,
  which are ADDITIVE on top. At spread 4.6 the reference scenes moved -11%,
  +35%, +17% before re-exposure. Widening the range genuinely wants the exposure
  brought down; that is what a wider dynamic range means, not a bug. The three
  reference projects were re-exposed when this landed: milky_way 0.920 → 0.851,
  blackhole 0.880 → 0.479, universe 0.320 → 0.177, which returns all three to
  their previous mean luminance.
- **Spike LENGTH is already a logarithm — do not take it twice.** The streak
  pass weights each tap by `exp(-decayPerTexel·D)`, so a spike stays visible out
  to `D ~ ln(amplitude)/decayPerTexel`. Length therefore scales with the log of
  source brightness for free, and the size variety in a real telescope frame
  (one star throwing a 250 px cross, its neighbour 50) falls out of the star
  population's brightness range with nothing in the spike pass to produce it.
  `spikeSourceFrag` briefly ALSO applied `log(1+L)/L` on the argument that a
  real spike grows with the log of the excess. It does — and the decay above is
  that log, so the second one collapsed every surviving cross to the same size.
  Removed. If a wide star range makes the crosses swallow the frame, the dials
  are Spike Strength and Spike Onset, not squashing bright stars into faint ones.
- **Spike Onset does ONE job: rarity.** It sets the saturation level, on the EXPOSED
  image, a source must clear to spike at all — which stars get a cross, never how big that cross is.
  The two used to be gated on the same uniform, so you could not have rare
  spikes without uniform ones.

## Stars come from POPULATIONS, not from one urn

Star colour was `hash13` alone, so a galaxy's bulge, arms and halo were all drawn
from the same distribution — and every universe galaxy also shared `baseT` 4500 K.
Real discs have an old, metal-rich, yellow-red bulge and young blue stars in the
THIN disc at larger radii, where the gas is.

`uPopColour` biases the temperature draw (not the brightness, so it is
energy-neutral) by a radial × vertical young fraction built from the shape terms
`measureDustShape` already provides. Universality is the same trick as the dust
settling: the HEIGHT term is weighted by `(1 - q)`, so a sphere keeps only the
radial gradient — which is correct, ellipticals redden inward and have no thin
disc to put young stars in. Measured on an edge-on galaxy: outer-band B/R rises
1.134 → 1.261 with it on, inner stays warmer.

## Galaxy shape: measure it offline, do not reason about it

`tools/galaxy_stats.cpp` links `universeGen.cpp` and runs the REAL generator with
no GL context and no window. Build:

```
g++ -std=c++20 -O2 -Isrc -Ivendor/include -o /tmp/galaxy_stats \
    tools/galaxy_stats.cpp src/universeGen.cpp && /tmp/galaxy_stats
```

Two bugs it caught that arithmetic had got wrong:

- **discScale.** Scaling the old fitted scale length by the ratio gave 0.107,
  which measures h_R = 6,449 ly against a target of 8,480. H is not the fitted
  scale length — the 15% extended component flattens the outer profile. Sweeping
  and fitting gives **0.146** (h_R 8,239). The old 0.06 measured 5,583, which is
  why the disc read as "too tall": its height was right all along and its width
  was 1.8x short.
- **bulgeRadius.** `r = Rb * u^n` has median `Rb * 0.5^n`, so asking for a 2,750
  ly bulge produced one with half its stars inside **450 ly** — two pixels, and
  invisible. The outer scale must be divided by `0.5^sersic` for the parameter to
  mean the effective radius its name promises.

Generated galaxies now carry a bulge, an optional bar (35% of spirals; NOTE a
real bar is held by orbital resonances that are not modelled, so a barred galaxy
left simulating smears its bar away), per-galaxy E0-E7 flattening and Sersic
index for ellipticals, per-galaxy lump count for irregulars, pitch angles across
the real 5-35 degree range, and Tully-Fisher `vFlat ~ sqrt(R)` so a dwarf and a
giant stop sharing a rotation curve and an 8e6 Msun black hole.

**Nebulae were in the wrong plane.** `GenerateGalaxyContents` built their origin
as `{r*cos, z, r*sin}` — the Python generator's Y-up convention — while
`GenerateGalaxyStars` puts the disc in XY. Every galaxy's nebulae sat in a plane
at RIGHT ANGLES to its own stellar disc, and never received the galaxy's
inclination or roll either. Fixed; verified out-of-plane spread is now 6.7% of
in-plane.

## Spirals: a wide disc, major and minor arms, spurs (2026-12-13)

The measured disc (scale length 0.146 of the radius) is right and LOOKED wrong:
half the Milky Way's stars were inside 9.5 kly and three quarters inside 18.5,
so the part that read as the galaxy ended there and the Sun, correctly placed
at 26 kly, sat outside it in the dark. Every spiral read as a bright core with
arms hanging off it. The disc is wide now (Milky Way 0.24: half inside 16.8
kly; universe spirals 0.17 to 0.28), at the user's request.

`GalaxyShape` gained, all OFF by default (the defaults draw the same stars as
before, so a formation or tool that sets nothing is unchanged):

- `armMinor` / `armMinorStrength`: how many arms are minor (spread evenly, so
  4 arms with 2 minor alternate) and how much weaker their pull is.
- `armPhase`, `armsFromBar`: turn the pattern; no arm pattern inside the bar,
  and `GenerateUniverseGalaxies` sets the phase so the arms start at its ends.
- `spurFrac` / `spurCount` / `spurLength` / `spurWidth`: short arm pieces that
  leave an arm at a wider angle. Drawn before the star loop at a fixed count,
  like the knots, so star i is still the same star at any count.
  `spurAtR` / `spurAtTheta` put one through a chosen point: the Milky Way's
  goes through the Sun (the Orion Arm).
- Universe spirals roll these LAST from the galaxy's own stream, so its bulge,
  bar and pitch are what they were. 30% are flocculent (weak arms, many
  spurs); most with 3+ arms get two strong ones. Windings over 6 are pulled
  back toward 4: tighter reads as rings once the disc is wide.
- **Spurs must be wide and soft.** At 0.008 to 0.016 of the radius they drew as
  bright straight dashes stencilled on the disc; 0.022 to 0.04 reads as arm.
- `tools/make_formation.cpp` holds the Milky Way's recipe (4 arms, 2 minor,
  winding 4.0, bar 0.10, bulge 0.11) and writes the baked formation
  (`milky_way_real_60k.json`; the 20k file is its first 20 000 stars). At
  winding 4.7 (the real 12 degrees) the arms read as concentric rings.
- This changed every universe spiral in every project, on purpose.

## More stars than the soft passes draw (softRef, 2026-12-13)

Spreading 20 000 stars over the wide disc left each arm with too few to show,
and the count had only ever been picked by eye. What a count costs is not the
stars: it is the soft sprites, each of which is a set size (glow a set number
of pixels, dust and gas a set share of the cloud). Three times the stars at
the same sprite size is the same picture, brighter and thicker, at three times
the fill. The same stars with smaller glow is a sharper picture that falls
apart into blobs. So the two are changed together, and only for the glow:

- `RenderedObject::softRef` says the particles are in no order (the
  generator's own draws), so the first part of them is the same cloud,
  thinner. A cloud with MORE particles than that draws its **dust and gas
  from the first softRef only**: what they cost and look like is unchanged.
- **Star points are drawn from all of them**, and Star Grain (copies that
  stand in for stars the cloud does not have) is cut by the same ratio, so
  about as many points are drawn as before.
- **The glow** (`renderCloud`, top; `uHazeFine`, `uSoftGain` in cloudVert): no
  lobe is wider than 16% of the cloud's rms radius (`HAZE_FINE=<k>`), a lobe
  that shrinks is brightened by the area it lost, and as many particles are
  drawn as that pays for (softRef / shrink^2, at most all). Fill and
  smoothness stay what softRef lobes of full size were; the light lies where
  the stars are. Seen from inside or close, a lobe is already small against
  the cloud and nothing shrinks: glow, dust and gas are then exactly those of
  a softRef cloud. Under 3% of the view (rms radius) it is off, 8% full.
- `lightCount` is how many stars the glow and gas are worth in LIGHT (0 = all
  of them; `LIGHT_COUNT=<n>` for an A/B). The far-field dim uses it too.
- `SOFT_REF=0` draws every pass from every particle.
- Set by a formation file (`"softRef"`, `"lightCount"` at its top; the Milky
  Way: 60 000 stars, softRef 20 000, light of all 60 000) and saved on a
  cloud only when set. Hand-made clouds and old formations have neither and
  are unchanged. The cloud creator does not set it yet.
- **Under auto exposure a brighter galaxy is not a brighter picture.** With
  the Milky Way large in the view its own middle sets the exposure, so three
  times the glow came out as the same image. What the light changes is the
  galaxy against its neighbours, the planets and the real stars.
- A simulating 60 000 star cloud costs three times the 20 000 one in physics
  and recorded frames. Paused, it does not.
- Measured (PERF=1, exploration, the Milky Way at 20 000 against 60 000):
  29.7 -> 30.8 ms a frame from close above the disc, 25.6 -> 26.5 from
  outside at an angle.

**Universe galaxies have a star count by size** (`GalaxyStarCount`,
universeGen.cpp): starsPerGalaxy times 1.5 x radius / 40 000 ly, held between
0.4 and 3. The middle galaxy of a universe gets about starsPerGalaxy, a dwarf
0.4 of it (and is fainter: brightness is points drawn), a giant three times.
Each is made with softRef = starsPerGalaxy, and a galaxy over that has
lightCount = starsPerGalaxy: its extra stars are points and a finer glow, not
more light. With the light they were 3x brighter, and the neighbours of the
Milky Way, already brighter than it, pulled the exposure down until it was
nearly black. `UNIVERSE_EVEN=1` gives every galaxy starsPerGalaxy again. The
radius was already spread from 5 000 to 148 000 ly.

## A galaxy is held together by its HALO, not by its stars or a black hole

The generator gives every galaxy a real flat rotation curve (46 AU/yr = 220
km/s) but each star 1 Msun, so a 50k galaxy weighs 5e4 Msun and holding
220 km/s at 6 kly needs ~1.7e10 inside that radius: unbound by ~1e6 in mass,
so simulated stars simply drift away from the centre. Sgr A*'s 4e6 Msun does
not help (its sphere of influence is ~3 pc), and a giant central mass would
give a Keplerian curve (v ~ 1/sqrt r), not the flat one the stars were placed
on. Real galaxies get the flat curve from dark matter, and galaxy simulators
model that as a STATIC ANALYTIC POTENTIAL — a declared field, not sampled mass.

Per cloud: `haloVFlat`, `haloRCore` (RenderedObject; persisted in CloudData,
absent keys = fitted at load). v_c(r) = vFlat·r/(r+rc); the force is the
centripetal acceleration `a = -v_c(r)^2/r · r̂` toward the cloud's LOCAL
origin (spherical, so orientation is irrelevant). Every star the generator
placed at v_c(r) is then in equilibrium BY CONSTRUCTION — no mass fiddling.
- **The SAME term, from the SAME two numbers, in every force path**: the BH
  compute shader (`uHaloVFlat/uHaloRCore`, after the tree walk), the CPU
  integrator (`UpdateCloudPhysics`), and the big bodies (`cloudSources` carry
  `haloVFlat/haloRCore/haloCenter`, applied in `PhysicsObject::Update`). Add a
  fourth force path and it must get the term too, or the paths disagree.
- Generated galaxies take the recipe's curve exactly (`materializeGalaxy`).
  Formations fit it from their own tangential speeds about the angular-
  momentum axis (`fitHaloFromVelocities`: binned medians, least squares over
  a log grid of rc). milky_way_real_20k fits to 217 km/s.
- The regime picker (dynamics.cpp) uses the halo's ENCLOSED mass
  `v_c(d)^2 d / G` as part of a cloud attractor's effective mass, so a star's
  parent and analytic mu see the galaxy the star actually feels.
- `virialRatio` counts the halo, so a fitted cloud reads "balanced" and
  Virialize is not offered.
- **The CPU cloud path has NO star-on-star gravity** (only big bodies + halo);
  the halo is its only internal binding force.
- **milky_way.json**: cloud switched to GPU Barnes-Hut (the file said CPU; the
  spawn default was already GPU), halo keys written, and Sol given its
  orbital velocity — 45.1 AU/yr tangential in the disc's rotation sense (from
  the formation's angular-momentum axis), added to EVERY planet too so the
  solar system keeps its relative motion. Sgr A* stays at rest: it IS the
  centre. None of this changes a paused frame, so the raster baseline holds.
  A star at rest 26 kly out was "moving consistently" because it was
  free-falling toward the black hole with no tangential speed.

## Dark matter is an ANALYTIC halo — DM particles were tried and abandoned

A galaxy's dark matter is a **static analytic potential** `v_c(r)=vFlat·r/(r+rc)`,
applied as a force to the cloud's particles — invisible, cheap, stable. It is
gated per cloud by **`useDarkMatterHalo`** (the "Dark matter halo" toggle;
default true, UI on the spawn form and the cloud inspector, persisted in
`CloudData`). Off → `uHaloVFlat` sent as 0 → no halo (a plain, unbound cloud).

**Multi-cloud collisions/mergers** work through the **halo list**
(barnesHutForce.glsl, binding 5): each simulating cloud's halo is centred on its
**live centre of mass** (recomputed per sub-step in `SimulateSharedForward`) and
**every particle feels every cloud's halo**. So galaxy A's stars feel galaxy B's
halo and vice versa, both COMs fall together, and as they converge the halo
centres coincide — the halos **merge over time, by distance, with no extra
particles**. Single cloud → the list is skipped and the one uniform halo is
centred on the sim origin (`uFrameOffset==0`, so it is that cloud's own centre).

**Merge boost** (`haloMergeStrength`, scene setting + "Merge" slider by the time
step, default 1 = physical): the flat halo already pulls at any distance (force
~ vFlat²/d, 1/d falloff), so galaxies merge from anywhere given enough sim time
(t ~ d/vFlat). The boost scales the force from ANOTHER galaxy's halo so distant
ones fall together fast. It must NOT scale a galaxy's OWN halo (that would change
its rotation curve / blow up its disc), so each halo carries an **owner id**
(`GPUHalo.pad0` → shader `rc.y`) and the dispatch passes the cloud's own id
(`uSelfHaloOwner`); the shader applies the multiplier only when they differ.

**Barnes-Hut theta > ~1.0 makes a galaxy snap to a GRID on play.** A large
opening angle accepts even adjacent octree cells as single point masses, so
stars get pulled toward the cells' COMs and clump onto the tree's **cubic cell
lattice** — the "galaxy goes into a grid when you start simulating" bug. It is a
force artifact, not a render one, and it is worst for concentrated galaxies
(ellipticals). A single galaxy is `sim[0]` (frame offset 0), so it CANNOT be
float-precision quantisation — the only cubic-lattice source is theta. Default
is back to **0.5** (was briefly 1.5 for speed — that is what caused it), the
inspector slider caps at 1.0, and the dispatch **clamps uTheta to 1.0** so an
older project storing a large theta still can't grid.

**Why NOT real DM particles** (the rejected experiment; `ensureDarkMatter` was
deleted in the 2026-09-03 cleanup, `stripDarkMatter` is kept as a defensive
call): a spherical
population of heavy invisible particles in the tail of `cloudParticles` is the
physically "universal" model, and it half-worked — but at galaxy scale a few DM
particles integrated to **inf/NaN**, and because they live in the SHARED octree
that NaN poisoned the tree bounds and took **every** cloud's stars with it (the
"everything disappeared, only the nav view survived" bug — the HDR passes break
on NaN). Heavy particles + a large dt + one bad apple is too fragile. The
analytic halo cannot NaN. If revived, it needs: robust IC velocities, NaN
clamping in the integrator, and its own softening — not worth it over the
analytic halo, which already gives stable collisions.

**Kept from that work (general wins):**
- **Bounded octree depth** (`Octree::minLeafHalf_` = rootHalf/2^24). The old
  ABSOLUTE `1e-6` leaf floor recursed ~50 levels at galaxy scale wherever
  particles clustered — ballooning node count and overrunning the shader's
  64-deep traversal stack. Now depth ≤ 24 at any scale. A depth-capped
  MULTI-particle leaf has no children, so the shader applies a **childless node
  as one COM point** (else its mass would vanish).
- The DM plumbing (`dmParticleCount`, `starCount()`, the `[0,nStars)` draw split,
  `uDMDraw`) is inert while `dmParticleCount==0` — identical to pre-DM behaviour.

## Softening the DIVISION does not soften `normalize()`

`barnesHutForce.glsl` computed every gravity term as `normalize(r) * (G*m/d2)`
with `d2 = dot(r,r) + uSoftening2`. That LOOKS protected — the division cannot
blow up — but `normalize` divides by the RAW length on its own, so `r == 0`
gives `0/0` = **NaN** no matter how large the softening is.

`r` is genuinely zero in a universe: a galaxy's own central black hole is placed
at the galaxy's origin, and the galaxy has stars at its origin too. So the
moment you tick "Simulate physics" on the galaxy you are standing at, one
particle goes NaN, the NaN poisons the shared octree bounds, and the whole
cloud is gone within two frames — the same cascade the DM-particle experiment
died of (above). Symptom as reported: "turned on physics, pressed play, it
disappears instantly."

All three force sites now use the Plummer form, which has no singularity
(`r = 0` yields zero force) and is the consistent law — softening the magnitude
while taking the direction from the unsoftened vector is not:

```
acc += r * (uG * mass / (d2 * sqrt(d2)));
```

- **Only ONE of the three sites had ever fired**; the octree-node and
  depth-capped-leaf sites were the same bug waiting for any two coincident
  particles. Fix all of a shape, not the instance that bit.
- The CPU paths (`physicsObject.cpp`, `renderedObject.cpp`) were already safe —
  they guard `if (d2 == 0) continue;` — and `physicsObject.cpp`'s cloud-source
  loop already used Plummer, so the shader now matches what was there.
- **Plummer is not free.** It differs from the old law by `r/sqrt(r^2+eps^2)`:
  0.2% at milky_way's softening, but up to ~30% for nearest neighbours in a
  SMALL formation where eps is comparable to the particle spacing. No rendered
  frame moved (both reference scenes byte-identical, because they are paused),
  but a small formation left simulating evolves slightly differently now.
- **`UNIVERSE_PHYS=<n>` cannot reach this bug.** It enables physics on the FIRST
  n galaxies, and the camera is never parked at those — a galaxy you are not at
  has no materialised contents, so no black hole, so no coincident pair, and it
  simulates perfectly for hundreds of frames. Four separate reproduction
  attempts came back clean because of this. Use **`UNIVERSE_PHYS_IDX=<gi>`**
  (physics on one named galaxy) or **`UNIVERSE_PHYS_CAM=1`** (the galaxy the
  camera is parked at) instead.

## OPEN BUG: the shared sim frame is anchored on sim[0]

`CloudObject::SimulateSharedForward` sets `simOrigin = sim[0]->position` — the
first simulating cloud — and hands every other cloud to the GPU as a float
offset from it. That is right for the case it was written for (colliding
galaxies near each other) and wrong whenever two simulating clouds are far
apart, which a universe makes easy.

Measured with a cloud at the origin and a galaxy at 2.5e15 AU: the galaxy's
`uFrameOffset` is 2.5e15, whose float ULP is **268 million AU** against a galaxy
radius of 1e9. `pos += vel * uDt` then does NOTHING — one step of motion is a
hundred times smaller than the smallest representable change. Positions freeze
BIT-FOR-BIT while velocities, computed locally, wind up without limit:

| frame | positions identical to start | median speed | max speed |
|---|---|---|---|
| 12 | 15000/15000 | 46 | 109 |
| 120 | 14102/15000 | 198 | 431 |
| 300 | 14431/15000 | 480 | 1050 |

Then stars start teleporting: every non-zero displacement measured was an exact
multiple of 2^25 AU — the ULP, not motion. This is "NEVER add a small offset to
a large absolute position" again, on the GPU, inside the physics shader.

It needs two simulating clouds, so it is not what makes a single galaxy vanish —
but **`projects/milky_way.json` ships a 20 000-particle cloud with
`simulatePhysics: true`**, so starting from the template, generating a universe
and enabling physics on a galaxy lands straight in it. Reproduce with
`UNIVERSE_TEST=2000 UNIVERSE_STARS=15000 UNIVERSE_PHYS=1 SIM_AUTO=1 PLAY=1`.
The fix is to stop anchoring on `sim[0]` and give clouds that are far apart
their own frames; not yet done.

## Spiral arms TRAIL — spin is OPPOSITE to the winding

Every generator (`GenerateGalaxyStars` in universeGen.cpp, and both
`templates/formations/generate_milky_way*.py`) had the galaxy rotating the SAME
way its arms wind, which makes the arms LEAD — the winding grows the polar angle
with radius (CCW) and the placed velocity `(-vc·y/r, vc·x/r)` is also CCW. Real
galaxies trail, so the rotation must be OPPOSITE the winding: the velocity is now
`(+vc·y/r, -vc·x/r)` (CW). The halo force is centripetal, so reversing the spin
keeps every star in equilibrium — a pure look/motion fix, no mass retune.

- **The runtime generator fix corrects every universe and procedural galaxy for
  free** — they are generated from the recipe each run, nothing is baked.
- **Baked formations (`milky_way_*.json`) store velocities**, so they were flipped
  in place: negating the whole velocity vector reverses the spin (positions
  untouched, scatter just re-signed — statistically identical). The non-spiral
  formations (belts, clusters, nebula, disc) were left alone.
- **`projects/milky_way.json`** carries Sol + planets with the disc drift added.
  Only the DRIFT was reversed (`v -= 2·SolDrift`) so the solar system keeps
  orbiting the Sun prograde while the galaxy-scale drift flips; Sagittarius A*
  (at rest at the centre) is untouched. None of this changes a paused frame.

## A nebula is a VOLUME — its own object type, not a cloud

`ObjectType::Nebula` (physicsObject.h). The first attempt was a cloud with a
flag that changed what the passes drew: it inherited the sprite look and the
particle cost and still read as puffs. Points cannot reach the Orion look —
overlapping discs are the ceiling of "points + Nebula render mode" — so a
nebula is a RAY-MARCHED density field drawn on the object's sphere mesh, which
only bounds it. Clouds are untouched. Reuses the object machinery: name,
position, gizmo, keyframes, persistence (`"nebula"` recipe block on the
object; `visualRadius` is the volume radius). Mass 1e-9.

**Cost model — this is what makes it run on a potato.** The field is NOT
evaluated per pixel per step. `nebulaBake.glsl` (compute) evaluates it ONCE
per voxel into an RGBA16F N^3 texture (R emit, G absorb, B baked excitation
from the embedded stars, A a cell hash), rebaked only when the SHAPE key
changes (`SyncNebulaToRender`: seed, reach, detail, density, lights, extent,
resolution, source); palette/emission/dust/steps are read at march time. The
march (`nebulaFrag.glsl`) is one trilinear fetch per step, ~40 steps, and runs
in a REDUCED-RESOLUTION PASS (`Begin/DrawNebula/EndNebulaPass`, Quality &
Speed → Nebula Pass, default 1/2): the scene depth is blitted down (nearest,
what GL allows) so a planet in front still hides it, the volumes march into an
accumulation buffer, and one composite blends it back. The first version was
~130 hashes x 64 steps x every full-res pixel; this is ~1 fetch x 40 x 1/4.

- **Two different blends, and they must not be swapped.** Into the
  accumulation buffer: `glBlendFuncSeparate(ONE, SRC_ALPHA, ZERO, SRC_ALPHA)`
  — colour composites, transmittance MULTIPLIES. Onto the scene:
  `(ONE, SRC_ALPHA)` — dst = col + T·scene. Using the scene blend for the
  buffer gave alpha = 2T: the background came out TWICE as bright inside every
  nebula with zero emission. Found by forcing emission 0 and reading pixels;
  neither the march nor T was at fault.
- **ONE fragment per pixel, by DISTANCE — not culling, not depth.** The proxy
  sphere is double-sided, so both faces rasterise per pixel; the shader keeps
  one by classifying THIS fragment's own perspective-correct distance
  (`length(fragRel)/R`, radius units — a unit mismatch here silently discarded
  EVERYTHING) as the near or far box hit, and dropping the far one while a near
  one exists (`traw0 > 0`; inside the box the lone far fragment stays). The
  march runs on the analytic `[t0,t1]` box segment, so which face survives does
  not matter. This replaced two things that both broke: depth-write dedup
  (proxy-vs-proxy depths TIE in facet-shaped patches under this project's
  1e-7..1e10 z-range — the "flat wedges and a seam" close up) and winding culls
  (the sphere generator's winding punched triangle holes in the far hemisphere
  from a distance — the "part of the mesh missing" the user first saw). Depth
  test is therefore OFF in the nebula draw: a solid IN FRONT is not occluded yet
  (follow-up). On the sphere path `uWorld` = rotation + camera-relative
  translation and `uCamera` is zero, so the centre is `uWorld[3].xyz` (the first
  build solved for a sphere at the camera and drew nothing).
- **GLSL `pow(x, 2.0)` is NaN for x < 0** — the shell/fill used
  `pow((r-rs)/th, 2.0)`; square by hand. (Was not the wedge cause but is a real
  trap.)
- **Shape source**: the recipe (`nebula_common.glsl`: lumpy bubble shell open
  toward the cluster, ridged filaments in bundles, clumps with a radial
  falloff — dropping that falloff put dust at the envelope with nothing
  emitting there, a dark rind — mottled fill, fine turbulence, all inside a
  lumpy envelope that fades OUTSIDE the shell), or **a cloud**: its particles
  are splatted into a source R16F volume (`SplatNebulaSource`, trilinear, sqrt
  normalised) and the fine turbulence is multiplied on top. That is the
  customisation path — any formation or procedural shape becomes a nebula;
  "Attach to cloud" copies position/rotation/bounds; "Re-splat" after editing
  or simulating the cloud (it does NOT track physics per frame). Verified: the
  5k spiral renders as gas with species colouring.
- Bounds are an oriented BOX (`extent` per axis, x radius, each <= 1 so the
  sphere still encloses it) with a slab test in the shader — squash for discs
  and bars; rotate the object to orient. Species from baked excitation (OIII
  inside, H-alpha body, SII rim) in a palette (Natural / Hubble); dense UNLIT
  gas absorbs. Not in RT (`DrawPhysicsObject` returns early — RT would hit the
  bounding sphere as a solid); not an occluder for rim light.
- Not done: reflection term, other recipes (planetary, SNR, dark), universe
  placement, RT integration, per-frame tracking of a simulating source cloud,
  and depth against solids INSIDE the volume (the low-res edge of a planet in
  front is slightly soft).

## Clouds draw in TWO phases: every cloud's light, then every cloud's dust

Haze, gas and cores are additive (`GL_ONE, GL_ONE`); dust is multiplicative
(`GL_ZERO, GL_SRC_COLOR`). Drawn as "each cloud: its light, then its dust", the
image depended on the far-to-near cloud sort — and two COLLIDING clouds swap
that order in one frame when the camera crosses their equidistance plane, so a
whole cloud's dust started (or stopped) darkening the other's light: "a red
blob appears in one frame, and goes back if I fly back". Reproduced in the
harness with two overlapping 5k clouds: sorted vs `CLOUD_DRAW_SORT=0` at ONE
camera differed by 633 px over 96/255 in blob shapes; now 0.

`Renderer::Draw` on a cloud draws the LIGHT phase only and marks
`cloudLightDrawn`; `Renderer::DrawCloudDust` (a second loop over the clouds,
AFTER all their Draws) draws the dust and clears the mark, re-sending the
per-object dust uniforms because another cloud's Draw overwrote them (shared
program). Sum then product — cloud order no longer matters at all, so the sort
is now cosmetic. The look is unchanged for a single cloud (same draw calls, same
order; byte-identical against a back-to-back control) and changes only where
clouds overlap on screen: a far cloud's dust now also darkens a near cloud's
light there. Accepted deliberately — distant galaxies are never that close
unless they are colliding, and far ones are LOD stand-ins anyway.

- **Every raster site that loops Draw over the clouds MUST also loop
  DrawCloudDust** (main.cpp: primary, record raster, snap, compare, PiP). A site
  that forgets it renders no dust — visibly wrong, but at least not silently:
  the flag means a skipped cloud can never grow dust from nothing. RT sites need
  nothing (Draw's raster branch does not run under `rayTracerView`).
- The nav path ignores the phase (draws once on Light; Dust is a no-op).
- `CloudObject::Update` calls Draw itself; the primary loop's dust phase is a
  second loop over `cloudDrawOrder` after the Update loop.

## A solid under a pixel is a POINT SOURCE, not a small sphere

There is no MSAA, so a sub-pixel triangle only produces a fragment when a pixel
centre lands inside it: Saturn from Earth is 0.027 px across and flickered in
and out. Below the pixel floor an object draws as one flux-matched point sprite
(`Renderer::DrawObjectImpostor`, `impostorVert/Frag.glsl`), gated inside
`DrawPhysicsObject` — the ONE funnel every raster site already goes through.

This is NOT the rejected `uSampleWeight`: that made 8 sampled stars impersonate
50 000, a different look. One sphere collapsing to one point AT the resolution
limit is the same object, and the handover is a fade.

- **Flux is exact, then compressed by a POWER** (`kImpostorRange`), which is
  order-preserving. Compressing the object's ANGULAR SIZE instead — the cloud
  path's rule — squashes radius² to radius^0.1, so a body's own size stops
  counting: Jupiter came out seven times DIMMER than Mars when it should be
  forty times brighter.
- **Only the luminance is compressed**, with all three channels scaled by the
  same factor. Per channel washes the colour out of exactly the objects meant
  to be recognisable.
- **A textured planet's albedo is the TEXTURE's average**, area-weighted by
  sin(theta) — an equirectangular map gives a pole as many rows as the equator.
  Its `color` field is normally still the spawn default because the shader
  never reads it, which is why every planet used to come out the same brown.
- **Keep the dot SMALL and bright.** Apparent size comes from the post chain:
  `spikeSourceFrag` keeps only what a pixel exceeds its neighbour six half-res
  texels out, so a wide soft disc cancels itself and gets NO spikes — it just
  sits there as a ball.
- `screenPx` is divided back to `spriteRefHeight` before the flux, or peak
  brightness scales with render height.
- **Below the fade band the mesh is NOT drawn** (`DrawObjectImpostor` returns
  true). It is opaque, and a sub-pixel sphere gets a fragment only on the frames
  a pixel centre lands in it — where it overwrote the dot's core and killed its
  spike. That, and the next point, were the "spike, no spike, spike" flicker on
  planets and stars while panning or approaching.
- **The dot's CORE writes depth** (a second, colour-masked draw, r < 0.5).
  Without it dust drawn later from far BEHIND the body passed `GL_GEQUAL` and
  multiplied the dot down wherever a wisp lay behind it.
- The drawn point size is multiplied by `currentPixelScale`; every size rule is
  in display pixels, and under SSAA the buffer is taller.
- **A far black hole draws NO dot** (`kImpostorHoleGlow` = 0). The findability
  marker at 3.0 made Sagittarius A* seen from Sol ~25x a bright star particle;
  it was hidden only because dust behind it darkened it, and the depth-writing
  core above removed that. With zero glow the dot path returns before drawing,
  so the (black) mesh draws as it always did.

## Light falls off because objects get SMALLER — until the floors stop it

Nothing in this renderer has a 1/d² term. A sprite is a fixed screen size and a
fixed intensity; an object dims with distance only because it covers fewer
pixels and therefore draws fewer, smaller sprites. That works right up until the
floors: a sprite is at least a pixel, a visible chunk draws at least eight
points. Past that an object's light stops falling off ENTIRELY — a galaxy
0.001 px across still drew eight full-brightness stars, so the far field
outshone nearby stars and every galaxy sat at the same brightness no matter how
far away it was (measured: 333x the distance gave 11x less light).

`FarFieldDim(want, drawn)` (renderedObject.cpp) is the correction, and it is
subtractive ONLY — it never manufactures light, which is what separates it from
the rejected `uSampleWeight`:

- `want` is what an object's angular size is worth, at the same stars-per-pixel
  the draw budget uses. Both paths compute it the same way, so a hand-made cloud
  and a galaxy at the same distance dim by the same amount, and the
  chunked→real-pipeline switch is flux-continuous instead of a pop.
- Dividing by `drawn` is EXACT, so which LOD rung the ladder happens to be
  holding cannot change how bright an object is. That is what stops rungs from
  popping as you fly.
- Below the floor the object's own light is compressed rather than followed
  exactly. One fixed exposure spans 1 AU to 1e15 AU, so an exact falloff renders
  the deep field black. How hard to compress is a LOOK decision, so it is a
  setting — `farFalloff`, Stars → Star Haze → **Distance**, default 0.08, range
  0.05 (barely dims) to 1.0 (physically exact). `FAR_FALLOFF=<g>` overrides it
  headlessly. What it selects is effectively how deep you can see: at any
  setting a nearer galaxy always outlives a further one.

An earlier attempt did the opposite — `vHazeBoost` gave back the light a
size-capped haze lobe had lost, up to 48x. That holds an object's TOTAL light
constant as it shrinks, i.e. per-pixel brightness rising as d². Removed.

Never add a floor to a size or a count on a render path without asking what it
does to flux at the small end.

## Procedural surfaces: a recipe, baked ONCE into the same two textures

`SurfaceRecipe` (surfaceGen.h) is ~40 numbers. `BakeSurface` runs
`surfaceBakeFrag.glsl` once and hands the object a colour map and a normal map
through `adoptBakedTextures`, exactly as if they had been loaded from files — so
the surface shader, the RT texture arrays, the inspector preview and the far
dot's colour all work unchanged, and a procedural planet costs what a textured
one does to draw. Nothing per frame. The noise is 3D on the unit sphere: no
date-line seam, no pinched poles.

- **The recipe is what is saved** (`"surface"` on the object, only when enabled).
  No image files: a universe has thousands of planets and derives each recipe
  from the planet's seed (`SurfaceFromSeed`, by size and distance from its
  star), so the in-memory bake has to exist anyway.
- **`Renderer::UpdateProceduralSurfaces` decides WHEN**, by comparing
  `SurfaceHash` with `surfaceBakedHash`: one bake a frame, half resolution while
  the mouse is held, and a universe body waits until it is over 3 px. A slot
  handed to another body drops its textures in `ConfigureUniverseSlot`.
- **RT texture arrays are keyed on PATHS**; a baked surface has none, so
  `UpdateRtPlanetTextures` keys it on `"proc:<hash>:<res>"`. Anything else that
  finds a texture by path needs the same treatment.
- **`ObjectType::SmallBody`** (type code 5) is the same recipe plus real
  geometry: a second bake pass writes a radius map, read back once, and
  `BuildMeshFromRadiusMap` turns it into a free mesh (UVs match the bake, BVH
  for RT). Only the two COARSEST crater octaves go into the geometry — the fine
  ones alias into spikes along the outline at mesh resolution and belong in the
  normal map. `GenerateMeshSphere` clears `freeMesh`, which is how the update
  notices a size change reset the mesh.
- **Scale floors assumed nothing was smaller than a planet.** Atlas is 15 km
  (1e-7 AU). The near plane floor (1e-7), Locate's standoff floor (1e-4), the
  focus-distance floor (1e-6), the minimum move step (1e-7) and three
  `clipW > 1e-6` label tests all hid it or flew through it; they are 1e-9 /
  1e-8 / 1e-9 / 1e-10 / 1e-10 now. The RT mesh test had the same disease in
  WORLD units: `t > 1e-4` and `sphereHitRange`'s `> 1e-4` rejected any mesh
  nearer than 15 000 km. Both are relative to the object's radius now, in all
  six compute shaders.
- **Not done:** sun glint on liquid (the bake writes a liquid mask into the
  colour map's alpha; nothing reads it yet), and vertex displacement on
  spherical planets (their relief is the normal map only).

milky_way.json: Saturn is the real planet now (it was a 1%-mass prop parked
0.85 AU from the Sun with no orbital speed), with Atlas, Mimas, Titan, Hyperion
and Iapetus in its ring plane — three small bodies and two procedural spheres.

## Planetary rings are a LIST, and RASTER ONLY

Defaults describe a Saturn-like system in ONE ring, so "Add Ring" already looks
like a ring. A planet holds `std::vector<PlanetRing> rings` (physicsObject.h), capped at
`kMaxPlanetRings` = 8. Every parameter is per-ring including the plane, so two
rings need not be coplanar. Radii, thickness and centre offset are in PLANET
RADII, so a ring keeps its proportions when `visualRadius` is edited or size
exaggeration is switched on.

Rings render in the rasterizer and in **all six** compute shaders.
`RayTracerObject` is a fixed 96-byte struct with every spare `.w` lane already
carrying cloud params, so rings ride their own SSBO on **binding 6** (`RtRing`,
10x vec4). The look comes from `rings_common.glsl` for both views and
`rings_rt.glsl` holds the RT-only plumbing, so there is exactly ONE definition
of how a ring looks.

In the geodesic shaders rings are **lensed**: `ringsAccumulateSegment` runs on
each marched sub-segment with the segment's own solid-hit distance as its
clip, so rings bend with everything else and a ring behind a surface cannot
show through it. Verified by parking a black hole beside Saturn — the ansae
warp exactly as the planet does.

### Traps the RT port hit

- **Planets are drawn by `DrawPhysicsObject`, NOT `Renderer::Draw`.** Both have
  a `meshType == sphere` RT branch that pushes to `rayTracedObjects`, and the
  one in `Draw` never sees a planet. Anything new that must accompany a planet
  into the RT buffers goes in `DrawPhysicsObject`. **This trap has now been hit
  twice** — the rim-light occluder push also lived only in `Draw`, so
  `rimOccluders` was permanently empty, `uOccCount` permanently 0, and the
  tonemap's "no dust glow on top of a planet" loop never executed once. Every
  `renderer.Draw()` call site passes a CLOUD; that sphere branch is unreachable.
  A push that belongs to a planet goes in BOTH, via one shared helper
  (`AddRimOccluder`) — a second copy is what let this rot unnoticed.
  Consequence worth remembering: **code on a path that never runs is not
  reviewed by reality.** That dead push also stored an absolute world position
  as `float` (quantises to ~1e8 AU in a universe, so the disc lands nowhere
  near the planet) and its consumer multiplied `sphereRadius()` by
  `activeSizeExag()` a second time, though the mesh is already generated at
  `visualRadius * activeSizeExag()` — with exaggeration on, every disc would
  have been 750x too big and blanked the rim across the whole frame.
- **`CaptureImage` uploads `rtLastObjects`, the SNAPSHOT, not the live list**
  (so does the compare harness's RT capture, which goes through it). A new SSBO
  must upload the matching snapshot, and its COUNT uniform has to come from the
  same list — mixing a snapshot buffer with a live count silently renders
  nothing.
- **`rtDirty` will not notice a ring edit.** RT re-renders only when something
  changed, and the check memcmps `rayTracedObjects` — which a ring edit leaves
  byte-identical, because rings are in their own buffer. `DispatchRaytracer`
  memcmps `rtRings` against `rtLastRings` for exactly this reason. Any future
  per-frame RT buffer needs the same treatment or its sliders will do nothing.
- **A ring's owner index is per-object-LIST.** Doppler and plain keep separate
  object lists and clouds push different counts into each, so the two cannot
  share one ring list.
- **Compute shaders have no `fwidth`.** The profile's filter width comes from
  the projection instead: `t * 2 / (uProj[1][1] * uResolution.y)`. That is exact
  rather than a screen-space difference, so it is the better source anyway.
- **A geodesic ray does NOT end when the marching loop does.** Rays that leave
  the marched region finish as a straight line from `pos`/`vel` (`finalPos`/
  `finalVel` in the acyclic pair), and that escape block runs its own solid-hit
  scan. Accumulating rings only inside the loop rendered the ring that crossed
  the planet and dropped both ansae — anything volumetric needs a second call on
  the escape line, clipped at `escTMin`.
- **The two acyclic shaders carry a DIFFERENT `shadePlanet`** —
  `(ro, hitPos, normal, baseColor)`, the nav-style LDR model, with no clouds and
  no night lights. A patch written against the other four will not apply; the
  ring shadow rides their `attenuation` term instead of a radiance vector.
- Under extreme lensing the geodesic shaders draw hard-edged black wedges across
  a planet. That is **pre-existing** integrator stepping, not rings — it renders
  identically with rings switched off.

- **ONE proxy mesh per planet.** `GenerateRingMesh` makes a unit annulus
  parameterised by (radial 0..1, azimuth); `ringVert` builds the real geometry
  — elliptical radius, centre offset, warp — from uniforms. A second ring costs
  a draw call, not memory. Measured: no change to the 700 MB / ~3 s cost.
- **Lights are per OBJECT, re-sent at every lit draw** (`applyStarLighting` in
  renderMesh / renderRing / renderAtmosphere), and each body only gets the
  stars that light IT (main.cpp: the eight strongest by 1/d^2, none under 1e-4
  of the strongest). Both were invisible with one sun and both broke the moment
  milky_way gained a universe: the day/night line, the ambient fill and the
  atmosphere go by a star's DIRECTION alone, so a star 3 Gly behind Saturn lit
  its night side; and once lists differed, the uniforms on the shared program
  were whichever body uploaded last, so Earth was shaded by a generated
  planet's sun and came out as bare blue haze. Same shape as the next point.
- **Nothing in the lit shaders may be a FIXED amount of light.** Sunlight goes
  as 1/d^2; the planet's day-side fill and the rings' ambient were constants.
  Invisible at 1 AU, where Saturn used to be parked; at its real 9.58 AU the
  planet's fill beat the sunlight and the rings' ambient was three times the
  lit ring, which erased the planet's shadow on them. Both scale with
  `lightLevel` (sum of light / d^2) now, in defaultFrag and ringFrag. The RT
  shaders still have the constants.
- **Rings are a LAYER OF PARTICLES** (`ringLayer`, Lommel-Seeliger:
  2 mu0 / (mu + mu0)), not a sheet lit by N.L. As a sheet, with the sun never
  more than 27 degrees above the plane, they drew at a third of the planet's
  brightness; real rings are about as bright as Saturn.
- **`uRingCount` must be uploaded on EVERY `renderMesh`, including 0.** Shader
  programs are shared via `s_programCache`, so a planet with rings otherwise
  leaves its count set and stripes the next planet drawn with the same program.
- **The shadow and the ring read the SAME `ringDensity`**, so a shadow band
  always lines up with the ringlet that cast it. Warp is ignored on the shadow
  side (it uses the flat mean plane) — that is the one deliberate divergence.
- **`opacity` is optical depth, and the radial profile MULTIPLIES it.** Real
  values: Saturn's B ring ~1, its C ring ~0.1. The first version shipped a 0–3
  slider that `verticalFalloff` then squared, so a setting of 2.76 gave
  `tau = density x 11` and every gap and ringlet clipped to alpha 0.99 — a flat
  white sheet. The structure was being computed and thrown away. **If a ring
  looks like a solid disc, it is saturated, not under-detailed.**
- **A ring is THREE frequencies, not one noise function.** `ringDensity` =
  broad zones (dense B vs thin C) x hard-edged gaps (Cassini, Encke) x fine
  ringlets. The first version was five octaves of smooth value noise, which
  cannot produce a hard edge at any setting — so a Cassini division needed a
  SECOND ring stacked on the first. Generating gaps inside one ring is what
  makes a single ring a whole system.
- **Fine detail is pixel-filtered, not just drawn.** `ringDensity` takes a
  filter width (`fwidth(vU)` in ringFrag; world-pixel / ring-width on the shadow
  side) and drops octaves finer than a pixel, and no gap edge is allowed below
  one pixel. Without it a ring crawls with moire the moment it is small on
  screen. In `defaultFrag` that derivative is taken OUTSIDE the ring loop —
  derivatives inside divergent control flow are undefined.
- Saturn in `projects/milky_way.json` is the reference ring: ONE ring, near
  defaults, framed by the saved camera. **The backdrop matters** — pointed into
  the galactic plane the rings are dimmer than the starfield behind them and
  read as washed-out grey; against empty sky the same rings look right. Frame
  the shot off the plane.
- `Snap` renders through `CaptureImage()` (the raytracer) unless the Cinematic
  View is on AND set to Performant, in which case it renders the raster path.
  Both carry rings, in every render method.
- **"Vertical Falloff" is an exponent, not a literal vertical density profile.**
  For a ray fully crossing a slab, any normalised vertical profile integrates to
  the same column, so the parameter would do nothing if taken literally. What it
  actually selects is how fast the ring thickens toward edge-on:
  `pow(min(1/cos, outer/thickness), falloff)` — 0 = no thickening, 1 = exact,
  >1 = exaggerated.
- Draw order is planet → atmosphere → rings, all depth-TESTED and never
  depth-WRITTEN. So the planet correctly hides the far half of a ring, but a
  ring in front of an atmosphere limb draws over it. Only visible on a planet
  that has both.

## Render resolution is a HEIGHT plus the target's aspect

Both resolution settings (Quality & Speed → **RT Resolution**, **Raster
Resolution**) store a w/h pair, but only the **height** is used as the quality
knob — the width is recomputed from the actual target's aspect at render time. A
fixed 16:9 image blitted into a non-16:9 window shifted everything sideways
against the mouse and the overlays, so a preset must never dictate the aspect.
`Renderer::RasterRenderSize(w, h, outW, outH)` is the one place that rule lives
for the raster side; the raytracer's two dispatch sites do the same inline.

`Raster Resolution` defaults to **Viewport** (`0,0` = follow the window).
It drives the live Performant view, its Snap, and the Performant recording
override in `StartRecording`, so the preview and the output cannot disagree.

- **`CineBeginIfActive` is the ONE funnel** for every live raster-cinematic pass
  — editor viewport, fullscreen and PiP all go through it, so the resolution
  rule only has to be applied there. Note this means the PiP renders at the full
  chosen resolution too, which is deliberate (its look must match a Snap) and is
  the main cost of a high setting.
- `cineSSAA` MULTIPLIES the chosen resolution rather than replacing it, and
  `currentPixelScale` is `bufferHeight / targetHeight` so sprites keep their
  apparent size however the two combine. 4K at 2x SSAA is a 7680x4320 RGBA16F
  plus depth, about 400 MB, reallocated whenever the preset changes.
- **The post chain is measured against the RENDER size, not the display.**
  `CineResolveIfActive` passes `cinePostW/H` (the raster render size) to
  `RunPostProcess`, which halves it for the bloom/spike/dust-density targets. Pass
  the display size instead and a 1080p preview blooms differently from the 1080p
  snap it is previewing. At Viewport the two are equal, so the old behaviour is
  reproduced exactly.
- **The `--compare` harness is unaffected** — its raster capture calls
  `BeginRecordRaster(W, H)` with explicit sizes and `currentPixelScale = 1`, so
  the regression baseline stays valid whatever the setting is. Verified
  byte-identical across the change.

## Depth is REVERSED-Z in a 32-bit FLOAT buffer

A 24-bit fixed buffer with the classic `z = 1 - n/d` mapping resolves
`d^2/(n*2^24)`. The near plane follows the NEAREST surface, so parked on one
planet and looking at another, the whole target lands in ONE depth bucket: its
far side z-fights through its near side, and a ring — depth-TESTED against the
planet but never depth-WRITTEN — leaks through the body in triangle-shaped
patches. That is the "parts of the mesh are missing" Saturn. **No near-plane
rule fixes it** (`n = d/10` still gives one bucket at 10 AU), so the MAPPING
changed instead: `glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE)` at init, depth
= `n/d` (near 1, far 0), `GL_DEPTH_COMPONENT32F` everywhere. Precision is
~1e-7 RELATIVE at any distance, independent of the near plane.

Everything that touches the convention, all of which must agree:
- `RenderedObject::perspective` and `ProceduralGenWindow::buildProj` are the
  ONLY rasterisation projection builders (`out[10] = n/(f-n)`,
  `out[14] = fn/(f-n)`; far stays finite so far clipping and `GL_DEPTH_CLAMP`
  are unchanged).
- Depth funcs are `GL_GREATER` (set at init, restored after the cloud passes)
  and `GL_GEQUAL` where `LEQUAL` was — far stars clamp to depth 0, which IS the
  cleared value. `glClearDepth(0.0)`. **Never write `LESS`/`LEQUAL`/
  `glClearDepth(1.0)` again.**
- Every depth attachment is `GL_DEPTH_COMPONENT32F`.
- Anything computing NDC depth by hand must use `n/d` in [0,1] and clamp just
  ABOVE 0, never to 1 (`DrawObjectImpostor` does this). A dot sitting exactly
  at 0 fails `GL_GREATER` against the cleared value and vanishes.

**The nebula depth blit is the trap.** `BeginNebulaPass` blits scene depth into
its own target and runs whether or not a nebula exists. `glBlitFramebuffer`
refuses a depth copy between DIFFERENT formats, and it fails SILENTLY — one
warning, then nebulae stop being occluded by solids for the rest of the
session. Scene targets are 32F, but `glfwWindowHint(GLFW_DEPTH_BITS, 24)` means
the default framebuffer is 24-bit normalised and the scene is sometimes drawn
straight into it, so `EnsureNebulaTarget` matches its depth format to whatever
is currently bound. When querying that: the default framebuffer names its depth
`GL_DEPTH`, a real FBO names it `GL_DEPTH_ATTACHMENT` — asking the wrong one is
an `INVALID_ENUM` returning zeros, which reads exactly like "no depth here".

Verified against the commit before it: `universe.json` **byte-identical** (a
galaxy never writes depth — `glDepthMask(GL_FALSE)`, additive, order-
independent — so precision cannot reach it), a galaxy at 1e13 AU and at the
1e10 pipeline switch byte-identical, the point-source impostors identical to
1 px, milky_way different only along the ring/planet contact (882 px at max 20),
and the deep-zoom Saturn 29 091 px — the chevrons gone. RT and the geodesic
capture move only where a cloud is in frame, because the raster pass builds the
dust-density map the tonemap consumes; with the galaxy removed they are
byte-identical.

## The empty sky is ONE value, for both views

`backgroundColor` x `backgroundLevel` (Background & Grid → Empty Sky) is what
"nothing" looks like. The rasterizer clears every SCENE target to it
(`Renderer::ClearSceneTarget` — cinematic HDR buffer, nav viewport, PiP, record
FBO) and the raytracer returns it where a ray escapes (`uBackground`, replacing
a hardcoded `vec3(0.0)` in all 6 compute shaders). Verified: a non-black
background renders the SAME pixel value in both views.

Post-process ping-pong targets (bloom, spike, dust density) are cleared to black
directly and must stay that way — they are accumulators, not sky.

Before this there were two hardcoded answers: the nav viewport cleared to 0.05
grey and RT returned pure black, so switching views changed the background.
The default is a near-black blue (0.005, 0.005, 0.030 at level 1.2), picked by
the user in the live app; it renders as [1, 1, 13] after the tonemap.

A spheremap still overrides the background when one is loaded. Its UI was
removed on request; the loader, the settings keys and the sampling code are all
still there, so a project with `spheremapEnabled: true` works unchanged.

## Scene scale is ONE rule, for every kind of object

Camera speed (`focusDistance`) and the clip planes come from the nearest
SURFACE across everything in the scene — planets (distance − visual radius),
galaxies (per chunk, so being inside one reports its own size) and hand-made
clouds (distance − bounds radius) alike. It used to branch on what KINDS of
things existed: "nearest planet if any planet exists, else scan clouds". So a
single planet dropped into a universe drove the speed for 3555 galaxies, a
universe with no planets left the near plane at its 0.05 AU cap (swallowing any
true-scale planet), and milky_way only felt right because it happens to have
planets at AU scale. Verified with `SCALE_DEBUG=1`: planet 50 AU away in a
universe → focus 50 (planet wins); the same planet at 5e9 AU → 2.7e8 (field
wins); milky_way unchanged.

The one property that is still per-kind is deliberate: if the nearest thing is
a diffuse FIELD, travel may use field scale (`largestFieldRad * 0.02`), because
crossing a galaxy at "nearest star" speed takes tens of thousands of
keypresses. Next to a planet, the planet still wins.

## A star's identity is FROZEN — a hash is not noise

Every per-star attribute in the raster cloud path — colour, magnitude, whether
it resolves as a core or melts into haze, whether it is hot enough to seed gas,
and its dust-lane sample — is `hash13(position / dustScale + 17)`. A hash is
not noise: `hash13` has a slope of ~30–60 per unit, so a move of 0.1 % of the
galaxy radius wraps it completely. Hashing the LIVE position therefore
re-rolled every moving star on every physics step: that was the flicker on a
simulating galaxy, and why moving the CAMERA never flickered (positions did not
change). Measured on the 5k formation at simSpeed 0.02, where per-frame motion
is negligible: the old build still changed 46k pixels/frame (mean |Δ| 5.4) and
the frame's total brightness wobbled; now 0.4, seventeen pixels over 32/255,
none over 96.

The fix is `aHashPos` (attribute 3, `hashVbo`) + `uHashScale`: a copy of the
position and the dust scale captured when the particle SET is defined
(`LoadCloudFromFormation`, `GenerateMeshCloud`, promote via
`releaseCloudGlObjects`), flagged by `hashDirty`, and never refreshed by a
physics readback or a timeline restore. For a cloud that has not moved the
frozen values equal the live ones, so still images are bit-identical (verified
by `cmp` against a control build). Dust is sampled at the frozen position too,
so a star's dust rides with it instead of the star flowing through a lane field
pinned to the galaxy frame — the whole galaxy moves as one thing.

- **The chunk path (universe galaxies) deliberately still hashes on `aLocal`.**
  Its stars never move, and a star must keep its colour across LOD rungs, which
  only a position hash gives. `frozen = (uChunkExtent <= 0.0)` in cloudVert.
- **Do NOT switch the particle path to `gl_VertexID`.** Zero-cost, but it would
  reshuffle every existing cloud's per-star colours (same population, different
  individuals) and make promote/demote pop between the two paths. The frozen
  position keeps both consistent. (Particle ORDER is stable through the GPU
  readback — index i is particle i throughout — so ID would be a valid key,
  just a look-changing one.)
- **The stale comment that started it**: cloudVert used to say position hashing
  was for parity with the raytracer's `hash13`. `galaxy_common.glsl` shows the RT
  hashes by INDEX (`gxStarMag(idx)`) with a different hash — that parity was
  gone long ago. Read the other side before trusting a "for parity with X".
- **`uHashScale` must be uploaded per object in BOTH `renderCloud` and
  `renderCloudDustDensity`** — programs are shared, and the density pass runs
  later for each rim cloud.
- **Rim factors bake when positions changed, not on a clock.**
  `updateCloudRimFactors` used to run every 30 draws (hold, then jump, twice a
  second through a physics run — the "dust jumps around"), on a nearest-cell
  48³ grid with a hard f³. Now it triggers on `cloudGpuDirty` (a static cloud
  bakes once) and blends each star toward the new value (`kRimBlend` = 1/6) so a
  cell crossing fades. TRAP: the first bake runs BEFORE `setupRender` has
  created `rimVbo`, so it has nowhere to upload — it must not count as done
  (`rimFactors.clear()` on the no-VBO path) or the factors are never uploaded
  and a static cloud's rim light silently reads as zero. The old code survived
  that only because its counter quirk baked twice. Found as 102 dark pixels on
  the image's left edge in a byte compare — a mean would never have shown it.
- Not touched, noted: the RT dust-light bake (`updateCloudDustLight`) keys its
  placement stage on the live `dustInfluence`, so under physics it re-bakes the
  expensive stage every frame. Perf, not flicker; RT-only.

## Never derive a per-scene render parameter from ONE object

`uDustInfluence` — the world scale the per-star colour/magnitude hash and the
dust-lane field are measured in — used to be a single global taken from
`clouds[0]` and applied to every cloud. Respawning a galaxy onto a 3 AU
formation file put that object at index 0, which set the scale to 0.106 for a
universe of 1e9 AU galaxies: `aLocal / uDustInfluence` reached 1e10, past
float's 24-bit mantissa, so every star in every galaxy hashed IDENTICALLY —
uniform colour, nothing above the resolved-star cut, just haze. It looked like
"the spread of the stars but not the stars".

Each cloud now derives its own scale (`RenderedObject::ownDustInfluence`) from
its own chunk extent or RMS radius. Any new shared render parameter must be
per-object the same way; one object must never be able to define how another
one is drawn.

## A universe generates bodies, and only a few are ever real

Each galaxy DESCRIBES a central black hole (M-sigma off its own rotation curve
— use vFlat/2 for the bulge dispersion, `vFlat/sqrt(2)` overshoots Sgr A*
twelvefold), nebulae out in the disc, and star systems. All from the galaxy's
own seed, so nothing is stored and a universe stays a few bytes.

**Systems sit on the galaxy's OWN stars.** A short prefix of the star field is
cheap to generate, and star `i` is the same star at any count (the generator
draws its cluster knots with a fixed count BEFORE the star loop, which is what
preserves the prefix property) — so what you fly at is what materialises, and a
system keeps its identity as the LOD ladder climbs. Gating systems on being
inside a galaxy was circular: you could not find a star until you were at one.

**The pool is allocated once and recycled IN PLACE, never erased.** Same shape
as a galaxy promoting. Erasing would leak — `deleteObject` frees no GL handles
— and would shift every later index under `selectedIdx`, `hoverIdx`,
`dynParent` and `nebula.sourceCloud`, all of which are bounds-checked and would
silently retarget. `reserve(256)` on `physicsObjects` is a PHANTOM: no
destructor touches GL and the move is noexcept, so reallocation is a correct
relocation.

- **Choose by apparent size, not distance.** By distance the budget went to
  planets far too small to see. But a star is 0.005 AU and a planet 4e-5, so on
  size alone they lose to every nebula in the sky for ever — hence a reserved
  share for WHOLE systems (a planet without its star reads as a bug).
- **Throttle by COST, not count.** Only a nebula is expensive (it rebakes a
  volume). A flat few-per-frame cap meant a 256-slot pool took 64 frames and the
  body you had just flown to was still not live.
- **A nebula's volume is 7.1 MB at the stock 96³** — 300 MB for 42 of them, for
  something 33 px across. Generated ones use `nebulaVolumeRes` (48 = 0.88 MB).
- Edits are remembered against a body's stable `key` (derived from its star's
  index), detected by comparing against where the pool PUT it — so the gizmo,
  the inspector and bring-to-me all work without knowing this exists.
- **Absent keys mean OFF.** A universe saved before contents existed must not
  grow them, so the loader's fallbacks and the struct defaults are deliberately
  DIFFERENT numbers — same split as keyframe smoothing. Do not unify them.

## Dust, haze and star settings belong to each CLOUD, not to the project

`CloudLook` (cloudLook.h, on `RenderedObject::look`): per-cloud values for the
cloud SHADER's dials — dust (amount, patchiness, concentration, patch size,
reddening, darkest, settle), stars (dynamic range, size, resolved, populations),
haze, gas, distance falloff, near-star limit, and a brightness OFFSET in stops
on Star Field vs Planets. They are plain settings in the cloud inspector, beside
temperature. **Their sliders were removed from Rendering Settings on purpose**
(the first version had both, with a tick box per row to choose, and that was
confusing): there is no project-wide dial for these any more.

The project's old values are still loaded and saved, with no UI, as what a cloud
that has never been touched draws with. That is what keeps existing projects,
and every untouched universe galaxy, looking as they did; it is a fallback, not
a setting. Only what a cloud has been given is stored: `"look": {...}` on a
cloud, or on a universe galaxy's override (having one is what makes it an
override). How generated galaxies should get varied looks is not decided yet.

- **`Renderer::LookValue(ro, key)` is the ONE place a value is resolved**, and
  `PrepCloudLook` + `UploadCloudLook` are the only uploaders. The cloud program
  is shared, so both run before EVERY draw of a cloud (light, dust, density);
  anything new that draws a cloud must call them or it inherits the last
  cloud's look.
- **It costs nothing per frame**: these were already uploaded once per cloud.
  Exposure, bloom, spikes, glare and the sky act on the finished picture and
  cannot be per cloud.
- **A far galaxy with a look leaves the batch** (`TryFarGalaxy`: the batch has
  one set of look uniforms, the project's) and draws alone with its own. Fine
  for a handful; giving hundreds of far galaxies their own look would want the
  look in the batch record instead.
- **The dust-density pass keeps its old quirk when no cloud has a look**: every
  cloud is drawn with what the dust loop left on the program (the LAST cloud's
  dust scale). That is part of the tuned look, so it is only replaced once some
  cloud has a look, and then the others are put back to project values at that
  same last scale (`dustLoopInfluence`).
- `starLumPivot` answers the PROJECT's spread exactly from a one-value cache
  (so nothing drawn with it moves) and every other value from a 512-entry
  table. A small cache of exact answers was tried first and thrashed as soon
  as universe galaxies had seeded looks: thousands of distinct spreads a frame,
  2048 exp() each, universe.json 7 s -> 20 s to frame 90. Any per-cloud value
  that feeds an expensive solve needs a table, not a cache.
- Sprite density reaches the shader through the global `gSpriteRefHeight`, set
  by `PrepCloudLook`: it is per cloud only because that runs before each draw.
- Not per cloud: Edge Light (applied once in the tonemap) and Sprite Density
  (a Quality setting that far dots use too; the key exists in `CloudLook` but
  has no UI). The raytraced view ignores looks entirely and draws with the
  project's saved values, which can no longer be changed from the UI.

## Clouds are created in ONE window, with a real-renderer preview

`ProceduralGenWindow` ("Create Cloud", proceduralGen.cpp) has three modes —
Galaxy, Sculpt, File — one shared Appearance section (temperature, render mode,
dark-matter halo and the per-cloud settings from `CloudLookRows`, the same table
the inspector draws), and one Spawn button. The Spawn menu's Cloud tab is only a
button to it: it used to carry its own file picker, temperature and render mode,
which made three ways to spawn across two places. The plain random "Procedural"
blob (count + size) can no longer be created; Sculpt covers it.

The preview has two views. **Viewport** is the window's own dots-and-grid
shader. **Cinematic** is the real cloud pipeline: `Renderer::Begin/
EndCloudPreviewPass` (exploreSearch.cpp, beside the search preview it is
modelled on) moves the camera to the creator's orbit position, forces the raster
cinematic path on for the pass, and main.cpp draws ONE hidden cloud that is
never in the scene (`previewCloud`, rebuilt when the creator's particle
generation counter changes).

- It redraws only when the window asks (`wantsCinematic`): eight frames after
  any change or orbit, so the picture settles, then nothing.
- It renders at the live cinematic pass's size (`lastMainCineW/H`) and the
  window crops the middle to its own shape. A size of its own would reallocate
  the HDR and post buffers twice a frame while it redraws.
- `gLfCount = 0` for the pass: a scene's black hole must not bend a cloud that
  is not in the scene. The main pass recomputes the lens every frame.
- The preview is capped at 50 000 particles, and dust and haze depend on how
  many sprites overlap, so a larger cloud reads thinner here than once spawned.
- `PROCGEN_TEST=<0 sculpt|1 galaxy|2 file>` opens it in the cinematic view
  headlessly and dumps `/tmp/procgen_preview_WxH.rgba` (raw, bottom row first).

## Variety: what a generated system contains beyond a star and bare planets

`UniverseParams::variety` (0..1; universe creation menu, saved per universe).
**0 is bit-for-bit the old generator, and an absent key loads as 0** (the struct
default for a NEW universe is 0.3 — same deliberate split as the other content
keys). milky_way 0.3, universe 0.6, universe2 1.0.

- `GenerateStarSystem` builds the plain system first, exactly as before, then
  the variety pass draws from ITS OWN rng stream and only edits or appends. So
  raising the dial never reshuffles the planets that were already there.
- It adds: other star types, a companion (star or hole), a hole as the primary
  (nearly always with a companion, since a hole lights nothing), moons, small
  bodies past the last planet, tilted orbits, and at the far end irregular or
  oversized planets. Measured over 4000 systems: holes 3% / 12% / 35% and
  binaries 21% / 33% / 52% at 0.3 / 0.6 / 1.0; 7.2 to 9.7 bodies a system.
- Extra bodies take key slots after the planets (`GalaxyContent::slot`); the
  companion has a fixed slot. A system's hole is `Kind::BlackHole` with
  `starIndex >= 0` — anything that means "the galaxy's central hole" must test
  `starIndex < 0`, not just the kind.
- A system hole is DRAWN far larger than its mass says (capped by variety), and
  some galaxies' central holes likewise (`GenerateGalaxyContents`): only the
  radius grows, the mass stays physical so a simulated galaxy is not torn up.
- The LOOK (air, cloud, rings, irregular shape, shuffled colours) is derived in
  `DressGeneratedBody` (main.cpp) from the body's seed when its slot is
  configured. Nothing is stored.
- Harness: `UNIVERSE_VARIETY=<v>`, `UNIVERSE_STAR=<0-3>`,
  `UNIVERSE_BODY=n<k>:<radii>` (k-th body of that star's system, and it prints
  the system). The camera looks down -Z, so use a project whose saved camera
  angles are zero, and pick a body with offset.z < 0 to see its lit side.

## Universe galaxies have seeded looks, and contain CLUSTERS

**Looks.** `GalaxyLookFromSeed` (universeGen.cpp) rolls a look and a
temperature from a galaxy's own seed, in the same ranges as the cloud creator's
Random button. It is kept beside the user's look (`RenderedObject::seedLook`,
`seedLookAmount` = Variety x the galaxy's own 0.35..1), and
`Renderer::LookValue` blends project -> seeded by that amount unless the cloud's
own `look` has the setting. So Variety 0 changes nothing, nothing is saved for
it, and a user edit still wins and is still the only thing that makes an
override. `CloudObject::drawTemperature()` does the same for colour (only while
the stored temperature is still the default 4500).

- **Tiny far galaxies still batch, with the PROJECT look** (`lookProjectOnly`
  during `FlushFarGalaxies`; `farBatched` on the object). A few pixels of smudge
  cannot show its own dust, and thousands of single draws would undo the
  batching. A galaxy takes its own look once it is big enough to draw alone, so
  there is a change of look at that handover.
- The density pass restores project values ONCE after a cloud with its own
  look, not per cloud: `rimClouds` can hold thousands of batched galaxies.

**Clusters.** `GalaxyCluster` / `GenerateGalaxyClusters`: small clouds a galaxy
contains, each with a full look of its own, which is what lets one cloud type
be a knot of stars, a glowing nebula, a dark dust patch, or the RING round an
oversized central hole (the blackhole project, occurring naturally: only
galaxies whose hole Variety drew oversized get one). `clustersPerGalaxy` on the
universe (absent = 0); the volumetric Nebula objects are separate and remain.

- `UpdateUniverseClusters` (main.cpp) makes them real for the ONE galaxy the
  camera is within 1.6 radii of, one per frame, as ordinary `CloudObject`s with
  `uniRecord` set and `uniIndex` -1 (so: not saved, not taken for a galaxy) and
  `uniClusterGal/Key`. Slots are appended or rebuilt in place, never erased;
  past 24 the furthest one belonging to another galaxy is reused.
- **Brightness is sprite overlap, so a cluster needs stops taken OFF.**
  Thousands of sprites in a small patch outshone the whole galaxy and pulled
  the exposure down until the galaxy vanished; each kind carries a negative
  Brightness offset (the last `SetLook` argument). Tune that, not the haze.
- They are drawn far larger than real ones (1 to 6 percent of the galaxy's
  radius) or there would be nothing to find.
- `CloudObject::Update` skips a cluster under a pixel across.
- Edits to a cluster are NOT remembered: it is rebuilt from the seed.
- Harness: `UNIVERSE_CLUSTERS=<n>`, `CLUSTER_DEBUG=1`; park inside the galaxy's
  reach (`UNIVERSE_CAM_DIST=1.4e9`) or none are made.

## Cost traps

- **The RT path costs clouds × sample points, and a universe has THOUSANDS of
  clouds.** Giving chunked galaxies a CPU sample made every one of them feed
  the RT accumulator and the dust-light bake: 3555 galaxies × 2000 points =
  7.1M points, **5 GB and ~10 s/frame**, while 3554 of them projected to under
  0.03 pixels. `Renderer::Draw` now skips chunked clouds whose disc is under
  half a pixel at 1080p (a fixed reference, so a low RT live resolution cannot
  cull what the final render would show). Any new per-cloud CPU work must be
  screen-size gated the same way — measure with `/usr/bin/time -f %M` on
  `projects/universe.json`, which should stay near 700 MB / ~3 s.

## Conventions

- Commit messages: `fix:`, `add:`, `change:`, `misc:` + a short plain-language
  summary.
- Commits must appear authored solely by the configured git user. **No
  co-author, attribution or "generated by" trailers.**
- Never commit without being asked. Never push without being asked.
- Do not commit: `templates/dataset/` (643 MB source catalogue, gitignored),
  `templates/starfields/` (derived, regenerable via `tools/gaia_to_starfield.py`).

## Design docs

`docs/universe.md` — the universe feature: design, decisions, implementation
status, known bugs, and the agreed next step. Read it before touching universe
generation.

## A large cloud's soft passes are drawn SMALL and laid over the scene

Glow, gas and dust (and their Join copies) are where nearly every pixel of a
galaxy goes: about twenty sprite draws, each pixel running noise. Measured from
the Milky Way project's saved view on the Renoir iGPU: 49 ms a frame with them
drawn straight into the scene, 25 ms drawn small (both at supersampling 1.5).

`renderCloud` (the `LowRes` block) draws them into a shared smaller target and
lays the result over the scene in one step: added for light, multiplied for
dust. Dust is at 0.75 of the VIEW's size, glow and gas a third smaller again.
Star points, grain and hosted stars stay at full size. Scene depth is blitted
down, so a planet in front still hides them. `CLOUD_LOWRES=<k>` /
`CLOUD_LOWRES_L=<k>` set the two scales (share of the buffer); 1 = off.

- **Only a cloud filling over 10% of the view height, or one the camera is
  inside.** A small cloud would pay three full-screen composites for nothing.
- **Not with a black hole lens in the scene** (`gLfCount > 0`): the bent
  sprites are sized by the height they are drawn at and blackhole.json came out
  visibly different. It is byte-identical with the gate.
- **The bulge glow over the dust is drawn straight onto the scene.** Summed in
  its own target first it came out brighter (the scene's 16-bit floats round
  part of each faint sprite away when added to an already bright middle), the
  centre rose 8%, and auto exposure pulled the WHOLE picture down 6%. Found by
  bisecting the passes; a mean alone only said "dimmer".
- **Torn Edges' pixel filter is told the scale** (`uFwScale`), so it keeps the
  detail the full-size picture would have.
- **The separate dust-map pre-pass is gone on this path.** Star points over the
  dust read the dust picture itself (`uDustMapOn == 2`): its red channel is
  dimmed by exp(-depth) and nothing else (`dustExtTilt` leaves red at 1), so the
  depth is `-log(red) / (uDustStrength * uDustDepth)`. A cloud not on the small
  path still draws the old map.
- The measured result against drawing directly, same view: no pixel over 24
  levels apart, mean 23.89 both.

**Where the rest of a frame goes** (same view, the galaxy's own passes removed):
about 19 ms, of which the 2000-galaxy universe is ~13 ms of per-galaxy CPU and
draw calls and the second (Cinematic View) pass ~4.5 ms. Post processing is
1-2 ms. The second pass is skipped while its window is hidden (`pipVisible`).
Batching far galaxies in the plain view was tried and bought nothing.

**Supersampling is OFF by default** (`cineSSAA` 1.0, 2026-12-13, at the user's
request; every project file was set to 1.0). It cost 2.25x the galaxy's pixels
for a difference the user could not see, and at 1.5 a view with a lit planet in
front of the galaxy came out about 45% DARKER than the same view at 1.0 or in a
Snap (untraced; it is in the exposure, not in the passes above).

## The far field is KEPT between frames

A universe's far galaxies were tested, sorted and packed into the far batch
again every frame, in both views, though nothing about them changes from one
frame to the next but the camera. `Renderer::farCache` keeps the batch for each
LIVE view (0 main, 1 Cinematic View): points stay on the GPU, records are kept,
and a frame only redoes each record's camera-relative centre
(`updateFarCacheRecords`). A galaxy in it is passed over before its `Update`
(`farFrozen` in main.cpp, `CloudObject::farUnchanged`).

- **Rebuilt when** the camera has moved `kFarCacheMove` (1e-3) of the way to
  the nearest kept galaxy (size and brightness follow distance), zoom or view
  size changes, any UI item is held, or a galaxy in it changes or goes.
- **The bake faces each galaxy** (`faceRot` in `probeFarGalaxy`), so what it is
  given does not depend on where in the frame it was; every batchable far
  galaxy goes in, in view or not, and each frame draws the ones in view.
- **Captures do not use it** (Snap, recording, preview, `--compare`), so the
  harness capture is byte-identical with it on. `FAR_CACHE=0` turns it off.
- **Any site that loops the live clouds must use `farFrozen` + `farDustLoop`
  between `FarCacheBeginPass` / `FarCacheEndPass`**; the dust loop flushes the
  far field first and keeps the "last cloud leaves its dust scale" upload.
- The plain view batches too (solid 2 px points); the cloud's temperature
  reaches the fragment shader as `vBaseT` because a uniform cannot be per galaxy.
- **Known, unexplained:** in a universe-only view the kept field matches the
  one-galaxy-at-a-time path (`FAR_BATCH=0`), while the per-frame batch draws
  the same records black. Milky Way matches all three.

## Sleeping galaxies: the loops do not visit what the kept far field holds

Keeping the far field took the DRAWING of far galaxies out of a frame, but every
loop over the clouds still came to each of them: the draw order sort, the detail
ladder, promotion, the scene scale, the contents scan, the frozen test. That is
cost per galaxy per frame for nothing, and it is what grows when the universe
is made denser.

`CloudSleep` (`gSleep`, main.cpp) is the list of galaxies that sit unchanged in
the MAIN view's kept field. While it stands, those loops walk `awake` only, and
the renderer is told of the sleepers in one call (`FarCacheMeetAsleep`, then
`FarCacheNoteInView` for the ones in view). Measured on the saved Milky Way
view: 2010 of 2042 clouds asleep, detail 0.94 -> 0.02 ms, sort 0.47 -> 0.

- **Made on the first frame a kept field is reused** (`FarCacheHolds(0)` at the
  top of the frame), so a moving camera, which rebuilds the field every frame,
  never pays for the list. Dropped when the field's `gen` or the cloud count
  changes.
- **A galaxy sleeps only if** it is in the field as it stands
  (`farUnchanged`), the ladder does not want MORE stars for it wherever the
  camera turns (`GalaxyLadderStep`), and it is under the promote line. One the
  ladder would thin 128 -> 64 sleeps too: the far field draws
  `min(count, cap)` points, so the thinning shows nowhere, and it is done the
  next time the camera moves.
- **Three guards against a change nobody announced:** a click, a key or a held
  control (`Renderer::UiPoked`) puts every loop back to all clouds for two
  frames and drops the list; a sixteenth of the sleepers is re-tested each
  frame; and the cloud loop re-checks the field and the count after
  `FarCacheBeginPass`, because the camera can move mid-frame.
- What each loop still needs of a sleeper is kept on the list: its centre and
  extent for the scene scale (`Renderer::FarBody`), the 48 nearest for the
  contents scan, and the nearest of all for the dust loop's "last cloud leaves
  its dust scale" upload.
- The Cinematic View's pass and every capture use their own full order.
  `CLOUD_SLEEP=0` turns it off.
- **Anything new that loops the clouds every frame should take the awake list.**
- Not per galaxy, and still every frame: `UpdateUniverseContents` works out
  the contents of the 48 nearest galaxies again each frame (~0.9 ms).

## Distant Galaxies and Real Stars: two brightness dials, in stops

Light & Exposure -> Advanced, saved in projects (`farGalaxyStops`,
`realStarStops`). Defaults **+5.8** and **+3.0**, set by the user by eye
(2026-12-13); 0 is exactly the look before they existed.

- **Distant Galaxies** multiplies a universe galaxy's far dim in
  `NearGalaxyLift` (so only galaxies with `farRefDist > 0`), full under 4 px of
  radius and gone by 36 px, so nothing steps at the handover to the real
  pipeline. It is part of the kept far field's key.
- **Real Stars** adds to the log of a hosted real star's light at the camera
  (`uRealStarLift`, cloudVert), so brighter means larger AND stronger and the
  near ones lift out of the background first.
- The Milky Way project holds 229 real stars (the Big Dipper included), not
  the 28 an old commit message mentions.

## Galaxy cards: a mid-sized galaxy is drawn once and shown as a picture

`Renderer::GalaxyCard` (renderer.h, `GalaxyCardState` / `GalaxyCardBake` /
`DrawGalaxyCard`). A generated galaxy from 2.5 px of radius until its disc is
about 80% of the view height is drawn ONCE through the ordinary pipeline and then laid on a card
standing in space where the galaxy is. Live views only (it rides the far
cache's pass slots); off with a lens in the scene. `GALAXY_CARDS=0` = off.

- **The bake faces the galaxy and crops the middle.** The whole view is drawn
  with the view rotation turned to the galaxy and
  `glViewport(-(W-bw)/2, -(H-bh)/2, W, H)` on a small target, so every size in
  the shaders is what it is in the real frame. The card is the plane facing
  the bake direction, so panning stretches it as perspective would.
- **Two pictures, on black and on white.** Every cloud pass is an add or a
  multiply, so black gives the light as its own dust leaves it and
  white minus black is what the dust lets through. The card multiplies what is
  behind by the one and adds the other, in the LIGHT phase at the galaxy's
  place in the far-to-near order: nearer clouds' dust still covers it, and its
  own dust only darkens what is behind it (the ordinary path also darkens
  nearer clouds that overlap it).
- **Always drawn from the REAL galaxy.** A stand-in sets `cardWantsReal`;
  main's promotion pass makes it real for one frame; the card is baked; it
  goes back to a stand-in with the card over it (`cardRealShown`, which also
  keeps the LOD ladder off it). So every galaxy in the range shows its real
  structure and only the picture is kept.
- **A card stays up until its replacement is drawn**, even out of date, and
  the new face FADES IN over the old (two faces, `kCardFadeFrames`). Rebake at
  a 10% change of on-screen size (`sizeK`: view height, zoom and distance in
  one; an exact zoom compare rebaked on every zoom tick), 3 degrees round, or
  a change of exposure lift, void or the brightness dials; two bakes a frame.
- **What makes a card good is how FAR the galaxy is (over 4 reaches), not how
  small it looks**, so a far galaxy zoomed to fill the view is still a card.
  While a UI item is held the real ones draw live and `galaxyCardEpoch` marks
  every card for a redraw on release.
- **Up to six galaxies are real at once** (`NEAR_PROMOTE_MAX`), and one stays
  real out of view and down to half the size it was promoted at. It was ONE,
  and with near galaxies each turned into its stand-in and back as another
  became the largest. Their size is measured the SAME way in both states
  (`galaxyChunkExtent`): measured two ways, two similar galaxies traded the
  promotion every few frames.
- **Nearby Galaxies** (`nearGalaxyStops`, default -2): a galaxy is brightest to
  the pixel when it is a small disc (most points per pixel), so neighbours
  outshone the galaxy the camera is beside. The dial acts from 16 px of
  BOUNDING radius until the galaxy fills the view (the visible part is a few
  times smaller than the bounding radius, which is why a first version ending
  at 80 px did nothing), in the stand-in, the real path and so the cards.
- **Zoom is a telescope for star points** (`zoomNear` in `PrepCloudLook`):
  below a 38.5 degree view, the Depth reference and the outside-the-galaxy
  measure are scaled by the magnification, so a far galaxy's points come back
  as it is zoomed into. They shrink with true distance, so without it a
  galaxy 2 Mly off was glow and dust at any zoom, card or not.
- milky_way.json carries a second universe, a "local group": 40 galaxies in
  12 Mly, seed 142555, three of them Andromeda-sized at 1.9 to 2.5 Mly.

## Glow seen from among the stars: a lobe widens until its neighbours overlap

A glow lobe is a fixed size on screen. From outside, a galaxy's worth pile into
one smooth light; from inside or zoomed far in, the near ones are spread over
the view and each stood alone as a pale round stain, with or without a star
point in it. In cloudVert (pass 0, above Join Glow) a lobe is now at least
`2 * (gap / depth)^1.5` of the view wide, with its light divided by the area it
gained (`vUnresGain`), capped at a quarter of the view height and not drawn
once under 0.3% of its light is left. `uHazeGap.x` is the cloud's star spacing
(`rms * cbrt(4 pi q / n)`, uploaded in `uploadDustParams`), `.y` the strength
(`HAZE_SMOOTH=<k>`, 0 = off; no slider yet).

- **Gated by `uDepthOut`** (off by half way out, about 1.35 reaches). Without
  the gate it also smoothed and dimmed the outer arms in the saved outside
  view, and those separate puffs are that view's look.
- So it needs the cloud to have a Depth setting, and it follows the zoom
  telescope: zoomed far into a galaxy counts as being among its stars.
- Not for stand-ins (`uChunkExtent > 0`) or real stars.

## The sky picture: the home cloud's soft layers are drawn once, as tiles

`Renderer::Sky` (renderer.h; `SkyBeforeLight`, `SkyBakeTile`, `SkyFillLayer`),
hooked in `Renderer::Draw` before a cloud's light phase. For the cloud the
camera is in or within 4 reaches of, the three small soft layers of
`renderCloud` (glow+gas, dust, gas over the dust) are kept as tiles looking out
in fixed directions, and `gSkyMode` tells `renderCloud` what to do with those
layers: 0 draw, 1 draw ONLY them and hand each to `gSkyStore`, 2 fill them with
`gSkyFill`. Star points, real stars, bulge glow stay live. UNTESTED by me when
written (2026-12-13): the user asked to try it by hand.

- A tile is the ordinary view turned to a grid direction (same trick as the
  card bake), so sizes match the real frame. Each pixel takes the covering
  tile it is nearest the middle of (hard partition, no blending: blended dust
  would come out lighter at seams).
- One tile a frame, only after the camera has held still 12 frames; the view
  first, then round it; 16 tiles at most. Dropped on movement past
  1.3e-3 of the distance to the nearest part, any zoom / size / look change,
  or moved points (`positionsDirty`). Shown only at the zoom it was made at.
- Light is shown at today's `StarScaleGain()` by a multiply, like the cards.
- Main view only (`farCacheSlot == 0`); needs the low-res path to be active.
  `SKY_PICTURE=0` = off.
- Also: cards no longer rebake on star-field gain or void changes (gain is
  applied when shown), and the dust-density pass skips far batched galaxies
  (`RIM_FAR=1` restores).

## PERF=1: where a frame goes

`PerfMark(name)` charges the time since the last mark to a name, `PerfScope`
times a block inside one (printed indented); both `glFinish` first, so they are
whole costs. Averages print every 60 frames. Marks run through the main loop
(main.cpp) and `EndFrame`. `EXPLORE_MODE=1` puts the harness in exploration at
frame 1, and `COMPARE_FRAMES=100000` with a `timeout` keeps it on live frames
(captures do not use the far cache, cards or sky pictures).

**A harness window the compositor shows nowhere gets one frame a second**, and
the total is then all `(wait for display)` (seen: 1085 ms a frame, 968 of it
waiting). The rows are still right, but 60 frames take a minute and the first
report is the warm-up. `vblank_mode=0` in the environment lifts it.

Measured 2026-12-13, saved Milky Way view, exploration, 1200x800: 47.6 ms with
`SKY_PICTURE=0`, 31.9 ms with it. What the first run found that nobody had
looked at, all per frame and none of it visible:

- **Deep Sky** (deepSkyFrag) was three 5-octave noises a pixel. They depend on
  direction only, so they are baked once into a 1024 cube map
  (`DrawSkybox`; `DEEP_SKY_BAKE=0` = per pixel). The bake repeats the shader's
  `h31 / vnoise / fbm`: change both.
- **Every generated planet's atmosphere and rings were drawn wherever it was.**
  `Renderer::BodyOutOfView(ro, radius, minPx)` skips what is off screen or
  under half a pixel; also a planet's lights when it is only a dot
  (exploration only: the Cinematic View has another camera).
- **The nebula pass ran with no nebula in view** (clear, depth copy, a full
  screen blend). `NebulaDrawOrder` drops off-screen ones and the live sites
  skip the pass when the list is empty.

Left: post processing ~6.6 ms, and ~7 ms of loops that visit all 2040 galaxies
every frame (draw loop, dust loop, contents, detail, scene scale). That last
one grows with galaxy count and is what a denser universe has to remove.

## Sprite sizes are a FRACTION OF RENDER HEIGHT, not absolute pixels

Brightness in this renderer comes from sprites OVERLAPPING (see "Light falls off
because objects get SMALLER"). Every sprite size was therefore a look decision
expressed in absolute pixels — the haze lobe a fixed `clamp(..., 8, 160)`, the
dust and gas puffs perspective-sized but clamped to absolute pixels, the star
core a fixed `2..9`. Double the render height and all of them stay the same
PIXEL size, i.e. HALF the size relative to the frame, so they overlap less.

Measured on a galaxy + a large hole, the SAME scene, 720p vs 1440p: mean
luminance **33.32 vs 13.60** — 2.5x darker at double the height, with thin dust
and a weak, streaky haze. Scaling dust/gas/haze alone only got the ratio from
0.41 to 0.56; the star cores are the other half. With all four scaled:
**19.06 vs 19.12, a ratio of 1.003**.

`uSpriteRefH` (setting `spriteRefHeight`, Quality & Speed -> **Sprite Density**,
default **1080** since 2026-11, at the user's request; it was 720, and the
reference numbers and tuned looks elsewhere in this file were measured at 720)
is the height sizes are calibrated at; everything is multiplied
by `uViewportH / uSpriteRefH`. 0 = off (absolute pixels, the old behaviour).

- **The reference runs BACKWARDS from how it reads.** Scale is height/reference,
  so a LOWER reference draws BIGGER sprites — more overlap, thicker dust, and
  far more fill. At a 720p render: 480p ref = 1.5x sprites and 7.70 s/30 frames;
  4K ref = 0.33x and 4.36 s. That, not the lens, is why a scene can be much
  faster on the "better"-sounding setting. The UI is named by density for this
  reason.
- This is NOT what `uCinePixelScale` does. That compensates SSAA, where the
  buffer grows but the TARGET height does not.
- A project's `spriteRefHeight` should be the height its look was tuned at.

## Fewer particles is NOT a smaller version of the same picture

Decimating a cloud does not scale the image down, it changes what the image IS.
A 58 800 -> 10 000 particle cloud: mean **27.79 -> 41.48**. The picture gets
much BRIGHTER and the dark dust lanes largely vanish, because dust is
multiplicative and 5.9x fewer puffs darken 5.9x less. Sprite Density cannot
compensate — it pushes the wrong way (480p ref 63.5, 360p 78.6, 300p 86.7),
since bigger sprites add more light than they add darkening. **Dust lanes need
MANY SMALL sprites, never a few big ones.** Lensed arcs need the density too:
at 10k they read as separate strokes instead of merging into rings.

`blackhole.json` runs at 10k for speed (~15 ms/frame against ~54 ms at 58.8k),
which is right for geometry and artefact hunting and misleading for anything
about dust or the cloud look — its original 58 800-particle sidecar is still on
disk as `projects/blackhole.data/` if the full look is ever needed. milky_way
(20k) and universe (procedural) are full size.

## The raster black-hole lens is FORWARD: each source is bent by its own position

Per source, not per pixel: `lfPlace` in `src/shaders/lens_forward.glsl` asks each
particle where its light lands. One rule, applied to every star and dust puff:

```
beta = theta - alpha(b) * 0.5 * [ h + (Dl*delta - b^2)/hl ] / Ds
```

`delta` is the source's position along the camera->hole axis measured FROM THE
HOLE, positive behind it. **No plane, no front/back split, no dominant cloud** —
the absence is the point, and it is why a sphere, a disc face-on, two holes and
empty space all behave the same. `delta -> +inf` gives the textbook thin lens;
`delta = 0` gives HALF the bend (which is why a thin lens cannot draw an
accretion disc); `delta -> -inf` gives 0, so foreground matter covers the shadow.

`src/lensForward.cpp` is the C++ MIRROR of the shader — same formulas, so the map
can be PROVEN on the CPU (`LENS_LUT_TEST=1`) instead of debugged through a
framebuffer. **Change both together.** `alpha(b)` is a 1024-tap table built by
integrating the same null geodesic the ray tracer marches, so the raster ring and
the geodesic ring agree by construction.

### The traps that cost real time

- **A LENS MUST NEVER DELETE MATTER.** Reporting slow solver convergence as "no
  image" culled 8.9% of images — particles blinking out around the hole.
- **A footprint smaller than its own source draws a SOLID BLOCK.** If the sprite
  cannot grow to cover the source it is drawing, nothing ever reaches the
  source-disc test, so nothing is discarded and the square fills with a
  slowly-varying sample. The edge fade only softens its border, which is why it
  reads as a BLURRY rectangle and why more fading never removes it. The
  grow-to-cover step iterates for this reason (four rounds of at most 4x).
- **A LOW Stretch is a FALSE ECONOMY.** It reads like a cost dial and is not:
  57 ms/frame at 2.3 against 10 ms at 12 on blackhole.json, ~6x slower for a
  small look change — because a capped footprint discards nothing and every
  fragment it draws survives to be shaded. **Max arc size** is the speed dial;
  Stretch is a look dial that happens to cost.
- **Azimuthal extent is `asin(srcRad/|beta|)`, saturating at pi.** Deriving it
  from the finite-source cap on tangential stretch forces `tangA <= theta`, a
  hard **57 degree** ceiling on every arc's half-sweep in every scene — under by
  up to 3.14x exactly where the arc should be longest, which is why arcs did not
  wrap round the hole.
- **`gl_PointCoord`'s origin is UPPER-LEFT** — its t axis runs DOWN, screen y
  runs UP. Without the flip every arc curves the wrong way, and a round sprite
  and a symmetric ring both hide it completely.
- **`inf * 0 = NaN`, and NaN fails every discard test.** `b` is floored and the
  disc test is written negated so a NaN discards.
- **`delta` needs DOUBLE.** The object's offset from each hole is differenced on
  the CPU; the shader only adds a small per-particle offset.
- **The solver is BISECTION, not Newton** — the Born profile can FOLD in the deep
  near field, which breaks the bracket invariant a Newton safeguard relies on.
- **The shader and `lensForward.cpp` are NOT byte-equivalent, deliberately.** The
  C++ brackets the root at `theta > beta` (exact, since `alpha*g > 0` always,
  and it steps over the fold); the shader does not. Same root either way — the
  shader just searches a wider interval — but do not "sync" them without
  re-checking the image, and do not assume a CPU number transfers exactly.

### The lensed sprite sizes mix two pixel units, so the look depended on ps

In cloudVert's lens block `gl_PointSize` is in BUFFER pixels (it carries the
supersampling scale `ps` = buffer height / view height) while `uViewportH` is
the VIEW height. So the source read `ps` times its size and the drawn footprint
came out `1/ps` as wide, while the fragment still mapped it as full width: the
image inside each sprite is scaled by `1/ps` about its centre. Harmless while
`ps` was always the project's supersampling. Exploration renders at a fixed
height and scales up, so on a 1076 px window at 720p with SSAA 1 it ran at
**ps = 0.67**: every lensed image magnified 1.5x, arcs fat and tangled, while
the editor showed clean nested arcs from the same camera.

`lfTune = uLfTuneScale / ps` restates all three sizes as if `ps` were 1
(`gLfTuneScale`, set in main.cpp), so the lens looks the same at any render size
AND any supersampling. It was first pinned to the project's supersampling, which
kept the editor unchanged but left a 1.5 project (milky_way, universe) with
tangled, doubled arcs at Stretch 7.1 where blackhole (1.0) drew clean nested
ones; `LF_TUNE=1.5` on a 1.0 project reproduces that exactly. `LF_TUNE=<k>` overrides it; at the harness's ps = 1,
`LF_TUNE=0.669 CMP_W=1916 CMP_H=1076` reproduces the old exploration picture
exactly, which is how this was confirmed. Two wrong guesses came first: plain
resolution (the harness is clean at 633, 720 and 1076) and ps ABOVE 1 (barely
visible). It is ps BELOW 1 that wrecks it.

### The map is NOT off centre — measure before believing it is

On a uniform-sphere scene the ring fits a circle to **0.59 px rms**, centred within
**1 px** of the drawn hole (two independent estimators). `lfRotateAway` displaces
every image strictly radially from the hole, so a ring of equal-deflection
sources is concentric by construction and no term could shift it.

An eyeball estimate on a disc scene gave "126 px above the hole"; that was a
structure-tensor fit biased by the disc's own horizontal lanes. Against the
lens's real screen position (`LF_HOLEPOS=1` prints it) the figure was 13 px, and
that is the arch's asymmetry, not a centring error.

**What the raster genuinely lacks** is the higher-order photon windings: it draws
the direct image only, while the geodesic resolves light that orbits the hole
two or more times. Those windings are the concentric rings the ray tracer shows
and the raster does not. A cube map baked from the hole, backward-traced over an
annulus just outside the shadow, is the sketched fix — not yet built.

### Test scenes and known gaps

**milky_way.json carries a universe since 2026-11** (the Universe 2 recipe: 2000
galaxies, 15 000 stars each, seed 82947291), added at the user's request with
nothing of the Milky Way itself changed. The nearest generated galaxy is
3.25 Gly away, so nothing overlaps it. It is also the harness's default project,
so every default `--compare` now loads 2000 galaxies and shows them as faint
dots behind the Milky Way: the raster reference number and load time for
milky_way are different from the ones quoted in this file.

There are **three projects**, and that is deliberate: `blackhole.json` (a hole
inside a galaxy — the lens scene), `milky_way.json` (planets, rings, Saturn in
frame — the raster baseline) and `universe.json` (procedural galaxies — the cost
check). The lens test scenes were deleted in the same cleanup; if a lens question
needs a uniform sphere or two holes again, build the scene rather than assume one
is lying around.

Ground truth for GEOMETRY is `SKIP_RASTER=1 PROJECT=... --compare`
(`/tmp/cmp_geo.png`). Not bent yet: meshes, nebula volumes, the skybox.

### Deleted (2026-09-03) — do not go looking for these

The old BACKWARD lens and everything around it: `lensRaster.glsl`, the cube bake
and apex vantages, the wide back-field pass, the two-pass front/back split, the
foreground dust-warp slabs, and every `uBH*`/`uSizeRef*` uniform on the cloud
path. Also **volumetric dust** (its draw call had no callers — ticking the box
built a 3D texture nothing ever marched), **secondary images**, and
`ensureDarkMatter()`. ~2 300 lines; every reference scene byte-identical after.
Then the lens test PROJECTS (`bh_ref`, `bh_disk`, `bh_out`, `lens_test_*`) and
the formations that only fed them.

**Flux is not the look.** Arc ribbons (drawing each image as the annular sector
it truly is) cut fragment work 508M -> 248M and conserved flux to +3.1%, and were
still rejected on sight: thin exact arcs lost the OVERLAP between fat sprites
that makes dust saturated and the foreground opaque. A test that checks total
light cannot see an overlap change. Same lesson as the rejected `uSampleWeight`.

## Dust under simulation: the labels stay, the PUFF follows its stars

Every dust value is a label a star gets when its identity freezes, and carries
through a simulation. The stars of a patch or a lane do not stay together: the
Milky Way's rotation draws them out threefold in 90 Myr at the Sun and in
18 Myr at 5 kly, and bulge stars (0.7 of the rotation speed, any direction)
leave their patch in about 4 Myr. Puffs are round and a set size, so a lane
ends as a row of balls and the bulge's dust as little circles going round the
middle. It only showed once a halo-held galaxy took a step every frame.

Three cures were built first, and the first two looked right in a still and
wrong in motion:

- **Read the pattern where each star is NOW** (in a frame turning with the
  cloud): inside the pattern's own rotation a star crosses a patch in ~3 s of
  play and its puff turns on and off. Dust appearing and disappearing.
- **Renew the labels in two alternating copies** (the flow-map trick): each
  star's dust swings between two unrelated readings once a period. Same
  complaint, plus new balls. **Anything that renews a pattern on moving stars
  makes dust appear from nowhere.**
- **Let patches fade as they come apart**: nothing pops, and the galaxy is
  nearly bare after 2400 steps. Too much of the look is in the patches.

What ships (`CloudObject::updateLiveDust`, `measureDustPull`; `dLive` in
cloudVert): the labels stay, and each puff's SHAPE follows what happened to
its stars, measured and not assumed. For each star the twelve that stood
around it at the freeze (from within one patch, 2 x the dust scale) are found
once. From where they are now, the one stretch-and-turn that best takes the old
arrangement to the new is fitted (least squares, 3x3, leaned 5% toward
"unchanged" because a thin disc's neighbours say nothing across it), and:

- its longest direction, over the neighbourhood's own size now, is how the
  stars were drawn out. The puff is drawn out the same way (up to `DUST_LONG`,
  2.5) and thinned in depth by what it gained on screen: the sprite grows to
  hold the long axis and the fragment keeps the width (`vDustStr`).
- what the fit leaves over is how SCATTERED they are. A scattered patch's puff
  is drawn wider and fainter (up to `DUST_WIDE`, 1.8, depth over its square),
  and a lane along an arm is let go on such a star.
- the arm-edge lane is also measured again of the stars as they stand
  (`buildFrozenIdentity` on a worker, read between grid cells: `identSmooth`)
  and joined to the carried one by a max.

Nothing in it knows about rotation, which is the point: the first version of
the stretch took its direction and rate from the rotation at the first frame,
and the user asked what happens in a collision or a cloud that does not turn.

- **Two ANCHORS** (attributes 7, 8), measurements a few Myr apart, blended
  with triangle shares and each taken again while its share is zero. They are
  of the same stars a moment apart and nearly equal, so the blend is a drift;
  the same machinery on unrelated values is the swing above.
- Anchor frames are a function of the recorded FRAME (positions come from the
  recording), so scrubbing shows what playing showed.
- A direction is stored against the star's own place (out, round, up about
  the cloud's axis) so it turns with the star between measurements, and given
  the other anchor's sign: a direction has none, and two opposite ones blend
  to nothing.
- An anchor's w is the crowding as `aHashPos.w` packs it, plus 512 x the
  scatter (0..63). The edge must stay a whole number of hundredths there: a
  finer step leaks into the crowding below it.
- **A puff's size goes by its dust AFTER the height falloff.** Sized from the
  value before it, an unstepped galaxy differed in 85 000 px.
- An unstepped cloud, and the frame the identities froze on, are
  byte-identical to before. `DUST_LIVE=0` = the labels alone.
  `DUST_PERIOD=<k>` = how far apart the anchors are.
- **A drawn-out puff is a ROD, and ends where the pattern thins.** As an
  ellipse every one had the same outline, so a lane's edge was a row of equal
  arcs and a thin lane a chain of lens shapes ("the shape is predictable").
  The fragment draws a rod with round ends (the same width all along: a row of
  rods has a straight edge), shrinks it where the shared pattern is thin
  (neighbours read the same pattern, so the edge is the pattern's), and each
  star takes 55% to 100% of the measured length. The rod holds more than the
  ellipse and its depth is cut by that ratio. All gated on `vDustStr.z > 1`.
- Not measured: the frame cost (stretched and spread puffs cover more pixels
  as a run goes on). Not run: a collision.
- The stellar arms themselves still wind up (they are material arms). A
  rotating spiral term in the halo force would stop that; not built.

## A glow lobe covers its star's share of the cloud (uHazeLocal, 2026-12-13)

A glow lobe is a set size on screen. Where the stars are closer together than
that the lobes pile into one smooth light; where they are further apart (the
outer disc, between arms, the rim seen edge on) each stood alone, and the
galaxy read as "a bunch of little dots except where there is more glow". The
first frame had it too; it is not a simulation matter.

- **Every star knows how far apart the stars around it are** (`identSpacing`,
  attribute 9): the radius that holds one star, from the counts
  `buildFrozenIdentity` already makes (the blurred plane grid for a flat
  cloud, the 3D grid for a round one, blended by flatness). A lobe is drawn at
  least `HAZE_LOCAL` of these across (default **7.5**, set by the user by eye;
  0 = off), with the same light over the larger area (`vUnresGain`). No more
  than 8x its own size or a quarter of the view.
- Dense places already exceed that and are untouched, so arms keep their
  contrast: it is the adaptive kernel of a particle code, nothing more.
- **In a flat cloud a lobe grows in the cloud's plane only**: as thick as it
  was, or as the cloud is flat (q), whichever is more. Grown round, the thin
  edge of a disc seen edge on would swell into a halo. The sprite holds the
  width and the fragment squeezes it across the plane (`vDustStr`, which the
  glow pass borrows from the dust pass; z > 1 means squeezed).
- The spacing is of ALL the stars; the glow is drawn from `nHaze` of them, so
  the uniform carries (n / nHaze)^(1/3 to 1/2 by flatness).
- **The lobe falls to zero AT its rim**: `(exp(-1.4 r2) - 0.246597) *
  1.845769`. It used to be cut off at a quarter of its peak, so every lone
  lobe was a disc with an edge. The factor keeps its light at 1.69063 over the
  unit disc, the number `vUnresGain` is worked out from, so the resolved-cut
  transfer is still exact. This is on every cloud, stand-ins included.
- This overrides the note under "Glow seen from among the stars" that the
  separate puffs of the outer arms are the outside view's look: the user asked
  for them gone. That rule (the cloud's MEAN spacing, from inside only) is
  still there and the larger of the two wins.
- A cloud under 2000 stars measures no spacing and is drawn as before.
- Measured on one first-frame still from outside: mean 20.59 off, 20.48 at
  3.5. Not measured: the frame cost, the view from inside.

## A dust puff covers its star's share too (uDustShare, 2026-12-13)

Dust is drawn only at stars, and a puff is one set size (about 0.35 of the
dust scale in radius). Counted from the Milky Way's file, the dust-drawing
stars inside one puff's footprint: 14 inside 5 kly, 5 at 5 to 10, 1.6 at 10 to
20, under 1 past 20. And only some carry dust: every star on an arm's edge,
about one in thirteen elsewhere. So past the middle each puff stood alone: rows
of equal dots ("a contrail"), each too small to show any of the Filaments
pattern, whose cell is 1.25 of the dust scale.

- In the dust pass a puff is at least `DUST_SHARE` (default **1**, 0 = off)
  gaps wide, the gap being to the next star that CARRIES dust: `aSpacing`
  (the glow's attribute 9) over the square root of the carrying share, which
  is 1 on an arm's edge and worked out from Coverage elsewhere. The same dust
  over the larger area (`vDust /= g*g`); `DUST_SHARE_MAX` (6) caps the growth.
- **Join copies fade out where a puff is widened** (g 1.15 to 1.8). That is
  what pays for it: measured with a moving camera, the dust pass 16.1 ->
  16.9 ms.
- At 1 the mid-disc dot rows dissolve into faint soft dust and an arm-edge
  puff barely changes. Above 1 it loses detail (the user's words); they picked
  1 by eye.
- Tried first and taken out: always-on rods along the rotation (long shapes
  spinning in the middle, and slower), and pushing the shared pattern about
  with a slow field plus a regional level (random slabs over the bulge, dust
  12% thinner, and it did nothing for the dots).
- **Patch Size is the wrong test for dotted lanes.** It only decides which
  stars carry dust away from an arm's edge; the arm-edge lane does not go
  through it.
- Stand-ins and clouds under 2000 stars have no spacing and are unchanged.

## Edge Light lights dust as a BODY (uEdgeVol, 2026-12-13)

Edge Light was a line one to three pixels wide where a dust edge faced
brighter light on screen (still there: untick **Lit As A Body**, or
`EDGE_VOL=0`). A lit cloud is bright on the side the light comes from and
shades off into itself, so in the tonemap, all in the picture's plane:

- **Which way the light lies** is the slope of the blurred starlight over a
  wide step (6 texels each way), so the clumps of a region are lit from one
  side. Where no side is brighter, only thin dust glows.
- **The dust in the way** is added up along that direction in the dust map,
  four taps (2, 5, 10, 18 texels x Light Reach), and the light left is
  `exp(-Shadow Depth x that)`, red reaching further than blue. It falls on the
  dust that is at the pixel (`dens`), so thin dust is lit less, not skipped.
- 9 texture taps against the outline's 13. Not timed.
- **The baked surface term (`vRim`, G/R of the dust map) only shades it**
  (0.45 + 0.55 x). Kept as the gate it is for the outline (0.15 + 0.85 x), the
  lit side came out a quarter of the outline's strength and the user saw
  nothing: that term is near zero for most dust.
- Defaults are the user's, set by eye: Edge Light **2.5**, Light Reach
  **0.25**, Shadow Depth **10** (a narrow lit side that dies fast), saved in
  projects (`edgeBody`, `edgeReach`, `edgeShadow`). A project that stores its
  own Edge Light keeps it: at the old 0.45 the lit side is faint.
- **It follows the cloud's size in the view.** Every distance above is in
  pixels, so on a cloud small in the view the lit side was as wide as a lane
  and filled it with orange. Each cloud writes its size into the dust map's
  B channel (`uRimFade` = radius over view height / 0.72, at most 1; the map
  is RGBA16F now), and the tonemap reads B over R: the light is followed that
  much less far, and the whole term fades, `smoothstep(0.25, 1, size)`. Full
  at a radius of 72% of the view height, gone at 18%. Stand-ins write 0, so
  they get none of it. The outline mode is untouched by this.
- **The dust-map pass clipped at the far plane and the cloud's own draw does
  not** (`GL_DEPTH_CLAMP` in `renderCloud`, missing in
  `renderCloudDustDensity`). From past the far distance (about 150 kly here)
  the far side of the galaxy had no density, so the edge light went out along
  a line that swept across it as the camera drew back. The user saw "half a
  galaxy has it, half not" at 152 kly; I first explained it as lane width and
  tightened the fade for it, which was wrong. Clamped now, real clouds only:
  a stand-in past the far plane has never had an edge light.
- Tried and taken out at the user's word: lighting only dust above a set
  darkness ("it shouldn't skip the thin stuff").
- The sliders in that panel show 0 to 1 across their range, not the value:
  the defaults read 0.50, 0.00 and 1.00.

## Accretion disk = a cloud

`templates/formations/accretion_disk_30k.json` (spawn it onto a hole): thin
Keplerian disc scaled to the 4.15e6 Msun hole (3-20 Rs, H/R 1.5%, denser inward,
orbital velocities).
Gargantua's look is what the lens does to a ring of matter around the hole — a
galaxy alone can never produce it, there is no matter at 3-20 Rs to make the
cross.

## What a frame waits for: paced physics, a worker for new galaxies, bakes in turns

The program was one thread on a 12-thread CPU, and that was looked at
(2026-12-13) before anything was moved. What was found: a still frame is bound
by the GPU, not the CPU, and input is polled once a frame on the GL thread, so
a "controls thread" would change nothing. The camera feels bad when ONE FRAME
IS LONG, and frames over 100 ms also slow the camera itself (movement uses a
frame time clamped to 0.1 s). So the work is taking long blocks out of frames.

`PERF_HITCH=<ms>` prints every single block over that long with its frame
number (`[hitch] frame N  name  X ms`); the `job: ...` rows are the one-off CPU
jobs. `CAM_FLY=x,y,z[,frames]` moves the harness camera that many AU a frame
from frame 30. Both need the live-frame setup under "PERF=1".

**Physics is paced** (`CloudObject::PaceSim`, called in main.cpp before
anything reads `framesThisTick`). A step of a simulating cloud is a compute
pass the frame waits for: 42 ms for 20 000 particles here, 151 ms for 60 000,
and Play asked for six a frame, so the Milky Way played at ONE frame a second.
The simulation now gets `SIM_BUDGET` ms of each frame (default 16, 0 = off):

- Steps that fit are taken as many as fit. One that does not fit is run a part
  of the cloud at a time, one part a frame, against the tree built when it
  began (`uBase` in barnesHutForce.glsl). Each particle reads the tree and its
  own state only, so the step is the same step: 7 steps run whole and in 7
  parts each give the same position sums to 17 digits (`DYN_SUM=1` prints
  them, `SIM_SLICES=<k>` forces k parts).
- Everything else takes the step on the frame its LAST part runs
  (`framesThisTick` is 0 on the others), so bodies and clouds stay on the same
  recorded frame, and a step given up part way (pause, a change of time step)
  loses nothing: the particles are sent to the GPU again as they were.
- A step in parts feels the big bodies where they were when it BEGAN; a whole
  one feels them after their own step. One step's difference, at the level of
  the integrator's own error.
- The price is wall time: the 60 000-star galaxy went from 1 to 16 frames a
  second and from about 5 steps a second to 1.3. Playing is slower, the view
  is usable.
- Not in a recording or a `--compare` capture (a frame of video is a set
  number of steps); `SIM_BUDGET=<ms>` in the environment turns it on there.
- Clouds in more than one sim frame (far apart) are not run in parts, only
  held to one step a frame.

**A galaxy held by its halo takes no tree walk** (`needsTree` in
`SimulateSharedForward`). Pacing kept the view smooth and left the stars
moving in jumps, a step every ten frames, because the step itself was the
problem: the star-on-star tree walk was 147 of the 151 ms, for a force that
is nothing. The Milky Way's stars together pull 4e-7 as hard as its halo
does (`G M / (R v_c(R)^2)` at the rms radius). A sim frame whose clouds are
all under 1e-4 by that measure builds no tree and dispatches with a node
count of 0; big bodies and halos are as before. It is what the CPU path
always did. A cloud with no halo, or one whose own mass counts (a virialized
formation, the 5k spiral), keeps the tree. `SIM_TREE=1` = always walk it.

- 60 000 stars: 151 ms a step to about 5, so the editor at the slowest
  Playback takes a step EVERY frame again (19 frames a second, 389 steps in
  the time the paced tree walk took 23).
- After 20 steps the position sums differ from the tree walk's in the ninth
  digit. Frames already recorded are not touched.
- A step every frame also records every frame: 60 000 stars are about 1.4 MB
  a step, so a minute of play is over a gigabyte in `/tmp` (FrameStore spills
  to a file there once past its RAM share).
- One wrong number froze the pacing: a frame that only replayed recorded
  steps timed "0 steps" and stored a cost of infinity, after which every step
  ran whole. Any timing that divides by work done must check there was some.

**A galaxy's stars are made on a worker thread** (`CloudObject::
GalaxyPrepReady`, `prepareGalaxy`). Making one real was 12 to 36 ms of
generating stars plus 25 ms of star identities on its first draw. Both depend
on the recipe and the count only, so they are done ahead with `std::async`
(four kept at most) and the galaxy stays a stand-in for the two or three
frames that takes. `RenderedObject::PrepareIdentity` runs the ordinary member
functions on a scratch object that never touches GL; the first draw takes the
result if its measured size and axis are the ones the scratch got
(`IDENT_PREP=3` works both out and prints how many values differ: 0).

- Off in `--compare` and in recordings (which frame a galaxy turns real on
  must not depend on timing); `GALAXY_PREP=1` forces it on, `PREP_DEBUG=1`
  says what was made where. Ticking Simulate does not wait: it makes the
  galaxy at once, as before.
- `PerfCpu` records on the main thread only.
- Anything else moved to a worker must follow the same shape: a pure function
  of copied inputs, the result handed over on the main thread, GL never
  touched off it.

**One-off bakes take turns while the camera moves** (`Renderer::
NoteCameraMotion`, `OneOffTurn`): a planet surface bake (20 to 65 ms) and
galaxy picture bakes (20 to 150 ms, two a frame) could land in one frame.
While the camera moves, turns or zooms, surfaces bake on even frames and one
picture on odd ones. Still, nothing changes. `BAKE_TURNS=0` = off.

Measured on one flight out of the Milky Way (same path, old way against new):
17 galaxies made real cost 685 ms on the main thread, the worst frame's one-off
work was 127 ms and 10 frames had over 40 ms of it; now 0 ms, 35 ms and none.
The average frame did not change (about 78 ms): a moving frame is bound by the
far field being rebuilt every frame, which none of this touches.

Not done: texture decode and formation parsing at load (0.6 s and 0.17 s of a
1.25 s load), the 3.3 s first frame (first-time GPU setup of 2040 galaxies,
not a threading matter), mesh BVH (6 to 8 ms each), the per-galaxy maths of a
moving frame across cores.

**Seen and not explained:** `UNIVERSE_TEST=200 UNIVERSE_STARS=20000
UNIVERSE_CAM_DIST=1e10` on milky_way.json gave two pictures across runs of
one binary, differing in a 120 x 31 px patch at the top edge, with these
switches on or off alike. The default milky_way capture is identical run to
run.

## Smooth camera: what a MOVING frame is made of (2026-12-14)

The brief was 60 stable frames a second with the camera moving, the same
pictures and the same physics. Measured full screen (1920x1080, Renoir iGPU,
exploration), before and after:

| view | before | after |
|---|---|---|
| Milky Way saved view, camera still | 119 ms (8.4 fps) | 16.7 ms (60) |
| black hole saved view, camera still | 543 ms (1.8 fps) | 17.4 ms (57) |
| Milky Way, fly out and turn | 21 to 35 ms, worst 30 to 175 | 16.67 ms, 2 frames late in 1900 |
| black hole, fly and turn | 515 ms | 16.67 ms, 3 to 4 frames late in 1670 |
| Universe 2, flying inside a galaxy with clusters and a ringed hole | 216 ms | 23 ms (16.7 once out of it) |
| galaxies.json, five simulating 20 000 star clouds all in view | 100 ms | 28 ms |

The last two are what is left: **a view with several real clouds at once.**
Drawing the soft layers in turns, and the sky picture, are for ONE cloud (the
first to ask, the one the camera is in). Every other cloud on the small path
pays its own four full-screen steps (clear, pyramid, two lay-overs: 1.5 ms a
cloud) and its star points at full size. Putting all clouds' soft layers in
one picture would change what overlapping clouds look like (a cloud's light
over its dust is darkened by the dust of clouds drawn after it), which is the
colliding-galaxies case, so it was not done.

A galaxy's soft layers (glow, gas, dust) are nearly every pixel of a frame.
None of the changes below draws a different picture when the camera is still:
the `--compare` stills are within 1 level (milky_way) and 9 levels at one
pixel (blackhole) of the pictures before.

**While the camera moves** (`Renderer::NoteCameraMotion`):

- **Turns first, size last.** The layers are drawn **in turns**
  (renderedObject.cpp, "Soft layers in turns"): each frame draws one share of
  the sprites and keeps the picture, the other shares are the last frames'
  pictures laid where they belong in this frame's view. Up to 4 turns are
  taken before anything is drawn smaller (`SOFT_TURNS`, 1 = never;
  `SOFT_TURNS_FORCE`); then the size, a share of full, down to Quality &
  Speed -> **Motion Detail** (`softMotionMin`, 0.45, saved in projects; 1 =
  always full size); then turns 5 and 6. Past four turns, laying the kept
  pictures costs what the sprites save (three full-screen steps, each reading
  every kept picture). The moment the camera is still everything is full size
  again. `SOFT_MOTION=0` = off, `SOFT_MIN`, `SOFT_TARGET_MS`, `SOFT_DBG=1`
  prints every change. Star points are never in turns. A change in the number
  of turns puts the old turns together as the new run's first picture
  (`TURN_REGROUP`); each share has its own index list, dealt at random
  (`TURN_INDEX`: the black hole scene's particles repeat every five, and every
  fifth in one share made one frame in five 4 ms longer).
- **Why that order, measured (2026-12-14).** Twelve consecutive frames of a
  flight, each against the same frame with every sprite drawn every frame at
  full size (the one gain that best fits the frame is taken out, then the
  pixels whose difference swings over 4 levels across the twelve are counted).
  Full size in 2 turns, dust included: 0 px. 3 turns: 1 to 6. 6 turns: 17 to
  165. Dust drawn fresh at 0.66 of the size: 2 800 to 4 400. At 0.56: 6 100.
  The user saw no jitter with everything drawn live at full size, and jitter
  in every build that drew smaller. A build that kept dust out of the turns
  and paid for it in size (0.3 to 0.6 of full) was worse, and the user said
  "still the same". **The measure counts any size but full as different**
  (0.85 gives 2 800): the full-size picture has its own grid, shared by
  anything else at that size, so it says how far from the full-size picture a
  frame is, not how much it shimmers in itself.
- **The size is held steady.** It used to climb until a frame was long, fall
  a fifth and climb again, about once a second, and every change of size
  shows: the whole picture's brightness goes with the size (below), so the
  screen flickered. Now (`ceilS`, `holdLen` in `NoteCameraMotion`): one long
  frame alone changes nothing (two reads in a row do); a step up that is
  followed by a long frame within 50 frames is taken back, and not tried
  again for twice as long as the last time (45 frames, to 1200); a step that
  holds is followed by the next after 12. No fall is more than a quarter at
  once. A turn is given back by trying (at full size, every 90 frames) and
  taken again if it was too much.
- **The picture's brightness depends on the size of the GLOW picture**, and
  this is not fixed. Stills at a fixed exposure: the glow and gas picture at
  a third of its size makes the brightest 1% of the frame 9.4% brighter (6.2%
  with the bulge drawn straight, `BULGE_PYR=0`); the dust picture at a third
  changes 0.3%. Auto exposure meters the brightest region, so a moving frame
  at a third of the size came out 5% darker overall. Not the cause: lobes
  under a pixel wide (dimming them by the area changed nothing).
- **The GPU's times cannot show room to spare.** radeonsi slows the GPU's
  clock (`pp_dpm_sclk`, 200 to 1800 MHz) until it is busy most of the time,
  so a frame reads 13 to 14.3 ms at a third of the load as at all of it, and
  a frame can come out LONG with the clock part way up. Acting on those long
  frames by drawing smaller made the GPU slower still, and the size sank to
  its floor and stayed. `GpuClock` (renderer.cpp) reads the clock on a thread
  of its own while the camera moves (a read is a third of a millisecond); a
  long frame counts only with the clock over 0.9 of its highest.
  `GPU_CLOCK=0` = not read; where the file is missing everything goes by the
  times alone.
- Tried and taken out the same day, each measured as no help: a least width
  for dust puffs in the small picture, a wider lobe in the glow pyramid while
  moving, softening the step of a lane's edge by the pixel it crosses,
  enlarging the small dust picture by blending depth and not darkness, and a
  dust picture kept larger than the glow's (the glow at 0.3 is what darkened
  the frame 12 to 15%, see above).
- After a stop the moving picture is kept until the sky picture's tiles take
  over (`SOFT_HOLD`).
- **A kept share is shifted for how far the camera has moved since it was
  drawn** (`TURN_SHIFT=0` = turned only). Turned only, every share stood
  still for as many frames as there are turns and then jumped: dust slid
  against the star points while flying and snapped back on stopping (the
  user's report). There is no depth in a kept picture, so the shift is as if
  all of the cloud's glow sat at ONE distance and all of its dust at another
  (`q = M * dir + Rk * (camNow - camThen) / D` in the lay shader). The two
  distances are worked out each frame from up to 4096 of the cloud's
  particles in view: the mean of 1/d for glow (lobes are a set size on
  screen), the same weighted by 1/d^2 for dust (a puff is as large as it is
  near). `TURN_DEPTH_L` / `TURN_DEPTH_D` scale them. Measured on a fast
  sideways pan from inside the Milky Way's reach, against the layers drawn
  whole every frame: the shift halves the difference, and the distance is
  about the best one (half of it was as bad as no shift).
- **Dust can be kept out of the turns** (`TURN_DUST=0`; `gSoftDustFresh`,
  `lowIsDust` in renderCloud): every puff drawn every frame, only glow and
  gas spread over the turns. It was the default for a day and is off again:
  it costs the dust's whole fill every frame, which the size then pays for,
  and the smaller size shows far more than a kept share does (see the
  measurements above). With it on, the lay shader takes dust from this
  frame's picture only (`uDustAll`), the controller is told the dust's part
  of the cost (`gSoftDustMs`), and with every turn in use the share may go
  under Motion Detail (to two thirds of it, no less than 0.3).
- Putting a run together again, the newest picture is the last frame's and is
  moved like the older ones (`uShift0`).
- **Tried and taken out: holding the turns to how fast things slide**
  (`TURN_ERR`), with the share cut to pay for the turns given up. Every
  change of turns began a run and changed the layers' size, the limit moved
  with the mouse, and the user saw the whole screen flicker.
- **On battery the GPU is slower and the controller keeps more turns**: the
  user's first reports of jitter were unplugged. Ask before timing.
- **Film grain hides everything when comparing frames in time.** The setting
  is `"ppGrain"` in the project; set it to 0 in a copy.
- **The distance is measured by PART OF THE VIEW** (`TURN_MAP=0` = the one
  distance). `turnDepths` bins up to 16 384 of the cloud's particles into a
  32 x 18 grid over the view (mean 1/d per cell, for glow and for dust,
  smoothed, leaning on the one distance where a cell has few), and the lay
  shader reads it (`uNear`, unit 34) to scale each kept share's shift. The
  near and far sides of a disc, and the top and bottom of the sky from inside
  one, then move at their own speeds. Same fast pan, six turns forced, against
  everything drawn whole: pixels over 8 levels apart 240 000 with no shift,
  53 000 with one distance, 8 000 with the map (5 000 is what drawing the
  layers smaller costs on its own). Nothing on the GPU but one 32 x 18
  texture.
- What the dust costs is in SMALL puffs: 82% of its pixels are in puffs under
  64 px wide, so a pyramid by size (as the glow has) would save little.
- `CAM_FLY_VIEW=1` makes `CAM_FLY`'s x,y,z the view's right, up and forward.
- The simulation gets a smaller share of a moving frame (`SIM_BUDGET_MOVE`,
  5 ms).

**The glow is drawn into a pyramid** (`GLOW_PYR`, renderedObject.cpp): a lobe
goes into the copy of the picture where it is about four pixels wide, so every
lobe costs the same few dozen pixels whatever its size on screen. One texture,
one draw. The bulge glow over the dust goes the same way (`BULGE_PYR`).

**By a black hole**: long bent images are drawn as strips along their arcs
instead of as squares nine tenths of which were thrown away (`ARC_STRIPS`,
`ARC_MIN`; cloudVert `uArcStage`). Same pixels. A lens only counts for the
clouds it bends (`LENS_SKIP`): in a universe with oversized holes one is
nearly always in view somewhere, and it used to switch cards and culling off
for every cloud. A cloud a hole bends keeps the sky picture's VIEW tile only
(`SKY_LENS`): a grid tile looking another way came out 16% brighter there,
because a bent image is dropped whole when its middle leaves the frame.

**Things no longer done every frame, or done less**: clouds with no part in
view are not drawn (`CLOUD_CULL`); nor spheres (`MESH_CULL`); far dots are two
draws for all of them (`IMPOSTOR_BATCH`, impostorBatchVert/Frag); Deep Sky is
kept in a texture while the facing holds (`SKY_KEEP`); the dust map follows the
soft layers' size (`DENS_MOTION`); the frame's light is added up once for the
tonemap (`TM_COMBINE`) and its lens and edge-light part is worked out at the
scene's size when the view is larger (`TM_SPLIT`); the spike pass's scratch
pictures are half size (`SPIKE_FMT`); targets read back every frame are
cleared by writing (`CLEAR_PLAIN`; a whole-target clear costs radeonsi a pass
over the texture before it is first read); what is laid over the dust goes on
in one step (`LAYER_MERGE`). Each `X=0` gives the old way for an A/B.

**Galaxy cards** (see "Galaxy cards"):

- **A card's cost is its glow's overdraw**: a 72x72 card rasterises 23 million
  glow pixels (60 000 stars x 4 draws of lobes about 19 px wide), 6 to 40 ms.
  Model: millions = min(0.085 x rpx^2, 38).
- A REDRAW is made in steps (`GalaxyCardBake`): the glow a stretch of its
  sprites a frame (`CARD_PART=<millions>`, 5), then the dust, then the second
  picture, drawn from where the camera was when it began, with the old card up
  meanwhile. Same additions in the same order: the picture is identical (max
  difference 0). With the camera still too (`CARD_STILL=<millions a frame>`,
  6; 0 = whole): the twenty cards a flight leaves out of date used to be half
  a second of 20 to 45 ms frames just as the camera stopped.
- A FIRST card is made in steps when its galaxy is not on screen yet. Cards
  are kept for a cone 60 degrees round the view axis, so a galaxy turning into
  view is met well before it shows. On screen, a first card is still one frame.
- With the camera still, cards of galaxies outside that cone are made too
  (`CARD_AHEAD`, off in `--compare` and recordings: it changes what the
  warm-up frames leave behind). **A card made out of view must not be drawn**:
  `DrawGalaxyCard` fails behind the camera, and treating that as a bad card
  rebaked it every frame.
- Cards are kept by memory (`CARD_MEM=<MB>`, 64), not by age. Dropped after
  600 unused frames, a slow look round rebaked every one.
- **The pyramid path makes a card a different brightness** (tried for the
  bake: the whole frame came out 29% darker through the exposure). Cards are
  about 16 to 19% brighter than the same galaxies drawn live, before this work
  and after it; left alone.
- `CARD_DBG=1` prints each bake; `CARD_EPOCH_AT=<frame>` and
  `CARD_STEPS_STILL=1` are for comparing the two ways.
- **Clusters inside a galaxy have cards too** (`CLUSTER_CARDS=0` = off;
  `cardSplit` on the object, `split` on the card). A cluster is a few thousand
  wide glow lobes on a patch a hundred pixels across: six in view cost 25
  million glow pixels, more than the galaxy they are in. Two things differ
  from a galaxy's card, and both were found by comparing pictures:
  - **Three pictures, laid on in the two phases**: the glow and gas in the
    light phase; the dust (a multiply) and the light drawn over the dust in
    the dust loop (`DrawCloudDust`), where the cluster's own would go. A
    cluster sits INSIDE its galaxy, and a dark dust cluster laid on in the
    light phase, as a galaxy's card is, would darken nothing drawn after it.
  - **Its star points are not in the card.** They are drawn live in both
    phases (`gCloudPointsOnly`; the bake leaves them out, `gCloudSoftOnly`;
    `GalaxyCardState` returns 3). With the points in the picture the cluster
    came out a quarter dimmer: a point a pixel or two wide loses its peak
    when the card is laid on between pixels, and bloom and spikes go by the
    peak. With them live the saved Universe 2 view differs from the live
    draw by 6 levels at most.
  A cluster that moves (its host playing), is simulated, has keyframes, is
  nearer than 4 of its own reaches or over 160 px in radius draws live.
- **A cloud a lens only MOVES can have a card** (`Renderer::LensWeak`,
  `WEAK_LENS=<px>`, default 2, 0 = off). Well off to one side of a hole every
  part of a cloud goes the same few pixels the same way. The card is drawn
  without the lens and laid where the lens puts the cloud's middle
  (`LensPlacePoint`, the C++ side of `lfPlace`). The test is the middle and
  six points on the rim moved alike to within the tolerance. Before this a
  galaxy with an oversized central hole had every one of its clusters drawn
  live for being moved 3 to 9 pixels. The ring round the hole itself fails
  the test (its middle is the hole) and stays live: 3.6 ms of direct glow.

**Off the main thread, or out of the frame**: a new galaxy's star copy and its
rim bake are made by the worker that makes its stars (`RimTargets`,
`LoadCloudPrepared`): the frame a galaxy turns real went from 6.5-9.3 ms in the
cloud loop to about 3. Bodies never drawn yet and out of view get their first
draw three a frame, one while moving (`DrawPhysicsObject`): a solar system
that had only ever been dots was a hundred first draws in two frames when it
turned out of view. A small body's BVH is built when the raytracer first asks.

### Traps this cost time on

- **A buffer over ~256 KB given a new store every frame (`glBufferData`) is now
  and then an 11 ms wait in the driver.** The far field's records (2008 x 128
  bytes) did it about once a flight. They go to four buffers in turn, written
  in place (`FAR_RING`).
- **CPU work before a frame's draws delays the GPU by as much.** A frame is not
  max(cpu, gpu): 9 ms of promotion before the cloud draws made a 12 ms GPU
  frame late.
- **The GPU's clock follows its load** (`/sys/class/drm/card1/device/pp_dpm_sclk`:
  200 to 1800 MHz, `auto`). The measured GPU time of a frame therefore sits
  near 13.2 ms over a wide range of real work, and a change in load (a stop, a
  share going up) can cost one late frame while the clock catches up. What is
  left of the late frames is mostly this, and it is not the program's to fix:
  `echo high | sudo tee /sys/class/drm/card1/device/power_dpm_force_performance_level`
  pins the clock (not tried here: it needs root).
- **Measure missed refreshes with vsync ON** (`vblank_mode=1` and
  `FPS_SPIKES=1`, frames over 20.8 and over 25 ms). With vsync off the pacing
  itself is an artefact. Frames of 20.1 to 20.7 ms next to one of 13 are swap
  timing, not a missed frame.
- **`STALL_DBG=<ms>`** prints, for a frame with a long gap, the wall time
  between the frame's marks and the timed blocks inside them, with nothing
  waited for. A wait shows at the first place the frame touches the GPU's
  results ("post: exposure meter"): that is where a late GPU is seen, not what
  made it late.
- The still references are X11 captures. The same harness under Wayland gives
  another window size and 196 px over 8 levels from that alone.
- A live capture has film grain by frame number: compare the SAME frame.
- Harness for live frames: `EXPLORE_MODE=1 COMPARE_FRAMES=100000` under a
  `timeout`, `GALAXY_PREP=1 WIN_FULL=1` (full screen; `WIN_W`/`WIN_H`,
  `WIN_FIXED`), `CAM_FLY=x,y,z[,frames]`, `CAM_TURN=yaw,pitch[,frames]`,
  `CAM_TURN_STOP=<frame>`, `CAM_START=<frame>`, `LIVE_SHOT=<frame>[,...]` with
  `LIVE_SHOT_OUT=<prefix>` (the window as shown), `FPS_LOG=1`.

### Tried and dropped

- Cards baked through the small-target and pyramid path (the brightness above).
- Grid tiles of the sky picture for a cloud a hole bends (16% brighter).
- The small-target path for clouds under 10% of the view (a `LOW_SHARE`
  switch, removed): the glow got cheap, each cloud's four full-screen steps
  cost as much as was saved, and at 0.5% the saved Universe 2 view came out
  11% darker.
- A measured tile cost to pace the sky tiles by (never read; removed).

## Kept dust is moved as SHEETS of the disc, not by a guessed distance (2026-12-14)

Not yet confirmed by the user's eye when written. What was reported: small dust
jitters while the camera moves, worst coming down over a galaxy while looking
along it at the far arms, and a galaxy looks different moving and still.

**The cause.** A kept share (see "Smooth camera") is a flat picture, and laying
it into a later frame's view moves each pixel by one over the distance of what
is in it. That distance came from the cloud's STARS (`turnDepths`: a mean by
part of the view, smoothed, near stars counting for more), bulge included, and
the dust is not where the stars are. Worked out from the Milky Way's star file
with no rendering (looking along the disc from 5 to 20 kly up): 19 to 50% too
near in the far arms. So kept dust there was moved too far every frame and put
back when its turn came: the jitter, and a lane drawn as four copies a little
out of place, which is the moving picture looking unlike the still one.

- **A test that only TURNS the camera cannot show any of this.** Turning needs
  no distance. Every earlier jitter test turned, or flew out along the view.
  The case that shows it is a straight descent with the angle held
  (`CAM_FLY=0,-3000000,0`, world axes).
- **No better guess removes it.** A slope fitted across the view with local
  corrections (`TURN_FIT`, kept: it is what glow and round clouds use) halves
  it. The best any one distance per pixel can do from the stars is still 17 to
  65% off low over the disc.
- **Drawing the dust whole every frame is exact and cannot be paid for**: a
  whole dust draw is four times a share, about 12.9 ms against 2.9 (+0.9 to
  join the shares) in a low grazing view at 1280x720. Dust is pixels: 13 puffs
  deep there, 1.8 ms a million. A free fragment shader would only halve it
  (plain glow sprites cost 0.9 ms a million).

**What ships** (`sheetSetup`, `th.sh*`, `uPl` in the lay shader;
`TURN_SHEETS=0` = off). A flat cloud's dust lies in its plane, in a layer
1.9 dust scale heights either side (past that cloudVert gives none). The shares
are dealt by HEIGHT in that layer, so each kept picture is one thin sheet, and
what a pixel of it shows is where the line of sight meets that sheet's plane:
`1/d = (normal . line) / offset`, exact, nothing measured. Lines that miss the
plane, or meet it past the cloud, take the cloud's far side.

- Stars outside the layer are dealt by a hash of their index, so every share
  still has its part of glow and gas. Glow is moved as before (the fitted map).
- The lists are per cloud now (`ShareList::owner`, `gen`), built from
  `th.shOf`; sky tile shares stay random.
- Each sheet's height is the mean of its puffs as they stand, every frame, so
  a stepped cloud takes its sheets with it. Past 1.5x its dealt thickness the
  sheets are dealt again when the next run begins; past 3x they are not used.
- Only for `dustScaleH > 0`, `dustAxisQ < 0.6`, 2000 stars or more. A round
  cloud has no plane and keeps the map.
- Worked out offline at 3M AU a frame, four turns, how far a puff is from its
  true place at its oldest: camera 8 kly or more above the disc, median 0.08 px
  and 90th 0.19; 4 kly, 0.20 and 0.48; 2 kly, 0.45 and 1.2. **Low over the
  layer it is not solved**: the camera is nearly in the sheets. What would
  solve it is drawing fresh, each frame, only the puffs whose own error is over
  a set part of a pixel (a puff knows its true distance and its sheet's).
- `TURN_DBG=1` prints, from the particles themselves, how far off the sheets'
  distances are against the map's (descent, frame 60: 1.0% against 5.0%).

**Also in this change (stop, stay still, move again):**

- A run's first picture is shown ALONE until every share has been drawn
  (`uSolo`). Mixed with the shares drawn so far it counted those shares'
  sprites twice: grainy glow and blotchy dust for the first turns of every run.
- A run begun from sky tiles stamps its first picture with where the tiles
  were made (`gSkySeedCam`), not where the camera is now.
- **The glow's brightness no longer goes with the size of its picture**
  (`uCoreFloor`): the star point's one-pixel floor in the unresolved gain was a
  pixel of whatever picture was being drawn. At a third of the size the
  brightest 1% was 9.4% up; now within 0.3%. This replaces the "not fixed" note
  under "Smooth camera".
- **Shares and sky tiles are about 2% brighter than a whole draw**, from the
  16-bit float pictures: a faint sprite added to a bright pixel is rounded
  away, and less is lost the fewer sprites a picture holds. `SOFT32=1` (32-bit
  light pictures) removes it and costs a fifth of the soft layers' time; not on.
- Auto exposure eases a change under a quarter stop slowly (aeSmoothFrag: the
  step shrinks as the square of what is left), where anything under 0.13 stops
  used to land in one frame. A look change; the user has been told.
- `CAM_PAUSE=a,b` holds the harness camera still between two frames.
- A harness window the compositor does not show gets about a frame a second
  with `vblank_mode=1`; use `vblank_mode=0` for text-only runs.
- The default milky_way still changed on 2026-12-14 at about 14:20 for a reason
  outside the code (the committed build gives the new one too). Stills from
  before that cannot be compared with later ones.

## Moving Picture set by hand (2026-12-14, on trial)

The sheets above did not stop the jitter to the user's eye ("still jitters").
Quality & Speed -> **Moving Picture** now has "Set by hand" (`softManual`, on by
default, saved in projects with the six values below). On, `NoteCameraMotion`'s
own choice of size and turns is overridden whenever the camera moves, and
nothing changes by itself:

- **Fresh Dust** (`softDustFresh` -> `gSoftDustFresh`): every puff drawn every
  frame at its own place; only glow and gas are spread over the turns. A run is
  of one kind (`th.fresh`), so ticking it starts a new one.
- **Dust Size** / **Glow Size** (`softDustSize`, `softGlowSize`): the two
  pictures have their own shares now (`gSoftScale` for dust, `gSoftScaleL` for
  glow and gas).
- **Smallest Puff** / **Lane Edge** (`softPuffMin`, `softEdgeMin` -> `uSoftAA`):
  in the moving dust picture no puff is narrower than so many of its pixels
  (wider by g, thinner by g squared; a rod is thickened before it is
  lengthened) and the step across a lane's edge is at least so wide. Only in
  this mode and only while moving; a still picture is untouched.
- **Glow Turns** (`softGlowTurns`).
- With fresh dust the lay shader reads this frame's dust from its own sampler
  (`uDF`), so a run's first picture can be shown alone (`uSolo`) in this mode
  too.

Written with no test run at the user's instruction: built only. The defaults
(0.6, 0.6, 4 turns, 3 px, 0.75 px) are guesses for the user to tune.

**Later the same day.** The user: "glow still moves", and asked for the clouds
drawn as before the speed work, only smaller. So the defaults of the hand-set
mode are now that: Glow Turns **1** (nothing is kept from earlier frames, so
nothing can sit out of place), Fresh Dust on, Dust Size and Glow Size **0.7**,
Smallest Puff and Lane Edge **0**, and **Same When Still** (`softAlways`, on):
the same sizes with the camera still and no sky picture (`SkyBeforeLight`
returns early), so there is one picture, moving or not. A project saved between
the two builds holds the first build's values (4 turns, 0.6, 3 px, 0.75 px).

## Recorded frames: the head already on disk is handed back (frameStore.h)

The program was killed for memory twice (anon 3.1 and 3.4 GB) with the
simulation playing. `FrameStore` wrote frames past its 1 GB budget to disk but
kept them in the buffer as a dead head until the head was as large as the live
part, so a store held 2 GB, and 3 for a moment whenever the vector grew (the
copy took the dead head along). Slow to reach at a step a second; since a
halo-held galaxy takes a step every frame (84 MB a second for 60 000 stars) it
is half a minute. Measured before the fix: +46 MB a second without limit; a
moving camera with the simulation paused sits flat at 690 MB.

- The head's pages are given back with `madvise(MADV_DONTNEED)` as soon as they
  are on disk (`releaseHead`, page-rounded inward, tracked per buffer address).
- The buffer is compacted before it would have to grow, so growing never
  copies the head.
- Not run after the fix (the user had asked for no runs): built only.

## A share drawn again FADES in (gSoftFade, 2026-12-14)

Confirmed by the user's eye ("the suggested settings actually work really
well") and made the default at their word. It was built and proofread, never
run by me; no timing or picture of it has been measured.

A kept share is laid a little out of place (the distance it is moved by is a
guess), more so the older it is, and when its turn came the new picture
replaced it at once: every share jumped back to its place once every `n`
frames. That saw-tooth is the trembling of glow and dust while the camera
moves. No better guess removes it (see the sheets above); the fade removes the
JUMP instead. Each share keeps the picture before its latest (slots
`kTurnMax + 1 + k`, the textures swapped when the share is drawn again, so
nothing is copied), and the lay shader mixes the two: the new one at
(age + 1) / n, the old at the rest; light as it is, dust by its depth
(`pow`). Worked out for any n: every share then shows at a steady n - 1 frames
of age, where it swung between 0 and n - 1. A steady error is a small steady
offset while moving, and nothing snaps.

- A run's first picture is still shown alone until every share has been drawn,
  then all the shares come in together over the next n frames. It holds every
  share and cannot be split among them: mixed with some shares more than
  others it double-counts their sprites (the grain `uSolo` was added to end).
- The weights always sum to one share per share (`uW.y`), so brightness and
  dust depth are those of the un-faded lay.
- The lay reads up to 2n - 1 pictures a pixel where it read n; the shader's
  arrays are 14 and it uses 30 samplers (radeonsi allows 32 a stage). Dust
  pictures moved to units 36 and up.
- Fade Turns tick box (Moving Picture), `softFade` in projects, `TURN_FADE=0`.
- The hand-set defaults are now the kept method with the fade: Fresh Dust
  off, Glow Turns 4, Dust Size 0.85, Glow Size 0.7, Smallest Puff 3 px, Lane
  Edge 0.75 px, Same When Still on. The **Suggested** button puts them back
  (its values are written out in renderer.cpp: keep them in step with
  renderer.h and `SceneSettings`).

## A galaxy keeps its close look as it gets small (LightHold, 2026-12-14)

Asked for by the user: "preferably it would remain looking how it looks in
the first image with distance, this would apply to LODs". Not yet confirmed
by their eye when written.

**What was wrong.** A glow lobe is a set size on screen with a set light, and
every rule that resizes one gives the light back by the area it changed. So a
galaxy's whole glow stayed the same while the galaxy covered fewer pixels:
nine times the light to the pixel at three times the distance. Dust puffs
shrink with the galaxy and star points fade, so only the glow piled up. Seen
from 3 diameters off the Milky Way was a flat blue-white sheet, from 8 a
white blob. The far-field dim only starts at about a hundred pixels across.
Nearby Galaxies (-2 stops) was an earlier, fixed-size patch on the same thing.

**What ships** (`LightHold` in renderedObject.cpp, `uHold` in cloudVert,
`gLightHold`): past the size the look is tuned at, a cloud's light goes as
the area it covers, so it is the same picture, smaller.

- **Starts AT the cloud's edge and is 1 there** (a galaxy's radius, else the
  furthest particle): `near = edge / (distance x zoom)`, the zoom counting
  only when narrower than the ordinary view (a telescope, as for star
  points). Inside the edge nothing changes. The first version started from a
  share of the view reached well inside the cloud and was SWITCHED ON at the
  edge: on the way out the glow halved in one frame (the user: "a big switch
  at some point"), and what it then held was a thinner look than the one
  just inside, which the user found less like the close view. Any rule like
  this must be 1 exactly where it begins.
- `cloudRmsRadius` is TWICE the rms radius. It is not used here any more.
- A gas sprite at its smallest size kept its light and the pink piled up on
  a held galaxy as the glow used to; it carries less there now (cloudVert).
- Real particles: a glow lobe is drawn at that share of its size, with the
  light to the pixel it had (so arms stay sharp and it costs less, not more);
  under 1.5 px it carries less instead. Star points, the real stars among
  them, carry the share squared. Gas and dust are sized by perspective and
  were already right.
- A galaxy's stand-in (chunk draw and far batch): its light is scaled by the
  same share squared, from the same function, so stand-in and real meet.
  Cards are baked from the real path and so follow it; a card that is out of
  date is now right in brightness as well as size.
- **It lets go again** between a bounding radius of 32 px (a generated
  galaxy; sqrt(count / 16) for another cloud) and 4 px: smaller than that a
  galaxy is a dot of the deep field, whose brightness is the far field's own
  (Distant Galaxies, Distance) and is as it was. So through that range a
  receding galaxy gets brighter to the pixel again. Not looked at.
- Where it holds, **Nearby Galaxies does nothing** (its factor is raised to
  1 - how fully it holds).
- Not a cluster inside a galaxy (`cardSplit`), nor a cloud under 2000 stars.
- Light & Exposure -> Advanced -> **Hold Look With Distance**, 0 to 1,
  default 1, saved (`lightHold`); `LIGHT_HOLD=<k>`, `HOLD_REACH=<edges>`.

**Seen** (stills of the Milky Way from 1 to 8 times the saved view's 42 kly,
the edge being at 1.34): no step at the edge (mean 26.5, 26.0, 24.3 at 1.3,
1.4, 1.6, where the first version went 26.5 to 21.9), and colour, lanes and
arms are kept at every distance. Under auto exposure the far ones
are still brighter than the close one, because a frame that is mostly sky is
exposed up to the star ceiling; that is exposure, not this rule.

- blackhole.json within 1 level and universe.json identical, rule on or off.
- **The Milky Way's saved view changed, mean 23.80 to 26.16**: its three
  neighbour galaxies went from bright blobs to faint ones, they no longer
  hold the exposure down, and the whole frame rose about a tenth.
- Those neighbours are close to invisible in that view now: they carry a
  quarter of the Milky Way's light count, at its exposure.
- Not seen: a generated galaxy across the stand-in to real switch (the
  harness's parked camera does not aim at it on a project whose saved angles
  are not zero), cards, the kept far field.

## Exploration: click, right click and Enter (2026-12-14)

Asked for by the user. Built and read through, not run: these are live mouse
and key paths the harness does not reach.

- **Left click** does what is on offer for the highlighted body: a trip to it,
  or, if you are already at it and it has ground (`landHintObj`, or the ring
  with nothing else highlighted), a landing. The two never compete: a body
  you have arrived at is not offered as a trip. Shift = at once.
- **Right click** (and `b`) goes back one step, and a landing is the last
  step: on the ground it leaves (flies up to where you came down from),
  otherwise it travels back as before. On the way down it gives the landing
  up and puts the camera back where the descent began (`landRequest` 3).
- **Enter is `t` and `l` in one key**, the plain version, not the fast one:
  it flies to what is highlighted, or flies down to a body you are at. The
  user asked for fast first and then took it back ("enter should also be
  landing not fast landing, just like l"). Shift + Enter is the at-once
  version, as `T`, `L` and a Shift click are. With a trip under way Enter
  arrives now: a flight or a flight back lands on its next step
  (`exploreSkipRequest`), a descent sets down as soon as the ground is built
  (`landDescentSkip`), an ascent ends where you came from.
- **A press counts only after the key or button has been seen RELEASED while
  flying** (`goKeyArmed`, `travelClickArmed`, `backClickArmed`). "Not held
  last frame" was not enough and the user hit it at once: the Enter that
  picks a search result is still down when the search closes, so it
  travelled there and then landed.
- **With nothing highlighted, Enter, `t` and `T` do nothing**
  (`StepExploreTravel` drops a request that has no target before anything
  acts on it). The request used to take off from a landing first and look for
  a target after, so on the ground Enter left the world and went nowhere.
- **`t` / `T` land too** (2026-12-20), by the same rule as the click: travel, or
  the ground of the body you are at. `b` undoes either. `l` no longer lands: it
  turns time round, as in the editor. The hints on screen name the click, the
  right click and Enter.

## Enter in the search turns the view to the pick and pins it (2026-12-14)

Asked for by the user. Built and read through, not run.

- **Enter in the search no longer jumps.** It closes the search and turns the
  view to the pick (`StartExploreAim`, `StepExploreAim` in exploreSearch.cpp).
  Double-click and the two words under the picture still travel.
- **The turn is the SHORTEST one**: about the one axis square to where the
  view looks and where the pick is, by the angle between them (Rodrigues on
  the rows of the matrix the turn began from). Not yaw-then-pitch and not a
  blend to a roll-free facing, either of which can swing the long way round.
  0.35 s for a small turn to 1.1 s for a half turn; like a trip, it has the
  view until it is done.
- **The pick stays PINNED while it is in the view** (`aimPinned`): it is the
  highlighted thing in the labels whatever is in front of it or nearer the
  middle, and `t`, `T`, Enter and a left click go to it
  (`StepExploreTravel` takes it over `exploreFocusObj`). While pinned, Enter
  and a click do not land on a body in the way; `l` still does.
- The pinned thing's name is drawn 1.6 times the size of a full label
  (`aimKey` in `nameSize`), or above its green marker when it has no label.
- **Standing on a world it turns the heading and tilt** (`landYaw`,
  `landPitch`), the heading the short way round. The camera there is built
  from those two every frame (`StepLanding`), so a turn written to the camera
  matrix is overwritten; and the first version let the pick go as soon as it
  saw `landed`, so from the ground Enter in the search did nothing at all
  (the user: "doesn't work on planets"). Enter then takes off and flies there.
- **There is no time limit** (it was let go after five seconds; the user asked
  for that to go). A right click or Esc lets it go at once and does nothing
  else (no trip back, no menu).
- Also let go when: the view is turned so that it sits 20 pixels from where
  the turn left it (`aimRestX/Y`; it was "out of the view" first, and the
  user asked for 20 px), any trip or trip back starts (the way down to a
  landing is one),
  the search opens, or the
  thing is gone (a universe slot handed to another body: checked by name, a
  nameless thing being "Unnamed" as the search shows it).
- A body not loaded yet is pinned by where it is and asked to load
  (`uniPin`); once the pool has made it, it is an ordinary pinned body. It
  has no label, so the hint is drawn under its green marker.

## The ground hides the dust's edge light (2026-12-14)

Reported by the user from the ground at night: dark puffs and a brown band
of the Milky Way drawn over the ground, with no stars. Fixed from reading
the code, not run.

The ground is laid over the scene after the clouds and covers them. Edge
Light is added later, in the tonemap, from the dust map and the blurred
light, and knows nothing of what is in front: planets are kept clear by the
occluder discs, and the ground is not a disc. So thin dust behind the ground
glowed on it (a night exposure is high, which is why it only shows at
night), thick puffs glowed less and read as dark blobs, and the lit side of
the lanes as the band.

`DrawLanding` now hands the tonemap the ground's own picture for the pass
(`landCoverTex`, `landCoverFade`; alpha over 0.5 = ground or water) and the
edge light is taken off there (`uLandCover`, unit 7). Cleared at the top of
every `DrawLanding`, which every raster site calls before its post chain.
The sky counts by what it hides (`uLandSky`, unit 8: the half-size sky
picture's alpha, which is 1 by day): the first version left the sky out and
the user saw the glow in a daylight sky. Through a night sky, which hides
little, dust is lit as from space.

## Edge light is kept off solid things by the scene's DEPTH (2026-12-14)

The user: "I can still see the dust through planets (when not landed)".
Fixed from reading the code, not run. The tonemap adds Edge Light after
everything is drawn and kept it off planets with up to eight screen discs.
Three faults in that, any of which lets dust behind a planet glow on it:

- `AddRimOccluder` left out the body's `localOffset`, so a generated
  planet's disc sat on its star.
- The candidate list stopped at 64 in list order (the same fault as the
  old eight-in-list-order one, a step earlier), so with more bodies than that
  in front of the camera the planet you are at could be left out.
- A disc is a circle of radius R / depth: too small from close by, the
  wrong shape off to one side, and none at all for a body whose middle is
  behind the camera.

The first two are fixed. For the third the tonemap now reads the scene's
depth (`uSolidDepth`, unit 9: `cineDepthTex` or `recRasterDepthTex`, chosen
by which picture is being finished; the raytracer has none and keeps the
discs alone): depth over 0 means something solid was drawn there, and the
edge light is taken off. The discs stay for the soft fade over an atmosphere.

- **Not inside a black hole's shadow** (`uHoleDiscs`, the four largest, at
  the radius the shadow sphere is drawn): there the old disc rule stands, so
  dust crossing in front of a hole is lit as it was.
- A far dot's core writes depth too, so a few pixels at each planet or star
  dot lose the edge light. Clouds, rings, atmospheres, nebulae and the
  landing ground write none (the ground has its own cover, above).

## Coordinates: latitude and longitude on a world, altitude and azimuth from it (2026-12-14)

Asked for by the user. Built and read through, not run.

- **Flying, with the middle of the view on a planet, moon or small body**
  that is more than a dot (10 px of radius): its latitude and longitude are
  written beside the cursor (`UpdateSurfaceCoords`, landingMode.cpp, drawn in
  `DrawLandingHud`). Any such body, landable or not, at any distance.
- North is the body's +Y. Longitude follows the MAP: `u = atan2(z, x) / 2pi`
  is the texture column (the mesh, the landing code and the grass shader all
  use it), the middle column is 0 and the right half is east. So the Earth's
  numbers are the real ones.
- **Standing on a world, the highlighted thing's line gains its place in
  your sky**: `Alt` (degrees above the horizon, negative below) and `Az`
  (from north round through east), the horizontal system an observer on a
  surface uses (`subText` in explorationMap.cpp).
- **East here is the way longitude grows, which is NOT the landing code's
  `east`.** `PrepareLanding` takes east = Y x p0, and the map's columns grow
  the other way (p0 x Y). They differ because **every textured sphere is
  drawn mirrored east to west**: u grows from +x toward +z, which is
  clockwise seen from above the north pole (the user's `earthBig.bmp` shows
  Africa's bulge on the right). So with azimuth tied to longitude, facing
  north, azimuth grows to the LEFT. Pre-existing and not touched: un-mirroring
  the globe is a look change to every planet and must also flip the landing
  frame. If it is ever fixed, these two readouts need no change.

## Flying in the ground view (2026-12-14)

Asked for by the user ("fly when landed... up and down too. I can't go
through the surface"). Built and read through, not run.

`StepLanding` (landingMode.cpp) has two states, `landFlying` off or on:

- **Standing** is what it was: W A S D along level ground, the eye eased to
  the ground's height, Shift runs, Ctrl runs faster.
- **Space lifts off.** In the air the keys are the ones flight in space has:
  W and S go where you look (tilt included), A and D sideways, Space up,
  Shift down, Ctrl six times as fast. Speed is `max(6 m/s, half the height
  above the ground a second)`, the same idea as the scene scale in space.
- **The ground is a floor** (`Height` + eye height, at the place you are
  over). Coming DOWN onto it (Shift, or flying forward while looking down)
  is standing again. Ground that only rises under a level flight is flown
  over and does not put you down: that would make a low flight turn into a
  walk on every hill.
- **The top and the sides are no longer walls**: see "Space flight and the
  ground view are one" below. (`LAND_FREE=0` puts the old ceiling back.)
- A landing put back from memory (`RestoreLanding`) works out which state it
  was in from its height (`landFlyCheck`); a new landing stands.
- Leaving from the air starts the flight up from where you are.
- Known and left: rocks and trees are scattered again whenever the camera
  has moved 1.5 m, so fast flight does that every frame (as a Ctrl run
  already did). Trees and rocks are flown through.

## Space flight and the ground view are one (2026-12-14)

Asked for by the user: flying close to a world should bring its ground in,
flying up should leave, both as a transition by height, with the keys for
landing unchanged, and "the controls should be handed the ground view
smoothly too". Built and read through, not run.

`Renderer::StepLandFree` (landingMode.cpp, called from `HandleLandRequest`
when not landed and no flight down or up is under way):

- **The world the camera is lowest over** (height / radius under 0.10, any
  body `CanLand` accepts) gets a site built at the point UNDER THE CAMERA,
  once that point has held within a tenth of the site's half width for 0.3 s
  (so nothing is built while passing over at speed). It uses the ring's
  machinery (`landPreValid`, `gSite.Begin` / `Step`); the ring does not start
  a site of its own while a world is being tracked (`landFreeObj >= 0`).
- **The ground comes in by height** through `UpdateLandApproach(o, idx, true)`
  and the same draw the flights down and up use (`approach` in `DrawLanding`
  now also `landFreeOwns`). In free flight the height is above the GROUND
  under the camera, not above the sphere (a mountain must not start to fade a
  metre below you), nothing at 3% of the radius, all at 0.3% (30 m at least:
  `FreeLoM`). A site only just built comes in over 1.2 s (`landFreeIn`).
- **Under 0.9 of that height the ground view takes the camera** (`LandOn`,
  then `landPos` and the angles from the approach's own numbers, flying): the
  same place, the same view, the same zoom. Flying above it, or past the
  site's edge, gives it back (`LandFreeLeave`, at the END of `StepLanding`
  so the camera is set and the approach is worked out for the same frame:
  done at the top, one frame showed the bare globe).
- **Past the edge of a site** its ground goes out over 0.8 s, a new site is
  built under the camera and comes in. Until it is there the globe is what
  you see, from close by: rough, and the build takes seconds.
- **A floor in space flight too**: the ground once built, the sphere (2 m)
  before. Only for worlds that can be landed on.
- "Where you came from" (right click from the ground) is the last place the
  camera was above 3% of the radius.
- `l`, Enter and the click with ground already in the picture set you down on
  THAT ground (the site's middle), not at the ring.

**The controls are handed over, not switched:**

- **One speed rule** (`LandFlySpeed`): 6 m/s at least, else the same
  0.72 x speed setting x zoom factor x height that space flight has. Space
  flight low over a landable world takes the smaller of that and its own
  (its own has a floor of 15 m a frame, which is 900 m/s).
- **The view is carried exactly**: any view is a heading, a tilt and a
  sideways tilt (`ViewToAngles`; `landRoll`, new, in `LandingView`). The
  sideways tilt levels out by itself, at a rate of 3 x cos^2(tilt) a second:
  not at all while looking straight down, where levelling would spin the
  picture.
- **The mouse**: near the ground it turns heading and tilt; by the top it
  turns the view about its own axes at space's pace (the matrix
  `rotateCamera` builds, applied to the ground view and read back as angles);
  a share of each between 0.3 and 0.9 of the top.
- **Space and Shift**: straight up and down near the ground, the view's own
  up and down by the top, blended the same way.
- The tilt limit went from 1.5 to 1.56 rad so a view straight down survives.

Known and left:
- (Changed the same day, see "Ground view, second round": the camera is now
  carried with a world it is low over, lock or no lock.)
- A world turning under a camera in space flight slides the site away; the
  edge rule above handles it.
- Walking (not flying) still stops at the site's edge.
- The site under a camera high in the band is rebuilt when the camera has
  drifted 0.35 of its half width off its middle, only while none of it shows.


## Ground view, second round (2026-12-14)

Seven things the user asked for after trying the merged flight. Built, and the
changed shaders compiled and linked on the real driver; nothing was run or
looked at by me.

- **Exposure across the change of view.** The highlight limit was switched
  from space's (0.09) to the ground's (0.21 with air, 0.14 without) at
  `landApproachFade > 0.5`: the sky went from dark to bright in one frame.
  It is now blended in stops by a smoothstep of the fade (renderer.cpp, at
  `aeExLocHiLimit`).
- **Clouds from any height** (landCompositeFrag.glsl). `cloudSpan` gives the
  stretch of a ray inside the layer from under it, inside it or over it (the
  near roots are worked out as c / far root: the plain form loses metres to
  rounding at a planet's radius). `cloudLayer` is the old march on that
  stretch, cut off at `tMax`; from under the layer it is the same numbers as
  before. `cirrusLayer` likewise from over it. **From the base of the layer
  up, cloud can lie between the eye and the ground**: the half-size sky pass
  writes it to a second picture (`frontTex`, attachment 1 of `skyFbo`,
  `FragFront`), cut off at the ground's distance, for every texel that has
  ground near it, and the composite lays it over ground pixels. From over the
  layer the weather map does not reach the horizon, so cloud thins out toward
  the map's edge.
- **Held while the ground loads** (`landFreeFloorM`, `landFreeSlow`,
  StepLandFree). Coming down with no ground ready, the camera is slowed and
  then held at 1.3 x the height the ground starts to show from (248 km on an
  Earth), until the site is built and has had its 1.2 s. Not if it was
  already under that height when the ground was lost (an edge crossed low
  down), and not after a site that could not be made.
- **The view's freedom comes in gradually** (`freeW` in StepLanding): one
  weight, 0 below a tenth of the ground view's top and 1 from nine tenths,
  for the mouse (heading and tilt against the view's own axes), for Space and
  Shift, for the sideways-tilt keys ( , and . , which now work up there) and
  for the levelling, whose rate is `2 cos^2(tilt) (1 - freeW)^2`: none at the
  top, where it used to snap level at 3 a second.
- **In the editor too.** `StepLandFree` builds and shows the ground in the
  editor (`build`), and takes or moves the camera only in exploration
  (`act`). Going to the editor from the ground is `LandFreeLeave` (the camera
  stays, the ground stays); coming back, the ground view takes the camera
  again and stands or flies by its height (`landFlyCheck`). The free flight's
  numbers are for one camera: `LandFreeNoteCam` / `LandPassIsFree` keep the
  ground out of a pass drawn from another camera, and `LandHides` hides the
  globe only in a pass that draws the ground (the editor's own viewport does
  not: `DrawLanding` returns unless `realisticRasterView`).
- **Carried with the world** (`LandFreeCarry`, called in main.cpp's lock
  pass after the bodies are stepped; `LandFreeCarrying()` makes it a lock
  pass). Low over a world (under 10% of its radius) the camera goes with it
  as it moves, as a lock would, and round with it as it turns by `CoShare`:
  all of the turn up to twice the height of the cloud tops (10 km on an
  Earth), none by the height the ground view has gone out at (191 km),
  evenly per factor of height. The ground view's own flying uses the same
  share: its camera is fixed to the ground, so the rest of the turn is taken
  back off (`StepLanding`, "The world turns"). `LandSpinStep` measures the
  turn between two consecutive frames and ignores one over 0.2 rad (very
  fast time). Not with a lock on another body.
- **Trees to the horizon** (landFarTreeVert.glsl, `progFar`, the block after
  `drawImpostors` in the main pass). Past the placed trees a tree is made on
  the GPU from its grid cell, as grass is: nothing is stored. Six rings, each
  twice as far with cells twice as wide (7 m at 870 m, to 57.6 km), and
  within a ring fewer by (start / distance)^2, each dissolving in and out by
  dither. Same photographs, same fragment shader as the placed ones
  (`vFar`: kind and how much of it is there). The placed photographs
  dissolve out over 760 to 870 m (`uFarFade`) as ring 0 dissolves in: a
  sin-fract hash does not come out the same on the CPU and the GPU, so the
  two sets are different trees and cannot simply meet at a line. A far tree
  grows by (distance / 900 m)^0.5 (`kFarGrow`: one stands for more of them),
  and stands on the raised far canopy, sunk a little. `LAND_FARTREES=0` = off.
  Not in the sun's shadow maps.
- `/tmp/claude-1000/s/053531018786/scratchpad/sc/sc.cpp` (not kept) compiled
  the ground shaders in a hidden window and printed the driver's log: a
  shader mistake otherwise shows only when a site is first built. Forty
  lines with GLFW and glad; worth writing again when these shaders change.


## The ground follows the camera: region frame, quick and worked sites (2026-12-14)

Asked for by the user after flying the merged ground view: coming down was
"atmosphere and then bamn ground", past a site's edge the raw globe showed
from close by under "Preparing the ground 72%", and the ground could not be
flown over because one site is all there was. Built, and every ground shader
compiled and linked on the real driver; **nothing was run or looked at by me.**

**The ground is a function of the place on the planet, not of the site.**
Before, every site re-rolled its terrain: noise in site metres, a seed from the
landing point, heights measured from the landing point, a basin round it, the
mountain map laid over the site. A second site next to the first was different
ground. Now:

- A site belongs to a **region** (`LandInputs::anchor`, `aEast`, `aSouth`;
  chosen in `PrepareLanding`: the place snapped to a 1/12 lattice of the unit
  cube, kept until the place is 0.13 rad from it). Noise is laid out in the
  region's frame: `G = uGO + gLocal(xz)` in landGenFrag, with `uGO` worked out
  in double on the CPU (`in.gO`). Seeds (`siteSeed`, `in.seed`) come from the
  anchor. Crossing into another region (about 800 km on an Earth) reshuffles
  everything smaller than the planet's own height function.
- **Fine levels use a wrapped copy**: `Gf = uGOw + gLocal(xz)`, `uGOw = gO mod
  (256 x 16 x spacing)`, with lattice-wrapped noise (`gnoiseW`, and `perM` in
  `band`, `crags`, `craterField`). At 900 km from the anchor a float holds
  6 cm; a level of 25 cm spacing needs better.
- **Heights are from the planet's own level** (`href()`: the sea where there is
  one, the height function's middle otherwise), not from the landing point.
  `H0()` and `lowGround` are gone. The snow line is absolute for the same
  reason (`in.snowLine = line`, it was `line - base`).
- **A pictured world's seas are read place by place** (`picSea`, `in.picSea`:
  only if over 2% of the picture is sea by the blue test, so Mars is not
  touched). A site can hold a coast. Land is kept above the sea whatever the
  noise says (`uLift`, a soft clamp at the END of the top level's build, after
  ranges, bands and craters: applied before them, long bands flooded inland).
  With a pictured sea only 0.12 of the height function's broad swell is kept:
  the snow and tree lines assume land near 200 m, and the full swell stood
  continents kilometres up. What the function puts ON the continents is kept
  by how rough the picture's relief map is there (0.15 on its plains).
  `in.ocean` is false for such a world (it would skip erosion for the site).
- **The mountain map is 20 x 20 on the region's lattice** (`mtnCell`, `mtnO`),
  so two sites read the same cells.
- Trees, rocks, the forest map, snow edge and the wide grass patterns are laid
  out in the same frame (`gxz()` in land_grass.glsl and land_snow.glsl, guarded
  by `LAND_GXZ`; `uGJ`, `uGOf` set in `bindCommon`; CPU side `gJ`, `gOf` in
  `buildForest`). Tree and rock cells are cells of the region. **Grass blades
  and the far trees made on the GPU are still site cells**: they change at
  every swap.

**Two kinds of site.** `in.quick`: raw levels and the finish pass only, no
valleys, rain or slumping; about a second of GPU. The worked kind is what a
site always was. `LandingSite` builds into a waiting slot (`bld`) while the
standing site is drawn: `BeginNext`, `NextReady`, `NextIs`, `Is`,
`CancelNext`, `Swap`. `Begin` is as before (nothing left standing, takes over
by itself when done). `Destroy` gives up a pending build too. One build at a
time.

**`Renderer::LandFollow`** (landingMode.cpp) is the policy, called from
`StepLandFree` (space flight over a shown site) and from `StepLanding`
(the ground view, flying; standing, only the in-place upgrade):

- Further off the middle than `max(height, 400 m)` a next site is begun, where
  the camera will be when it is built (velocity x 1.5 s quick, 12 s worked, at
  most 0.9 of that distance). When ready it is swapped in; if the camera has
  turned away from it, it is dropped. In the ground view the camera's place
  and heading are restated in the new site's map (same point of the planet,
  same height, heading carried through both maps; tilt kept as it is).
- Above `DetailTopM` (3.8 km on an Earth) sites are quick. Under it they are
  worked, and a worked site in the same place as the quick one standing is
  built from the SAME inputs (same frame: the swap moves nothing but the
  erosion).
- **Flight is slowed where it would leave ground good enough for its height**
  (`gFollow.slow`: 1 until half way to 3.4 x height off the middle, 0.1 at it).
  It regulates itself: worked sites take many seconds, so low flight settles
  at the speed they can be built at.
- Coming down onto quick ground: slowed to a quarter through the upper half of
  the detail zone and held 300 m up (`floorM`, 8% of the zone) with "Detail
  loading N%" until the worked site stands. Not if you were already lower.
- A build gets 35% of a frame (4 to 16 ms), 33 ms with the view still.
- The first site in free flight is quick, so the hold at the top of the
  ground's fade is a second or two.
- The height datum is that of the first site of a flight and is kept across
  swaps and across the handover to the ground view (heights are absolute, so
  nothing may move). `ComputeLandDatum` starts from the lowest ground, not 0.
- A site only flown over is not kept in memory (`MarkUsed(false)`), and has no
  glade (`in.glade`): the clearing is for a place landed on.

**Clouds on the ground are the globe's clouds.** The weather map is baked from
`cloudField` (clouds_common.glsl, the globe's own) at each texel's place on the
planet (`uWeatherMap.w` = 2, `uGlobeCloud0/1`, `uWP0/uWE/uWN`), with the local
weather noise only breaking it up, and baked again when the deck has drifted
2 km. Cover is then `0.03 + 0.95 x` that, not the slider times noise. The
clouds' own billows are laid out in the region's frame (`gw()`).

Traps met:
- `PrepareLanding` read back the planet's picture and its normal map on every
  call (megabytes). It is called every second or two now: `ReadTex` keeps them.
- An include used by a shader that does not include its partner: `gxz` lived
  in land_grass.glsl, land_snow.glsl used it, and the tree picture shader
  includes only the latter. Only the shader check showed it.
- `std::clamp(x, lo, hi)` with lo > hi (a small moon's limits) is undefined:
  the limits in `LandFollow` are min(max()).

Found by the user's first flight (three screenshots, fixed from reading):
- **Quick ground tiled with rock cells at three sizes.** Crags are cut as
  Voronoi blocks and it is the slumping afterwards that makes tors of them; a
  quick site has no slumping and no sediment to hold them back. `uQuick`: no
  crags there.
- **The sea came out as flat snow with blobs of water in it.** The sea test
  was `b - max(r, g) > 0.06`: deep sea in a picture is nearly black, so that
  difference sits at the threshold and the shore noise decided, texel by
  texel. It is by how blue for its brightness now (`/ max(b, 0.02) > 0.25`,
  the same in `picSea`, `SeaShare` and `PrepareLanding`), and the shore noise
  is wider than the distance it moves the shore by, or it breaks into islands.
- **Stripes and long shadow streaks to the horizon from high up**: past the
  widest level the arrays were clamped, so its last row was drawn out for
  hundreds of kilometres. The four arrays repeat mirrored now, and the
  terrain shader turns a mirrored slope round (`tile` parity in
  landTerrainFrag). What lies past a site is then its mirror image: wrong
  against the picture, right in kind, and behind the haze.

Not done, and the user has been told:
- **The swap from quick to worked ground is a cut**, not a fade: valleys
  appear at once. (Idea: keep the old arrays bound and mix by a uniform.)
- Erosion is not the same across two worked sites: small shapes near the
  camera change at a swap in low flight.
- Forest share and the snow line are still one value for a site (from the
  picture at its middle), so woods can change at a swap.
- The view from between orbit and the ground view's top (the user's reference
  photographs: cloud decks with depth, relief under a low sun) is still the
  globe fading into the site. It wants the planet drawn as a curved ground
  with the air and clouds as volumes, and detail added to the picture.
- A landing put back from memory after flying on can find another region
  anchor and so other small terrain than was left.


## Nothing changes shape: water, clouds, air and far ground belong to the PLANET (2026-12-14)

The user's rule, after flying the first build of "the ground follows the
camera": "stuff shouldn't change shape. It can get more detailed, but stuff
shouldn't just spawn." Four things broke it, each for its own reason. Built,
and every shader compiled and linked on the real driver (the scratch checker
now also does defaultFrag and atmosphereFrag); **nothing was run or looked at
by me.**

**Water is decided once, by the widest level** (landGenFrag `hasSea`,
`keepSide`; landing.cpp, the `parentH` copy). Each finer level used to start
from the FINISHED level above it, where water is flattened to 0. So every
level saw the sea as flat ground at height 0, added its own detail, and grew
its own islands in the sea and lakes on low land, at its own scale: lakes at
five sizes, and a lake that was land from higher up.
- The next level starts from the SIGNED heights (the sea bed), `texH[cur]`,
  not the drawn level.
- A finer level's detail is at most 0.75 of how far the ground is from sea
  level, so it never crosses it. Low coasts come out smooth.
- Thermal, stream, un-halve and apply keep a point on its side (`keepSide`).
- Only on a world with seas (`hasSea`). The widest level's raw build is the
  truth, and on a pictured world that is the picture.

**Clouds are laid out on the planet, not on the site** (landCompositeFrag
`cloudDensity(vec3 rel, ...)`, `uToMap`, `uToDeck`; the weather block of
`LandingSite::Render`).
- A sample's direction from the planet's centre is worked out from the eye's
  height and the ray (`dF`). The weather map is looked up through `uToMap` =
  bake frame x a turn about the planet's axis by how far the deck has drifted
  since the bake x the frame under the eye. So the map can be drawn again at
  any time, wider or finer, and nothing jumps. It used to be looked up by site
  metres and drawn again every 2 km of drift: the cover stood still and then
  jumped, and at the default pace of time (3600x) that is 80 km twice a second.
- `cloudField` takes `lon + drift`, so a drift is a turn about +Y that makes
  longitude grow: `(x, z) -> (x cos a - z sin a, x sin a + z cos a)`.
- The clouds' own shapes (billows, `tall`, cirrus) are noise in the planet's
  space turned with the deck (`uToDeck`). Their turn follows the deck's but at
  most 30 m a frame (`deckAngle`): with time played fast the cover sweeps over
  at its true pace and the shapes stay readable.
- The map covers what can be seen of the cloud layer from the eye's height
  (gnomonic about the point under the eye, `tan` of the horizon angle), so it
  grows with height: 430 m a texel on the ground, 3.6 km from 450 km up.
  Redrawn when the eye nears its edge, when it is 3.2 times too wide, or when
  the look or the banded shear changes.
- The shape rule of that build (puffs switched on by a threshold that the
  cover lowered) is gone: see "Clouds grow from the globe's cloud" below.
- Not linked to the globe (`cloudGlobe` false) the old code path is kept.

**The sky is drawn from about 1000 km down, over the globe**
(`Renderer::LandSkyShare`, `LandFrame::skyOnly`). The ground view's air and
clouds used to exist only with a site and under 191 km; above that the globe
drew its flat cloud layer and its shell: flat clouds from orbit, and a banded
limb at dusk.
- `LandSkyShare(ro)`: 0 at 25% of the radius up, 1 by 10% (1590 and 637 km on
  an Earth; it was 16% and 7% at first). For a planet with air that can be landed on (`ro.skyBand`, set
  in `PhysicsObject::Update`). It is a function of the camera and the body
  only, so every pass works it out for itself.
- The globe's flat clouds (`uCloudShow`, defaultFrag) and its air shell
  (`uShow`, atmosphereFrag: colour AND alpha) go out by as much. Both are
  uploaded on every draw. The cloud's shadow on the globe's ground stays.
- `DrawLanding` with no site in the picture calls `Render` with `skyOnly`:
  no ground passes, an empty ground buffer, then the same half-size sky pass
  and composite. It needs the programs, not a site.
- **Its frame is the point under the camera** (`axC`), exactly, or the limb
  would not sit on the globe's. A site's frame is about its own middle. With
  ground in the picture the sky's frame goes from the one to the other as the
  ground comes in (`w = 1 - groundFade`): by the handover it is the site's,
  as the ground view has always been.
- Two fades now: `uFade` (sky) and `uGFade` (ground). Ground that is only
  part of the picture has the sky-over-the-globe behind it
  (`L * gF + (1 - gF) * sky`), so the half-size pass also works out the sky
  under ground texels then (fewer steps).
- Over the globe the sky does not hide what is under it by day
  (`uGlobeUnder`: the day cover is for stars).
- From over the air a ray's march starts where it enters the shell
  (`gAirT0`), and from high up its steps are finest at the far end, where it
  comes down into the thick air and the haze (`gHi`, `gAirHit`).
- From high up the sun is not where it is at the eye: twilight, the sky's
  second-hand light and the light on clouds go by the sun where the ray or
  the cloud is (`sunY`, `msL`), and clouds take `uSkyAmbDay` scaled by it.
  The twilight belts are a ground effect and go out with height.
- Dusk's dimming (`f.dim`) is the ground view's: raised to `groundFade`.
- `LAND_HIGHSKY=0` = off.

**Far ground is the planet's picture** (landTerrainFrag `outK`, `picK`,
`planetTexel`; landTerrainVert). Past the widest level the arrays repeat
mirrored, so from a few kilometres up the built piece was seen again and
again to the horizon with its own lakes: the "dark rhombus" from high up.
- Past 78% of the widest level's half width (to 97%) the ground is flat, its
  colour is the picture's, and its water is where the picture says
  (`uFarSea`: 1 = the blue test, 2 = a baked surface's liquid mask in alpha).
- From 25 km off (all of it by 120 km) the colour is the picture's anywhere:
  what was made here is finer than can be seen from there, and the picture is
  what the globe shows from space.

Known, and the user has been told:
- The globe mesh is 32 segments round: its edge is up to half a percent of
  the radius inside the true sphere, and the sky's limb is the true one.
- With time playing at the default pace the cloud cover crosses the sky in a
  few seconds, as the globe's does.
- A region anchor change (about every 800 km) still reshuffles the ground's
  noise; the swap from quick to worked ground is still a cut.


## Clouds grow from the globe's cloud: one rule for low, deep, storm and high (2026-12-14)

The user, after the build above: from 600 km the volume clouds were grey where
the globe's were lit and the patterns did not match; lower down there were no
clouds at all where the globe showed big ones. "The clouds that we generate
procedurally in space should create the shapes when you get closer... You
should be able to fly into one of those crazy big clouds", and: "think about
what makes clouds the way they are. This shouldn't be a random rule." Built
and the shaders compiled on the real driver; **not run or looked at by me.**

**What was wrong.** The shape was 3.8 km puffs of noise, and the globe's cloud
only moved the threshold they had to clear: half cover on the globe left
almost nothing, full cover a flat sheet. The map also had its own noise added
(cloud where the globe had none). And the screenshots were at 67 N in
December: the sun on the horizon. Volume clouds took the sun through the air
(dim, red), the globe takes it straight.

**The rule** (landCompositeFrag `cloudGlobe`, `cloudReach`, `globeWeather`).
The weather map holds two things at each place: R = the globe's `cloudField`,
exactly, and G = cells (four sizes of noise from a hundredth of the radius
down, laid out on the deck, evened so that its values are spread evenly).
`rise = 1.2 * cloud - cells` is how strongly the air rises there. Cloud stands
at a height where `rise > need(height)`, `need = 0.08 + 1.12 * h` (h = share
of the layer): a flat base at one height, low heaps where rise is small (the
edges of a system), deep banks in it, towers in its core. Between 0.88 and
0.94 of the layer `need` drops to 0.96: what reaches the top spreads out, an
anvil. Billows (the 3.8 km noise) only move that surface, by up to 0.43, and
by nothing where the globe is clear (`grow`), so nothing forms where the globe
shows none.
- The layer is 7 x its base now (1.5 to 10.7 km on an Earth; it was 3.4 x).
  The numbers that went by the old top are restated from the base
  (`gHi`, the step counts, the high layer at 1.09 x the top).
- **High thin cloud is the thin edge of the globe's cloud**
  (`smoothstep(0.02, 0.30, cloud)` in `cirrusLayer`): it used to follow the
  cover slider and its own noise, unlinked.
- `CoShare` still says 2 x 3.4 x base (a feel of the controls, left alone).

**The march** (`cloudLayer`). The layer is deep and mostly empty, and a ray
along it from above is hundreds of km: capped at 70 km from where it came in,
the low cloud was never reached. Now two stretches of 70 km: the first from
where the ray comes in (from over the layer: from where `cloudReach` first
says cloud can be, 20 looks at the map), the second from where it next can be
past 40 km, faded in as the first fades out. Inside the layer the first
stretch's steps start short and grow (squared), so a cloud the eye is in is
fog at arm's length and not a first sample 600 m off.

**The light.** Unchanged in kind: the sun through the cloud toward it (four
samples, now at set shares of the layer: 3, 9, 21, 45%), scattered-many-times
as three terms that each reach deeper and forget the sun's direction more.
Added: sky light reaches down only as far as the cloud over the point lets it
(`gColTop`, 900 m to fall to 1/e, a floor of 0.22), and the lit ground's light
up likewise. A deep cloud's base is dark for the reason a real one is.
- **From high up the sun on a cloud has no air in the way** (`sunAt`:
  extinction x (1 - gHi)), because the globe under it is lit that way. As the
  ground comes in it is the ground view's sun again, for ground and cloud.

Known:
- At the default pace (an hour a second) the globe's deck goes 166 km a
  second over the ground, and the cells and towers go with it.
- The look from the ground under the globe's cloud is all new: deeper, darker
  under thick cloud.
- Not timed. The layer is 2.5 x as deep; most samples in it end at one look
  at the map.


## Clouds, second round: one mass with massifs, stored noise, and why they were brown (2026-12-14)

The user liked the rule above ("so much better") and then, from space: the
clouds are brown, and they "look like ground clouds, but many of them"; wanted
a stage of "just huge ass clouds" (an airliner photograph of a storm with its
anvil over a field of heaps), starting "the second you start landing", and
said to really look into realistic cloud generation. Built, shaders compiled
on the real driver; **not run or looked at by me.**

- **Brown was the air between the eye and the cloud.** `cloudLayer` multiplied
  the cloud by the air's transmittance (which takes out blue) and kept only a
  quarter of the air's own blue light in front of it
  (`rgb * (1 - cover)`, cover = opacity x the transmittance's brightness).
  This atmosphere is thick (382 km, falloff 4), so a white cloud from space
  came out tan. Now the air's light up to the cloud is worked out (an 8-step
  `airMarch` to the cloud's distance) and added whole, and the cloud covers
  what is behind it by its opacity alone. From high up (`gHi`) the
  transmittance is made grey, because the globe under the clouds is only
  dimmed by the sky pass, not reddened. The same for the high thin layer.
- **A system is one mass** (`cloudRise`): `0.45 x cloud + 0.80 x tower -
  0.5 x gap`. The first version subtracted the cells at full strength, which
  cut every system into cells of 64 km and less: many clouds. Now the globe's
  cloud alone says where cloud is; the cells raise massifs out of it (the top
  third of the cell values, only where the globe's cloud is over 0.35, steep:
  the whole rise within 0.18 of cell value) and open gaps only toward a
  system's thin edge.
- **Stored noise** (`landNoiseFrag.glsl`, `uNoise3`, `Impl::noise3`): what
  the games do (Horizon's clouds, Frostbite). Rising air comes up as heads,
  rounded on top and creased between, which is "distance to the nearest of a
  scatter of points" and not smooth noise. A 96^3 block that repeats, four
  channels (smooth lumps carrying heads; heads alone at three sizes), filled
  eight slices a frame the first time clouds are drawn, then looked up: 16 km
  to a side, again at 51 km turned another way so the repeat does not show,
  and at 2.1 km for eating at the edges (wisps low in a cloud, round heads
  toward its top). Its mean is read from its last mip level and the billows
  are measured from that. Until it is filled clouds have no billows.
  `LAND_NONOISE=1` = never filled.
- **Traps.** (1) The nine calls of the 27-cell loop, inside the composite
  shader, took the compiler over a minute; in a shader of their own with a
  loop bound that is a uniform (`uOne`), nothing. (2) A `sampler3D` left at
  unit 0 shares it with a `sampler2D` and every draw of the program fails
  with no message: `uNoise3` is given unit 13 on every use, clouds or not.
  (3) **The composite shader's first compile is what a first approach to a
  world waits for**: 5 s before these two rounds, 16 s at their worst, 8 s
  now (every cloud ray carries `cloudLayer` inlined, at five call sites).
  The unlinked cloud code (`cloudDensity`'s old body, never reached since
  clouds are always the globe's) was taken out for that. Time it with
  `MESA_SHADER_CACHE_DISABLE=true` and the scratch checker; with the cache
  on a second run says nothing.


## Ground view speed: six tick boxes, written from reading and never run (2026-12-15)

The user's instruction for this round: "No measurement first. Only code. Then I
do a test run." Built, and every ground shader compiled and linked on the real
driver. **None of it was run, timed or looked at by me.** Quality & Speed ->
**Ground View** has one tick box for each (`gLandFast`, landing.h; all on, not
saved), so each can be switched while flying: the user asked for that in place
of environment switches, which need a restart.

What a frame on a forested Earth was made of before this (harness, 1280x720,
82 to 91 ms): trees 27 to 30, ground 17 to 21, the near shadow map 14 to 16,
grass 8, sky 8, composite 6. A bare world (Mars) was 14 to 28.

- **Ground.** Drawn LAST of the opaque passes (after rocks, trees and grass),
  so a pixel something stands on is never shaded: its shader is the dearest per
  pixel. The clipmap starts at the ring the camera's height calls for (the
  nearest ground within reach, sampled at 16 points round it; rings finer than
  a sixteenth of that distance are left out). The small relief's slope and the
  rock relief's slope are read from ONE reading and the screen's own
  differences (`screenSlope`), where each was read three times. Two noises are
  only read where what they feed is not zero.
- **Trees.** The real meshes are picked each frame: only those in view and
  inside the distance where their last pixel gives way to the photograph,
  nearest first (`tinst`, `tvis`; the picks are written after the scatter in
  `treeInstVbo`). Photographs are sorted nearest first when scattered and drawn
  in eight bands of distance, every kind in a band before the next band, so
  early depth test throws out the hidden ones before they are lit. A photograph
  none of whose pixels would be kept (nearer than its fade start, or past the
  far trees' takeover) is collapsed in the vertex shader (`uFastT`). Nothing is
  blended in these passes, so order cannot change the picture.
- **Shadows.** The near sun map is drawn with only the trees that stand over it
  as the sun sees it (their ball against the map's square), where every mesh
  tree was drawn and clipped. Its redraw for swaying crowns is at most twenty
  times a second (it was every other frame).
- **Sky.** One texel in four of the half-size sky is worked out each frame,
  into a picture a quarter the size (`uKeep` in landCompositeFrag: the same
  shader, so the same sky), and `landSkyKeepFrag.glsl` fills the half-size
  picture: that texel fresh, the others from the last frame's picture, looked
  up by direction. Two flags a texel (`skyOk`: sky worked out, front cloud
  worked out) say whether the last frame has anything for a direction; where it
  has not, this frame's texel of the same block of four stands in.
  - **It must be a smaller target, not a branch.** A wave of 64 pixels on this
    GPU runs both sides of a branch its pixels disagree on, so "skip three
    pixels in four" in the half-size pass would have cost what it costs now.
  - Used only while nothing moves further than about half a texel a frame:
    camera against the nearest cloud, the cloud cover over the ground, the sun,
    the dusk dimming. Past that (fast flight near cloud, time played at its
    default hour a second) the whole pass runs as before. Time is paused by
    default in exploration, and then clouds stand still.
  - Only in the main view's own frames (`LandFrame::live`, set from
    `landMainPass`): Snap, recordings, the harness and the Cinematic View run
    the whole pass.
  - Camera movement is not followed, only turning. The next step, if this is
    not enough in flight, is to keep each texel's distance and move it by that.
- **Hidden Space.** By day the sky's alpha is 1 everywhere but the sun
  (`day` in `sky()`), so nothing of space shows. The CPU's copy of the air
  works out the dimmest of 25 sky directions; if even that is 1.6 times (0.2
  in log10) the brightness at which `day` reaches 1, the frame is noted
  (`landHideStamp`) and on the next one no cloud of space is drawn: not the
  far field, not galaxy pictures, not real clouds (`SpaceHiddenNow`, in
  `Draw`, `FlushFarGalaxies`, `CloudObject::Update`). Planets, the sun, far
  dots and nebulae are still drawn.
- **Water.** What made water dear was not the wave sum: every water pixel, at
  full size, marched the air and the clouds TWICE for what it mirrors. The sky
  is now kept by direction in a 256 x 256 picture of the upper half (hemi-
  octahedral, `uDome`, pass 5, a quarter of its rows a frame in the main view,
  whole otherwise) and water looks its two samples up there. The twenty wave
  trains' fixed numbers (direction, wave number, steepness, pace, length) are a
  table (`kWaveA`, `kWaveB`, worked out in float32 as the loop did), and a
  train too fine for the pixel skips its own shape and only adds roughness.
  The table must be made again if the loop's constants change.

The composite shader's first compile went from 18.0 to 18.8 s for all ground
shaders together with the cache off (the sixth `sky()` use was avoided: pass 5
goes through the same call as the half-size pass).

Not done: the ground's 20 steps of air for every ground pixel at full size, a
depth pre-pass for mesh leaves, the ground view at a smaller size.

## Cloud Light: the sun's way through cloud is stored, not marched (2026-12-15)

Seventh Ground View tick box (`gLandFast.cloudLight`, on, not saved). Built and
the composite shader compiled on the real driver; **not run or looked at by me.**

Every lit step of the cloud march took four more whole density readings toward
the sun (a map lookup and two noise lookups each). Now:

- **The two far looks (21% and 45% of the layer's depth away, 0.48 of the 0.62
  weight) are stored**: `uCloudSun`, a 512 x 512 x 16 R16F block (unit 20) on
  the weather map by height in the layer, filled by pass 6 of
  landCompositeFrag WITHOUT billows (at 2 to 4 km a texel they could not be
  kept). Filled whole when the weather map is drawn again; four heights a
  frame when only the sun has moved 0.004 rad against the deck (`uSunMap` =
  toMap x sun). It uses the true geometry of the sphere, where the march
  took the sun's height at the eye.
- **The two near looks are one** (`cloudNear`, 6% away, weight 0.14): the
  step's own map value (`gRise`, `gGrow`, `gMapZ`) at another height, and the
  billows read again at `gQ + uSunDeck x distance`. No map lookup.
- So a lit step is about 8 texture reads where it was about 16. Billows no
  longer shade each other from further than half a kilometre; whole clouds
  and massifs shade as before, a little softer at the block's texel.
- `uCloudSun` is a `sampler3D`: it is given its unit on every use (see the
  `uNoise3` trap), and unbound while it is being filled.
- The scratch shader checker has to be written again after a reboot: forty
  lines, `glad/gl.h` and `gladLoadGL(glfwGetProcAddress)`, linked against
  `vendor/lib/libglfw3.a` and `libglad.a`.

## Following Ground: the quick ground's levels slide with the camera (2026-12-15)

Asked for by the user after reading GPU Gems 2 ch. 2 (geometry clipmaps). The
drawing half of that chapter was already here (nested rings, one grid, heights
in the vertex shader); what was missing is its update: a level's texture holds a
WINDOW round the camera, wrapped, and moving only makes the strip that came in.
Eighth Ground View tick box (`gLandFast.follow`, on, not saved). Built, and all
ground shaders compiled and linked on the real driver. **Not run or looked at
by me.** A large change written from reading.

- **Only quick sites follow** (`LandInputs::follow`): raw ground is a function
  of the place and the level above, so a strip can be made alone. Erosion works
  on a whole level, so worked sites are fixed pieces as before.
- **Storage is toroidal.** A texel's place in the texture is its place on the
  ground modulo 1024, exactly the old layout when the window is at the site's
  middle, so the first build is the ordinary one. The arrays wrap `GL_REPEAT`
  (`uTorus` tells the terrain shader not to flip slopes as for the mirrored
  kind). `uLC[6]` (land_sample.glsl) gives every shader each level's window:
  centre, half width of what is good (under 0 = not there), fade-in weight. A
  fixed site uploads centres of 0 and the old half widths: the same numbers.
- **`LandingSite::Follow`** (landing.cpp), once a frame from `LandFollow`:
  windows move in steps of `kFolStride` (8) texels, widest level first, at most
  about 170 000 raw texels a frame. For a move: raw strip (mode 0, parent found
  by place, `uTor`, `bicubicP`), finish strip (mode 3) for what is now at least
  `kFolMargin` (34) texels inside the raw window (the finish reads 32 texels
  round a point), the strip's sun shadow, mips of that one layer through a
  texture view once the window has gone 16 texels, and a read back through a
  pixel buffer and a fence: the CPU copy has its OWN window (`cpuC`), moved
  when the data has arrived.
- So a following site keeps each level's raw ground (`rawH`, `rawA`): 72 MB on
  top of a site's 150.
- **A level no use at this height or speed is let go** (wanted under 6 x its
  half width up, and slower than a half width in half a second), and made
  whole again a few rows a frame when wanted (`fol.job`: 8 frames raw, 4
  finish, 1 shadow and mips), then fades in over 0.6 s (`uLC.w`). Finer levels
  wait for the one above.
- **The strips use a second copy of the generator program** (`progAux`), and so
  does `bakeShadow` now. A build is a coroutine that leaves a level's uniforms
  in `progGen` between frames; `bakeShadow` used to overwrite `uTop` and
  `uSpacing` there, so a shadow bake during a build (sun moving, or the frame
  after a swap) would have spoiled the level being built.
- The crest give-back's fade toward a level's edge (`give`, pictured worlds) is
  off on following sites (`uFollow`): it made a texel's height depend on where
  the window was when it was made.
- **The mountain map** (20 x 20 round one place) is read again every 5 km of
  travel (`SetMountains`); its cells are the region's, so nothing changes shape.
- **Policy** (`LandFollow`): on following ground the camera is never "off the
  middle" (`boxF`), so no next site, no slowing and no hold. Worked ground is
  begun only when the camera is low AND slow enough to still be over it in 12 s
  (`spd * 12 < thr`), and swaps in as before (still a cut). Leaving a worked
  site at speed builds a following one ahead, the old way. A following site is
  built anew 40 km from its middle (`FollowReach`: float precision of site
  metres).
- Not kept in memory after leaving (`dropStanding`).
- Known and left: forest share and the snow line are still the site's first
  values; a strip's shadow is not cast onto ground already there; `Height()`
  ignores the fade-in weight.

## The worked ground is the quick ground plus detail (uLim, 2026-12-15)

Reported by the user: on landing, the terrain changed dramatically from what it
was from the air three metres higher. Their rule: terrain does not change, it
only gains detail. Fixed from reading; built and the generator compiled on the
real driver, **not run or looked at by me.**

The change was the swap from quick to worked ground, which since Following
Ground happens with the camera at the surface. The worked build cut valleys at
every level from 4 m texels up to the widest, let rain and slumping move the
ground, raised crags of up to tens of metres (16 texels x 0.30), and a level
grown from a parent with sediment on it had its own detail calmed by up to
65%. None of that is in the quick ground.

- For every level a worked build now also makes the level **as the quick ground
  has it** (`refH`, `refA`: mode 0 with `uQuick` 1, grown from the worked
  parent's heights and the QUICK parent's materials, `parentRA`). The widest
  level's is its own raw build.
- After valleys, rain and slumping, **mode 10 (`modeLimit`) holds the result
  near it**: `ref + d * lim / (|d| + lim)`, `lim` = 1.2 texels, at least
  0.35 m and at most 1.5 m. The sea's side is still decided by the raw ground
  (`keepSide`). Sediment, water traffic, rock and openness come from the full
  erosion as before: stream beds are drawn where the valleys would be.
- So the worked ground can differ from the quick by a few metres summed over
  the levels at worst, and its deep valleys and tall crags are gone. That is
  the price of the rule; the user has been told.
- The crest give-back (`give`) no longer fades toward a level's edge on any
  site: with the fade a fixed site and a following one disagreed there.
- A worked build makes one more raw pass a level (in 8 strips, with pauses).

## Following Ground's shadows made a lattice; the worked ground's reference is exact (2026-12-15)

Both fixed from reading, built, generator compiled on the real driver, **not
run or looked at by me.**

- **A grid of dark lines on the hills** (the user's screenshot): a strip's sun
  shadow was made as the strip came in, at the window's rim, where the march
  toward the sun leaves the window after at most the strip's own 8 texels. So
  how far a texel could see toward the sun repeated with the stride, in both
  directions. Now a level's shadow is made `kFolShade` (96) texels further in
  than its finish, and every texel of a following level looks exactly
  `kFolReach` (72) texels toward the sun itself (`uReach`); past that the level
  above says. The same in `bakeShadow` for a following site, so a whole bake
  and a strip agree. The price: a following level is good to 382 texels from
  its centre where a fixed one is good to 512 (`uLC.z`).
- **The worked build's reference is the quick ground itself** (`parentRH`): each
  level's reference is grown from the reference of the level above, not from
  the worked level above. Before, the allowed differences added up over the
  levels; now a worked level is within its own `uLim` of the quick ground.
- **A worked site begun under ground already flown over keeps the standing
  site's forest share, snow line, tree line and climate** (LandFollow, same
  region anchor only): they are one reading a site, and read again at the new
  middle they moved woods and snow at the moment of landing.

## The planet's reading, and a ground level seen from space (2026-12-15)

Asked for by the user: sea that was clearly sea in the globe's picture became
land on the way down, a crater's painted shadow became dark soil, craters in
a picture were not hollows, and the step from globe to ground was the roughest
part of an approach. Their rule again: from space to touching the ground
things only gain detail; a crater stays a crater and a mountain a mountain.

**`PlanetReading`** (landingMode.cpp): one RGBA8 texture per pictured planet,
made once on the CPU from its picture (at most 4096 wide) and kept
(`LandInputs::readTex`; `uPic` in the generator, `uPlanetRead` on unit 21 in
the ground's shaders, `ReadingAt` on the CPU).
- **A world with air: alpha is the sea.** Sea is "blue for its brightness" as
  before, OR nearly black and not red (`lum < 0.075`, `r <= max(g, b) + 0.02`):
  the Earth picture's water at 58 N 159 W is (4, 16, 6), green over blue, and
  failed the blue test. That adds 1.4% of the map. **White is land** (snow and
  ice): a prototype that treated white as unknown and filled it from its
  neighbours turned Greenland, Antarctica and winter Siberia into sea. The
  Earth picture is a winter one with snow, not cloud.
- **An airless world: rgb has painted shadows taken out, alpha is relief.**
  Both by comparing a texel with its surroundings a few texels wide (three box
  blurs of radius width/512): darker than that is a shadow, raised to it (deep
  in one its hue is noise, so the surroundings' colour is used); alpha is
  (brightness / surroundings - 1), which the generator raises as height at the
  widest level (`picRelief`, `uPicRelief` = 0.6 x the dry mountain height).
  The planets' normal maps are `assets/convert.py`: slopes of the picture's
  brightness, nothing more. So this is the same relief the globe is lit with.
  **A wide blur (16 texels) smears the real dark regions of Mars**: it has to
  be crater-shadow sized.
- Near ground takes its colour from the reading; far ground (past 25 km) is
  still the raw picture, so it joins the globe.
- The old per-pixel blue tests in the generator and the far-ground shader go
  by the reading; `SeaShare` is no longer called.

**A seventh level** (`kMaxLevels` 7): a kilometre a texel and 1024 km across
on a world large enough (0.45 R at least 512 km). The ground starts to show
from 8% of the radius up (`FadeHi`, was 3%: 510 km on an Earth, was 191).
- The mountain map is 80 x 80 (`kLandMtnN`) with cells as wide as before, so
  a wider top level is covered by more of the same cells.
- The widest level is now built at a kilometre a texel and the old widest is
  its child: ground on large worlds is not the same ground as before this.
- A site is about 24 MB larger, a following one 36.
- `curveDrop` treats site metres as a chord and the generator as a tangent:
  0.3% apart at 512 km. Not a level wider than this without fixing that.

**Checked once, by picture** (the user allowed a few screenshots): the Alaska
spot from 400, 120 and 40 km is sea in all three with the snowy coast in the
same place. Mars and the Moon were not looked at.

**Harness.** `LAND_HOVER=<body> LAND_HOVER_AT=lat,lon,km` parks over that
place looking straight down. It needs `EXPLORE_MODE=1 GALAXY_PREP=1
WIN_FIXED=1` or the scene is not drawn at all (a dark grey frame with only
the interface); `LIVE_SHOT=<frame>` saves the window.

## Measured heights: a pictured planet's ground is its real elevation (2026-12-15)

Asked for by the user: generate planets from a height map, so a crater in
Mars's picture is a crater. Checked by one picture each of Earth (the Alaska
coast is where it was) and Mars (the hollow at 51.0 N 139.1 W is a bowl with a
shaded wall). The Moon's shot was on its night side; Mercury and Venus were not
looked at in the program.

- **`tools/planet_heights.py earth mars moon mercury venus [--normals]`**
  downloads each body's elevation model into `assets/source/<body>/` (ETOPO
  2022, MOLA, LOLA, MESSENGER, Magellan; 1.2 GB) and writes
  `assets/<body>_height.r16`: 16 bytes (`PH16`, width, height, flags; flag 1 =
  heights under 0 are sea), then uint16 metres + 32768, laid out as the
  body's picture. Both directories' outputs are git-ignored: **another machine
  must run the script**, and without the file a planet is made as before.
  `--normals` writes `<body>_normal.png` from the same heights, as steep on
  average as the map it replaces (those five tracked files were replaced).
- **Each picture's layout was found by matching it against the heights**
  (edges and brightness, every shift and both mirrors): Mercury's picture
  starts at 0 and not 180 W (`pic_lon0`), Venus's is the map turned half way
  round (`turned`); the rest start at 180 W. All agree to within a picture
  texel. An automatic two-way test on edges alone picked the wrong roll for the
  Earth once: use the full match. Venus's 8% never measured is filled from
  what is round it. Pillow would hold a float TIFF twice (2 GB): `read_tif`
  reads tiles itself.
- **The program** (`HeightsBeside`, `HeightPatch`, landingMode.cpp): the file
  is found beside the object's `texturePath` and memory-mapped. A site gets a
  1280 x 1280 patch of heights on its region's lattice, one cell = the widest
  level's texel (1 km), its middle snapped to 64 cells and three patches kept
  (`LandInputs::hgt`, `hgtCell`, `hgtO`, `hgtLam`; `uHgt` on unit 12).
- **The widest level IS those heights** (landGenFrag, the `uHgtOn` branch):
  no height function, no made-up ranges, no picture relief, no crest
  give-back, no lift out of the sea. Made-up detail and craters are only the
  sizes finer than twice the patch's cell or the file's texel (`uHgtLam`).
  The mountain map is how rough the measured ground is in each cell.
- **Sea is height under 0** where the file says the body has one (Earth): the
  reading's alpha comes from the heights, so the far ground and the landing
  code agree with the ground.
- Known: a lake above sea level (the Great Lakes) is dry ground painted as
  water; ground uses the data at 1 km even where the file is finer (Mars
  463 m, Mercury 665 m); Mars has air, so its picture's painted shadows are
  not taken out.
- **A planet's picture is loaded MIRRORED east to west** (`loadTexture`'s
  `mirrorU`, since November), so the planet's texture column u is the FILE's
  column 1 - u. `HeightFile::At` takes the planet's u and flips it. The first
  build did not, and put every height on the wrong side of the meridian; the
  Mars crater shot above was taken in that state and only proved that relief
  is drawn. The same wrong assumption was in the latitude and longitude readout
  (east and west swapped since it was added), in `LAND_HOVER_AT` and in the
  sky azimuth's east: all three fixed. The section "Coordinates" above still
  describes the globe as drawn mirrored; it is not. Checked by one shot: the
  cursor at 25 S 133 E is over red land with sea round it.
- **`--picture`** (Earth only so far) writes `assets/earth_hi.tex`: the Blue
  Marble August picture at 16384 x 8192 as DXT1 with its smaller copies,
  85 MB. `LoadPackedPicture` (renderedObject.cpp) loads `<picture>_hi.tex` in
  place of the picture when it is there, mirrors it block by block, and falls
  back to the .jpg without S3TC or past the largest texture size. Git-ignored;
  delete it to have `earth.jpg` back. The encoder is a plain range fit in
  numpy.
- `--normals` writes the relief maps 4096 wide (they were 2048).
- Harness: `LAND_HOVER_FOV=<deg>` widens the hover view (the project's saved
  zoom is 8.4 degrees, 17 km across from 120 km up).

## Ground from space-station height: an eighth level, and what it took to see it (2026-12-15)

Asked for by the user: the ground should be built and shown from 100 to 400 km
up, not from low down, with a wider and cheaper level, and nothing may change
shape on the way down. Checked by three pictures of Kamchatka from 400 to
430 km (straight down and tilted to the horizon). Not flown; Mars, the Moon
and the rest not looked at.

- **An eighth level** (`kMaxLevels` 8): 4 km a texel, 4194 km across, on a
  world with 0.45 R at least 2097 km (the Earth, Venus). `uLC[8]`.
- **Two height patches in one RG32F texture** (`HeightPatch`): R at the widest
  level's cell, G four times finer (`hgtCell2`, `hgtO2`) where the file is that
  fine. The level under the widest takes G in place of its parent's height
  (landGenFrag, blended over 2 to 18 cells from the patch's edge), so the 1 km
  level is the measurement and not the 4 km one drawn out.
- **The fades** (landingMode.cpp): the ground starts to show at 11% of the
  radius (`FadeHi`, 700 km on an Earth) and is all there by 7% (`FadeFull`,
  446 km). `landApproachNear` is the OLD curve (8% to 0.3%) and still drives
  what belongs to being low: the exposure's highlight limit, the dusk dimming,
  `landAeDim`. `CoShare` keeps its old heights.
- **The mesh runs to the horizon** (`1.3 sqrt(up (2R + up)) + 30 km`), and the
  vertex shader puts site metres on the sphere (`dxz *= inversesqrt(1 +
  |dxz|^2 / R^2)`: a site's plane is gnomonic).
- **The ground pass's far distance was a fixed 600 km.** Looking straight down
  from 430 km nothing is further than that; tilted, everything past 600 km of
  view DEPTH was clipped, which showed as land ending in a straight line across
  the screen with sea colour past it. It read as a wrong level or a culled
  block and was neither: the heights printed from the CPU copy were right the
  whole time. The far distance now follows the horizon (reversed-Z float: free).
- **True relief reads as flat from orbit.** Slopes at a kilometre a texel are a
  few percent; the globe's relief map is lit about 38 times steeper than the
  Earth's true slopes at its own texel (8 times on Mars), so the true ground
  looked flatter than the globe it replaced. Far ground is lit steeper than it
  is: by `gLandFast.reliefFar` (4, Quality & Speed -> Ground View -> **Relief
  From Orbit**, not saved) from 150 km off, true inside 20 km, soft-capped.
  Shading only: heights, shadows and snow are the true ones.
- From over 3 km up the near shadow map is not redrawn for swaying crowns
  (6 ms a frame for something that cannot be seen).
- **Measured** (`LAND_TIME=1`, 1280x720, 400 km over Kamchatka, tilted): 36 ms
  a frame for the ground view before that last point: terrain 12, composite 9,
  sky 6, rock shadow 6. Not cheap yet.
- Harness: `LAND_HOVER_TILT=<deg>` lifts the hover view from straight down;
  `LAND_DEBUG=<n>` reaches the terrain shader's debug views in a live run;
  `LAND_FADE_DBG=1` prints the fade. **A hover run's log is only complete with
  `stdbuf -oL`**: cut off by the timeout, it showed the fade stuck at 0.02 when
  it had long reached 1, and an hour went on that.
- Known: the far ground toward the horizon is the picture's colour under thick
  haze and reads pale; a region's G frame is treated as flat, which is 0.2% off
  at 400 km from the site and about 5% at 2000 km (the 4 km level's rim is that
  far out of place against the picture); clouds from this height are the
  volume clouds already (from 1590 km down) and were not changed.

## The ground's levels go to what you look at (2026-12-15)

Asked for by the user ("it's about what you look at not where you are"), from
a shot at 108 km zoomed to 6.6 degrees onto land 400 km off: flat and blurred,
because every level's window was under the camera and out there only the 1 and
4 km levels exist. Built; one check shot, which could not show it (below).

- `LandingSite::Follow` takes the place the view is aimed at (`lookX`, `lookZ`,
  site metres; `LandFollow` works it out from the centre ray, or the limb's
  nearest place when the ray misses) and `lookM`, its distance times
  min(1, tan(fov / 2) / tan(19.25 deg)). A level's window goes there
  (`fol.atLook`) when that place is over 250 of its texels from the camera
  (180 to come back), `lookM` is under 0.8 of the height (1.0 to stay) and
  under 6 x the level's half width. The widest level stays under the camera.
  Standing or low, `lookM` is never under the height, so nothing moves.
- 250 is under the 280 parent texels a level may be from the one it grows from,
  so a level at the look point always has its parent there or covering it.
- In the terrain shader the picture's takeover of the colour and the relief's
  exaggeration go by distance x `uZoomK`, so zoomed-in far ground is the built
  ground with true slopes.
- **The check shot was all haze**: from 102 km, tilted to ground 400 km off,
  land and sea are nearly the same blue. The air is deep (382 km) and a low
  view from 100 km looks through hundreds of kilometres of it. That, more than
  the levels, is what reads as flat from there. Not touched: it is the tuned
  look; thinning it from above the dense air was offered to the user.
- Not done: ground for a world you are not near (zooming in from far off or
  from another planet needs the site centred on the look point).
- Also in this commit's predecessor: the readout by the cursor shows height
  and "globe" / "ground coming in" / "ground"; far ground is read at no more
  than six times a pixel's short side from 20 km off.

## Lakes in even rows on procedural worlds (2026-12-15)

Reported by the user from 22 km over a generated planet. The widest level's
made-up relief is `band()` (landGenFrag) from `uLambda0` down, and its largest
size is one layer of gradient noise: its hollows sit on its own grid, so with
water at that height the lakes stood in rows. The unwrapped branch of `band()`
(the widest level only) now pushes its coordinates about with a wider noise
first, as `ridgeNet` does. Compiled, not looked at. It changes the large shapes
of every world without a height file. The wrapped branch (finer levels) is as
it was: if rows show at a smaller scale, it wants the same.

## Clouds from high up: the globe's cloud is COVER, and the cells are which part of it (2026-12-15)

The user: clouds look fine from space, turn into hard blobby cells with dark
holes as the ground comes in (592 km), stay bad until close to the ground; and
from 150 km they are flat white sheets where a photograph from orbit shows
heaps, towers and shading. Three check shots (300 km over the Coral Sea).

- **Cause of the sheets.** `cloudRise` was `0.45 x cloud + 0.80 x tower -
  0.5 x gap`: wherever the globe had cloud, all of it was cloud, a slab with
  the globe's outline, and the cells only added towers in its thickest part.
  A debug view by height showed it: one low sheet, a few high patches.
- **Now** (landCompositeFrag `cloudForm(wm, near)`; the user's second look:
  the globe at 1410 km is a soft translucent white and the first version at
  351 km was hard opaque cells 64 km wide that replaced its shapes). The
  globe draws its cloud with opacity = `cloudField`. So here it is first a
  thin SHEET whose column is exactly that opaque seen from above (`thin`),
  with the globe's shape and soft edge. Out of the sheet stand heaps where
  the cells are under the globe's value (`p = cover - cells`, height as p
  squared), dense and with billows only by as much as they stand above the
  sheet (`heap`). From over 15% of the radius up there is only the sheet; by
  8% the heaps are all there. By the EYE'S height.
- **Third look, the user: "if it's big in space why can't it be big on the
  ground? Why can't the shape stay?"** The cells are out of the shape
  altogether (`cloudForm` no longer reads them; the map's G is unused). A
  cloud's outline, and where it is thin and deep, is the globe's value alone:
  the sheet, and in its middle (`body`, value 0.30 to 0.75) a deep dense
  cloud whose top is the value squared. Billows add heads to the deep part's
  top only. The points below about heaps and cells describe the build
  before this one.
- **Fourth look: still "so much smaller" low down.** Two causes left after
  the cells went. Billows were +-0.43 of the layer whatever the cloud's
  depth, as tall as the cloud, so they cut it into lumps of the stored
  noise's size (16 km): now 0.7 x the cloud's own depth (`gGrow`). And only
  the middle (value over 0.30) was dense, so the cloud read as its small
  white core in a faint haze: dense from 0.04 to 0.40 now, nearly to its edge.
- **The high thin layer (`cirrusLayer`) is off with the globe's clouds**: a
  flat shell of streaks at 1.09 x the layer's top. Over the sheet it showed
  as dark flat stripes from above, and flying through its height (about
  11.7 km) swapped the view from over it to under it in one frame.
- The cells are 20 km down to 2 km on an Earth (`dk * 320`; they were 64 km
  down), so they are texture inside the globe's shapes.
- **Billows must not cut the sheet** (`gSheet`): it is thin, and they cut it
  into dark rings round every heap and into squares the size of the stored
  noise block (16 km). Seen in a check shot.
- **Shading from above** (`occ` in `cloudLayer`): from over the layer, sky
  light on a cloud face goes down with the cloud between it and the sun, to
  0.3. Without it shaded sides were filled back to white. From under the
  layer nothing changes.
- **Clouds shade far ground and sea** (`cloudShadow`, in `main`): one look at
  the map where the sun's line crosses the low part of the layer, from 3 km
  off, all of it by 30 km, down to 0.36. Near ground is as it was.
- The stored sun block (pass 6) is made with the heaps in (`near` = 1).
- Known: from the ground, where the globe shows thin cloud there is now a
  thin white sheet overhead with heaps in it, where there were separate
  massifs. Not looked at from there. Heaps cast shadows on the sheet, which
  is translucent, so the sea shows darker beside them. Not timed.

## Ground view speed, second round: air looked up, nothing small from high up, far ground cheap (2026-12-15)

Asked for by the user ("smooth as butter", ground to sky at the speed of
flying the universe; no tick boxes this time, they test). Two timed check
runs (`LAND_TIME=1`, 1280x720): 400 km over Kamchatka tilted, 36 -> 18 ms a
frame for the ground view; standing in the Alps at night, 38 ms (terrain
19.8, grass 5.4, trees 4.4, sky 4.3, composite 2.4).

- **The air over the ground is looked up** (`uAirIns`, `uAirTr`, units 22 and
  23; pass 7 of landCompositeFrag; `gLandFast.air`, no UI). Every ground pixel
  marched 20 steps of air at full size. It is smooth across the view and in
  distance, so it is worked out each frame for 64 x 36 directions at 64
  distances (cube-root spaced from `uAirMin`, 0.8 of the height over the ground, out to the horizon: with 32 from zero the user saw rings round the point under the camera from 300 km), 64 small draws,
  and a ground pixel reads it twice. Composite 6 -> 2.4 ms on the ground.
  Both are `sampler3D`: given their units on every use.
- **From high up nothing small is placed or drawn** (`hiA` 3 km: stones, grass,
  the two near shadow maps; `hiB` 12 km: tree scatter, the wide shadow map;
  `hiC` 60 km: trees). A shadow map is emptied once (`ShadowKeep::empty`) and
  its matrix sends every lookup outside it. The near maps were redrawn
  whenever the camera had moved 4 m, which in flight is every frame: 6 ms at
  400 km for shadows of things under a pixel.
- **Ground that is all the planet's picture takes a short way through the
  terrain shader** (`picK >= 1`: 120 km off, or past the built ground): none
  of the materials, small shapes, snow or plants show in it. So that it meets
  the rest without a line, forest's darkening of the sky light and the lunar
  term fade out with `picK` on the ordinary path. Terrain 12 -> 6 ms at 400 km.
- Billows are only on a cloud's deep part: on the thin sheet they stood as
  rows of dots (the stored noise's 16 km repeat), seen in the check shot.
- **What is left, by size**: the terrain shader near the ground (20 ms at
  720p), grass, trees, the half-size sky. Not looked at: the air lookup by
  day from the ground (the ground check shot was at night).

## The ground's buffer is smaller than the view (Ground Size, 2026-12-15)

Ground, stones, trees and grass are drawn into their own buffer at
`gLandFast.groundSize` of the view (0.75; Quality & Speed -> Ground View ->
**Ground Size**, not saved) in the main view's own frames (`f.live`); a
capture draws them at full size. Sky, clouds, air and the final pass are as
they were. `Impl::target(w, h, gw, gh)`: only the three ground textures take
the smaller size.

- The composite enlarges it by hand (`uGScale`): the four texels round a
  pixel, blended only among those of one kind (ground or water, the kind of
  the heaviest), never with the sky's empty texels, whose colour is black and
  whose distance is 1e9. Five `textureGather`s.
- How much of the four is ground (`edge`) blends the result with the sky
  picture, so the outline is soft and not stepped at the buffer's texel.
- One check shot from 9.4 km by day (the air lookup with it): no rings, the
  outline clean. 21 ms a frame there. On foot it was not timed again.
- **The air lookup reads four distances on a smooth curve** (Catmull-Rom
  along the distance, eight texture reads): with straight lines between two,
  the user still saw rings at 64 distances. The eye sees the kink, not the
  error, so more distances could not remove them.
- **Dry grass patches were one layer of noise** (`grassDry`, 60 m cells): all
  one size and evenly spaced, seen by the user from 13 km. Three sizes pushed
  about by a wider noise now. This moves where grass is dry on every world.

## Entering the atmosphere: what the first ground waited for (2026-12-15)

The user: the worst lag is the first entry, when terrain starts generating.
`PERF=1 PERF_HITCH=20` on a hover at 500 km (which begins a site as a descent
does) with `PerfCpu` rows on every one-off step of the ground view
(`job: land: ...`, kept). Found, on the frame the first site is prepared:
**planet reading 1190 ms and height patch 360 ms, both on the main thread**,
then five frames of 150 to 355 ms in the ground view's first draws.

- **The planet's reading and the height patch are worked out on another
  thread** (`PlanetRead::job`, `Kept::job`, `std::async`; landingMode.cpp).
  `gPrepNoWait` (set round the two `PrepareLanding` calls of free flight:
  the first site and `LandFollow`) makes them begin the work, set
  `gPrepPending` and have `PrepareLanding` return false: the caller asks
  again in a moment and nothing counts as failed. Every other caller waits as
  before. Reading back the picture and uploading the result stay on the main
  thread (35 to 50 ms). The patch is also read again every 64 cells of travel
  (64 km on an Earth), which was a 360 ms stop each time.
- **The stored cloud noise is filled when the ground view is warmed up**
  (`Impl::noiseFill`, all 96 slices in `Prewarm`, on entering exploration),
  not eight slices a frame under the first clouds.
- **The weather map is 768 wide (was 2048) and the sun block 256 (was 512)**:
  the size was for the cells, which are no longer read (the map's G is 0 and
  the cells' noise is not worked out). The globe's cloud has nothing finer
  than tens of kilometres. These are redrawn while flying, so it is a
  repeated cost and not only the first one.
- With the view still, a build takes 24 ms of a frame (was 100: ten frames a
  second while hovering over ground being made).
- After: the prepare frame 45 ms; the first frames with the site 240, 105,
  79, 137 ms (were 355, 205, 150, 242). **Still there**: build steps of 25 to
  70 ms (one unit of a build can be longer than its budget), a 57 ms rock
  scatter and a 30 ms ground shadow on a site's first frame, and whatever
  the rest of those first frames is (not split up yet).
- A change to landCompositeFrag costs one 8 s compile on the next approach
  (Mesa's cache), which shows in a hitch log as a single huge frame.
- Also here: the wide tree shadow map's shadows fade out in a round edge
  (`rockShadow`), where its square edge showed from above as a dark square
  of forest.

## Entering the atmosphere, second round: what each first frame waited for (2026-12-15)

Asked for by the user: the lag on first entering the air, as the ground is
made. Found by timing each piece with `glFinish` round it (temporary prints,
removed). Hover at 500 km over the Earth at dusk, 1280x720, `FPS_LOG=1`: frames while the
first site builds 75 to 88 ms with spikes before, about 52 ms (worst 61) now;
steady 33 ms once it stands. Two check shots (dusk, Kamchatka by day).

**Picture fixes found on the way:**
- **Rings round the point under the camera from ~500 km** were the air lookup
  (`uAirIns/uAirTr`) laid out by DISTANCE: from high up every ground pixel is
  at nearly the same distance, so its 64 slices showed as rings. From over the
  ground's highest point (+1 km) the block is laid out by the HEIGHT the ray
  comes down to (`uAirAlt`, 32 slices between `hMin` and `hMax`).
- **The first cloud map of a session was black**: the air lookup's two
  `sampler3D`s sat at unit 0 with a 2D sampler (GL_INVALID_OPERATION, the draw
  dropped). Their units are set before the weather map draw now.
- **Dark grid-aligned boxes in cloud at dusk** were the stored sun block
  (three times coarser than the map). Removed; the two far looks toward the
  sun read the weather map directly (`sunFar`).
- The weather map is kept across site swaps (it is the planet's, not the
  site's).

**One-off costs, each a stop of 20 to 400 ms, and what was done:**
- **A new texture is cleared by the GPU as it is made** (radeonsi), and a site
  is several hundred MB: 200 to 600 ms. Textures the ground lets go are kept
  for the next site (`PoolGive` / `PoolTake` in landing.cpp, up to 450 MB,
  freed in `Destroy`), and the first site's are made a few a frame.
- **Reading the finished levels back from the whole array** made the driver
  lay out all of it: 47 ms. Each level is read into buffers as it is finished
  (`rbBuf`, `rbFence`) and copied out when its fence has passed.
- **The CPU copy (64 MB) was zeroed by `resize`**: a 40 ms stop.
  `CpuH`/`CpuA` use an allocator that does not zero; levels a following site
  did not build are never read (`cpuC` = 1<<28).
- The finish pass is drawn in two halves a frame apart, and its copies each
  in a frame of their own: those steps were 12 to 29 ms.
- **A `glClear` of a large depth texture leaves a fast-clear state whose
  first read is a pass over the whole texture** (22 ms for the three 4096
  shadow maps). From high up the shadow maps are not cleared at all when
  empty, only given a matrix that sends every lookup outside them.
- **Recreating render targets costs ~30 ms on first use**: the ground buffer is
  the same size in sky-only frames as with ground, so the frame ground first
  shows does not make every target again. The sky keep carries across that
  change.
- The second generator program (`aux()`) is linked in `Prewarm`, not in the
  first shadow strip (30 ms).
- Sun shadows are made a quarter of a level a frame (rows, scissored).
- A following site does not build the fine levels the eye is too high for
  (`folEyeM`, `lMin`).
- Tried and no help: drawing a texture once to warm it, a 1 px draw of each
  program, `radeonsi_inline_uniforms=false`.

Still there: `prepare (whole)` 36 to 79 ms on the frame a site is begun (the
planet reading's upload), surface bakes of generated moons at startup (30 to
50 ms a frame, not entry-specific), and while hovering with the view still the
build is given 33 ms a frame on purpose. `LAND_TIME=<ms>` prints a land call
only when it is over that many ms, so its rows are the SLOW frames, not the
typical ones.

## Real galaxies in the Milky Way project (2026-12-20)

Asked for by the user in place of the 2040 generated ones: real objects, real
distances and real sizes. `UniverseRecord::catalog` names a file of galaxies
(`templates/universes/real_galaxies.json`, 2000 of them); empty = generated, as
before. Everything after the list of galaxies (stand-ins, cards, promotion,
contents, overrides) is the same code for both.

- **`tools/real_galaxies.py`** makes the file from OpenNGC (CC-BY-SA-4.0) and
  hand tables for what is near. Order is stable: an override goes by index, so
  add at the end or the user's edits move to other galaxies.
- **`src/galaxyCatalog.cpp`** turns a row into a `GalaxyDesc`: place, size and
  tilt from the row, shape, colour, dust and gas from the Hubble type. The far
  stars go past the catalogue's edge (spirals 1.15, ellipticals 1.4); what is
  SEEN came out right in stills (Andromeda 2.9 degrees, the LMC 10.4).
- Guessed, from the name's hash: which side is near (but Andromeda's), which
  way the arms wind, where a bar points.
- The record's `radiusGly` 0.3 and `galaxyCount` 2000 only set `farRefDist`.
  The furthest galaxy is 487 Mly off; past that there is nothing.
- **`ownLight`**: surface brightness against a large spiral's.
  **`RealDotLight`**: Distant Galaxies' lift is for a deep field, and on real
  galaxies tens of Mly off it made hundreds of blazing dots that pulled the
  exposure down on the Milky Way's band. Both go into the chunk draw and the
  far batch alike.
- **Late types (T >= 8) get one weak arm and no spurs**: spurs all leave an
  arm, so with one arm they drew it as a solid arc.
- **The raytraced dust light kept 1.8 MB for every galaxy over half a pixel**,
  which real ones mostly are: 3.5 GB, killed for memory. Stand-ins under 6 px
  of radius (at 1080p) no longer get one (`dropDustLight`). This holds for
  generated universes too.

## Undo and redo: the scene is compared, edits do not report themselves (2026-12-20)

`src/history.{h,cpp}`, owned by main(). Ctrl+Z, Ctrl+Shift+Z or Ctrl+Y, the
Undo / Redo / History buttons in Controls, and a History panel that draws every
step as a tree. Built and read through; **not run by me.**

- **No edit site knows about it.** On the first sign of input
  (`Renderer::UiPoked`) the scene is described; once nothing is held and three
  frames have passed it is described again, and what differs is the step. One
  slider drag or one text field is one step. So **a new setting or property is
  covered as soon as it is in the project file**: objects and settings are
  compared as the JSON the file holds (`ObjectToJson`, `SettingsToJson`,
  projectJson.h). `EditHistory::Impl::Write` must be able to put a new OBJECT
  key back; a new CLOUD property needs a line in `CloudState`, `EachField`,
  `Read` and `Write` (clouds are a plain struct because there are 2000 of them).
- **What the physics or the playhead did is not an edit**: positions are ignored
  when a body's recorded frame changed in between, and poses of things with
  keyframes when the playhead moved.
- **Whatever removes a body or cloud must hand it to `history.Bury`** (all in
  main.cpp's callbacks). It is kept whole and put back at its old place.
  Anything erased without it cannot be brought back.
- An edit after an undo starts a new branch; redo takes the branch last been on.
  400 steps are kept. Opening a project starts the history again.
- A generated body's place and name are undone through `universeBodyEdits`: the
  edit list is put back and its pool slot freed, so the pool fills it again.
- Not covered: the camera's own movement, which view is up, recorded simulation
  frames (changing the time step or Clear drops them for good), the text editor
  (it has its own undo). Nothing is undone while standing on a world or while
  recording. While flying in exploration nothing is compared, so it costs
  nothing there.
- `Renderer::UiPoked` gives one answer a frame now, whoever asks.
- The settings are read and written by `readSettingsFromRenderer` and
  `applyLookToRenderer` (main.cpp), shared with save and load: a new look
  setting goes in both, as before.

## The gizmo's centre ball is SIZE (2026-12-20)

Asked for by the user in place of the free move. Right or up grows, left or down
shrinks, by the same share a pixel at any size. Scene cameras have no ball.
Built and read through; **not run by me.**

- **Handles have a fixed order where they overlap**: ball, then arrows, then
  rings. By nearest, an arrow always won: all three start at the ball's centre.
- **Bodies**: `visualRadius` (a hole's `schwarzschildRadius` too). A generated
  body's size is kept as an edit (`UniBodyEdit::size`), the inspector's Size
  field included, and undone through the edit list like its place and name.
- **Clouds**: `CloudObject::Resize(k)` -> `RenderedObject::Rescale`. Everything
  that is a length goes by k, **the frozen star identities and their spacing
  among them** (read back, scaled, sent again): re-freezing instead would
  reshuffle a simulated cloud's colours and dust. A new length kept per cloud
  needs a line there. The recording is cleared.
- **Speeds**: a generated galaxy keeps its rotation speed, any other cloud's go
  by 1/sqrt(k), which is the rule its saved `scale` is loaded by.
- **Saved** as `scale`: on a formation cloud, and on a universe galaxy's
  override (times its recipe's radius). A cloud saved with its exact particles
  saves 1, or it would be scaled twice.
- What a galaxy contains follows `galaxyDesc.radius`: caches of its stars and
  clusters are keyed on it. The ring round a hole stays the hole's size.

## Play is ONE state for the editor and exploration (2026-12-20)

Paused, the direction, the step, Playback, the playhead and the date are shared:
switching view changes none of them. Built and read through; **not run by me.**

- **What a change of step does belongs to the view it is made in.** The editor
  (`clearSimulation`) rewinds to where the recording began. Exploration
  (`ForgetRecording`) drops the recording, carries on from where things are and
  makes that the new beginning, so a later reset in the editor comes back there.
- **Both take steps by real time** (`ComputeFrameAdvance`: Playback x 60 ticks a
  second). Only an editor recording and `--compare` (`fixedTick`) take a set
  number a frame. It runs at the top of the frame, right before `PaceSim`: run
  later it overwrote what PaceSim had decided, and bodies ran ahead of a galaxy
  whose step was still being made in parts.
- **`exploreRate` is read off the step, never the other way round**, but for the
  arrows and a trip. A trip still sets the pace of where it goes. Coming from
  the editor (`exploreKeepPace`) the nearest body is locked WITHOUT its pace,
  and not one that goes round in under a hundred frames: the camera would be
  whirled round with it. A world just loaded is `EnterExploration(true)`.
- **`StepPlayhead` is called by both views**, once a frame after the stepping.
- **A body's recorded frame holds its velocity too.** With the place alone, a
  change of step while rewound went on from an old place at the newest speed.
  `headVelocity` is put back when playback catches up, and regimes are not
  re-picked while replaying (dynamics.cpp).
- `GoToFrame` is the one way to jump to a frame: the date goes with it.
- Played back to the first frame, play stops and is set to go forward.
- Exploration: p plays and pauses, P (Shift) turns time round.
- **The pace a lock sets is held down so nothing near the body jumps**
  (`SetExploreLock`): a body within 30 of its radii and closing on it goes at
  most a twentieth of the gap a step. Without it, opening impacts_moon in
  exploration took the Moon's pace (hours a step) and the asteroids, at 15 km/s,
  were gone in one step.
- Leaving exploration while it plays a generated galaxy leaves that galaxy
  simulating in the editor, as an ordinary one.

## The reference frame: one thing the camera goes along with (2026-12-20)

Asked for by the user: exploration's lock, in the editor too. Built and read
through; **not looked at by me.**

- **There is one, and it is the exploration lock**: a body (`exploreLockObj`) or
  a cloud (`FrameCloud()`: `explorePlayCloud` while `exploreGalaxyView`), never
  both. Switching view keeps it. Exploration sets it by what you travel to; in
  the editor it is the Reference frame tick box (inspector, and the menu of a
  row or a right click), through `SetReferenceFrame`, which leaves the pace alone.
- **In the editor only TIME carries the camera** (`byTime` in
  `ApplyExploreLock`): playing, scrubbing, a reset. Moved by hand, by undo or by
  Bring to me, the thing moves away from you. A camera on its keyframes is not
  carried (`frameCamKeyed`).
- Low over the ground of the frame's world the camera turns with it in the editor
  too (`landFreeCarryObj`); over any other world it does not.
- Anything erased from the bodies or clouds must call `FrameListErased`; a rename
  must set the kept name, which is how a recycled slot is told from the thing.
- A generated system stays loaded while it holds the frame, and it is the one
  that plays.
- Green = the frame, everywhere: `FrameDot` (editor), `frameKey` (labels).
- It is not saved in a project.

## The Milky Way's real stars move (2026-12-20)

229 stars in milky_way.json had no speed and no physics, so Sol flew off from
its own sky. They are simulated now, with measured motions from the HYG
catalogue (proper motion and radial velocity; CC BY-SA), added to Sol's.

- The scene's axes are the galactic ones exactly (centre -Z, rotation +X, north
  -Y), and Sol's speed is along the real direction, so real motions go in as
  they are. The catalogue's (equatorial) axes were fitted to 0.0001 degrees.
- Past 500 pc a star is held within 60 km/s of the galaxy's rotation at its
  place: distance errors make nonsense speeds. 34 with no measurement have the
  rotation alone. Companions take their primary's motion. S2 is on its real
  orbit's shape round the central hole.
- **Never give a near star exactly Sol's speed**: at rest beside the Sun it
  falls into it.
- Their mass is a stand-in (1e-9): `catalogueStar()` keeps them from pulling on
  anything, from being anyone's parent, and off the step slider's marks.
- One headless run of 5 Myr: Sol and Sirius 3 500 ly on and still neighbours,
  no star thrown out, Earth at 1 AU.

## A jump in time carries the camera at once (2026-12-20)

`CarryCameraOverJump`, called by `GoToFrame` and by the reset. Scrubbing moved the
bodies at once and the camera on the next frame, which first asked what world it
was low over, found none (the Earth goes 100 000 km an hour) and never turned with
it: another place on the ground, at another height. Anything new that puts bodies
to another recorded moment must call it. `spinRad` counts whole turns, so a jump
undoes exactly what playing added up to.

## The ground is solid in the editor, and the view is free until you touch it (2026-12-20)

- `solid` in `StepLandFree`: the floor, the hold while ground loads and the speed
  by height hold in the editor too; only the handover to the ground view
  (`act`) is exploration's. With ground there, the sphere is not a floor in the
  editor: ground can lie below it.
- Flying in the ground view, mouse and , . turn the view as in space at any
  height, upside down included. Standing levels it out. Space and Shift are as
  before (straight up and down near the ground).

## Camera keys belong to what they were placed beside (2026-12-20)

Asked for by the user: keys placed on or near a planet that moves must play
near it. `CameraKeyframe::tie` / `rel`; freecam and scene cameras.

- A key is tied when it is captured: to the reference frame, or with none to the
  moving body largest in the sky within 20 of its radii (`TieKeyframe`). Keys
  without a tie, old projects' among them, play as they did.
- **Playback places the keys first and interpolates after** (`ResolveKeyframes`):
  each key goes where its thing is NOW, measured from that thing, and the one
  evaluator runs through those. So a path keeps its shape round a moving planet,
  and one from a planet to another goes over from the one to the other.
- Captured low over the ground (`GroundShare` >= 0.5) a key is kept along the
  body's own axes, aim included, and turns with it. Between two keys at one world
  with one of them like that, the distance from its middle is interpolated too:
  the straight line went through the planet.
- The camera is posed before the frame (scene scale) and again once the bodies
  have been stepped (`PoseKeyedCamera`), or it is a step behind.
- Playing a lane with ties sets the reference frame to the nearest key's thing,
  so the camera goes on with it past the last key.
- **Exploration plays them too**, by the same rule as the editor: while time plays
  and the playhead is between the first key and the last, they have the camera.
  Play takes you off the ground (`HandleLandRequest`), the ground view does not
  take the camera meanwhile (`act` in `StepLandFree`), and a project with keys
  keeps its own step when play first locks a body.
- **A body turns at its real rate whatever the step** (the old limit of 0.12 rad a
  frame is gone, 2026-12-20; weather drift still has it). The pace set on
  focusing a body is slow enough to follow it.
- **A body's spin is recorded with each step** (beside place and velocity) and
  saved (`spin`), so scrubbing, rewinding and replaying bring back the same side
  to the sun. It used to only ever go on turning. A body that is not simulated
  has no recording and is turned by what the playhead moved. Undo ignores it.
  Its weather's drift (`cloudPhase`) goes the same way. Star clouds have always
  recorded every star's place and velocity.
- Saved as `with` on the key, by name and which of that name; a thing that is gone
  leaves the key at its place in the scene. A cloud's is its origin, not its
  drift under another cloud's pull.
- Checked headless: Earth 2.4 AU on, the camera on the path round it exactly.

## The timeline is shown in exploration while time plays (2026-12-20)

`DrawExplorePlayPanel` (renderer.cpp): drawn on the background list, so it takes
no click. Rows are the lanes the editor has, at most six, ones with keys first.
Its ruler is its own (`span`, doubling) and leaves the editor's zoom alone.
`explorePanelTop` is for text that must stay above it. Ctrl flies 6 times as fast
in space too (`kFlyBoost`, shared with the ground view's flying).

## The editor's panels float over the scene, on an invisible grid (2026-12-20)

`LayoutFloatingPanels` (renderer.cpp) places every panel every frame.

- **A place is a share of the window** (`FloatPanel::u`, `KeepPanelShares`), so it
  scales with the window, and two panels side by side share one number with the gap
  kept between them. A dragged panel snaps to borders and to the others
  (`SnapPanel`); resizing one takes along whatever ends on the same line
  (`MovePanelLine`).
- **Every tab can be pulled out and dropped into any panel** (`kTabs`, `tabPanel`).
  Pulled out, it is a new panel (ids past `kPanCount`). Controls and Viewport are
  plain windows and take no tabs. A new tab needs a row in `kTabs`, a slot in
  `tabPanel`, and `PanelTabClass()` before its Begin.
- **A panel is the same size whichever tab is open.** Only its default height asks
  its home window (`wantH`: Timeline, Scene, Cinematic View); a tab must not set it.
- Saved in settings.json (`layout`). Reset Layout forgets it.
- **The Scene list is only its search box** until the mouse is over it or something
  is searched for (`StepSceneOpen`, `sceneOpenT`), and only while it has its panel
  to itself. Shut, the list is not made at all. A menu that belongs to the list
  must be named there, or the list shuts under it. Open, it is as tall as its rows
  (`sceneNeedH`), at most its place, and then says how many more there are.
- **The Scene list is ONE list in one order** (`Entry`, `before`). It was blocks,
  each sorted by itself, so the Moon came after 2000 galaxies. Bodies of the galaxy
  the camera is in are listed on their own; a galaxy far off keeps its own.
- **Show planets (or stars, holes, nebulae) lists every one the universe has**
  (`all`, about 47 000 planets), not just what is loaded. Its order is kept and only
  the rows in view are made. The list's wheel glide and scroll bar are its own.
- **A picked galaxy opens into groups by kind** (`contentGroups`), the kinds it has
  only. One of the user's own clouds holds the user's own bodies inside its bounds
  (`homeOf`), and has no arrow with none. The universe picked: its galaxies by type.
- **Coming in**, the panels are laid out for 5 frames out of sight (`panelSettle`),
  until each knows its height, then slide in. Leaving, plain boxes slide out
  (`DrawPanelsLeaving`).
- **Minimised** (`MinimisePanel`, `DrawFoldedPanels`), a panel is a name tag at the
  nearest border. The panel itself is still drawn, far off screen, because the
  timeline steps the playhead while it draws; `fold` runs the animation.
- A host window is drawn in NewFrame, one frame after a node is placed, so a node
  is never given a place while the mouse holds it.
- **The harness still has the docked layout** (`PanelsFloat()`, off without an ini
  file): its viewport height feeds the star budget.

## Planets come apart: Simulate collision (2026-12-20)

`src/collision.{h,cpp}`, `collisionVert/Frag.glsl`. Two planets with the box
ticked become particles when they meet. Test scene: `projects/collision.json`.

- **Smoothed particles on CPU threads**, a few recorded frames ahead of the one
  shown, so a frame never waits; time goes slower when they cannot keep up
  (`collision::Pace`). Gravity and neighbours both come from `Octree::buildBuckets`.
- **Units are the larger planet's** (radius, mass, G = 1), about the pair's centre
  of mass, so floats are enough anywhere.
- The three inner loops are written for AVX2 by hand. Left to the compiler the
  gravity one was not vectorised at all, and a step took 22 ms in place of 8.
- **The matter is drawn as ONE surface, not as particles** (`DrawCollision`): a
  first pass writes the front depth set a little back, a second adds up colour,
  normal and heat of everything in front of that, and `collisionLayFrag.glsl`
  lights the sum and lays it on the scene, with depth. At 2/3 of the view's size:
  at 3/4 and over it fell to about 50 fps. Drawn one by one they read as balls at
  any particle count.
- A piece reads its planet's own picture where it came from, so a planet that is
  not torn looks as it did. Its turn needs 15 bits a part: at 8 the edge had specks.
- **What is drawn is the mean over a particle's neighbours** (`us`, `bs`, `cs`:
  heat, damage, cracks). A particle's own values show as discs.
- Torn matter is cut by noise of set sizes on the planet, not of the piece's size,
  and throws off dust from its first moment; pieces are drawn out along the flow
  (`axis`, `longer`). Dust that only came with thinness read as big balls turning
  into smaller ones.
- **Shock, two things.** In the particles (`sh`; `ss` is what is drawn) it only
  heats: matter just struck glows white. The FRONT that runs over the ground is
  drawn from where and when the planets met (`Pair::keep`: `metAt` in each
  planet's own axes, `metT`; every recorded frame has its time, so it scrubs and
  reverses), at about the speed it has in the simulation
  (`collision_shock.glsl`, `Pair::front`). Drawn from the particles it came out
  as blotches their size.
- **At this size planets splash, they do not crack**: a crust is under 1% of the
  radius. The glowing cracks tried first were contour lines of smooth noise and
  read as neon worms. Now: white contact line and glare, the front as a lifted
  wall with spray over sea and dust over land, bare shattered ground behind it
  (grainy close up), then molten. Cracks and chunks would suit
  small bodies; not built.
- **Detail of the ground is drawn once, in the lay pass**, from a third picture
  that holds where in its planet each pixel came from (`outPlace`: +4 in x and a
  minus on the unbroken share for the second planet). Unbroken ground reads the
  planet's own picture there, as sharp as the view.
- **Nothing is drawn on torn matter by that place.** It stretches, and noise on
  it smeared into worms and "cracks that move like liquid" (tried three ways).
  Its grain is the BITS: specks that ride on particles, each with its own heat,
  drawn once at full size straight into the scene (`uMode` 4). Between them
  torn matter is blurred together in the lay pass, and the mist (`uMode` 2) has
  wisps in it.
- **Anything chosen by a count or a threshold pops.** Which particles carry mist
  is fixed for a run (`hazeOf`), bits start from nothing, a piece nearing the
  front fades in, and the small picture's size moves in steps.
- **The summed picture shrinks when pieces are large in the view** (`share`),
  never so far that a piece is under about 20 pixels (spray went blocky), and
  the small second view uses the main one's when it has the same camera (to
  within a pixel of shape: an exact test never matched at full size).
- **The inside is drawn too**, pulled inward and set back behind the surface (piece
  63). Pieces go nearest first, so hidden ones are thrown out before their shader. With the surface alone, a gap in stretched ground showed the glowing far
  side of the planet as blocks of bright pixels.
- **The picture has its own clock** (`Pair::part`, `rate`, set in `Pace`): it is
  drawn between two recorded frames (`WasBuf`, `NowBuf`, `uMixT`), and slows by
  degrees as the worker falls behind. The worker makes about one step every two
  frames here, so whole steps were stop, go, stop, go. `--compare` takes a set
  number of steps and shows none of this: look with `EXPLORE_MODE=1`.
- **Struck ground and torn matter have one colour**; the ground's detail only
  makes it lighter and darker. With a colour each, every border between them
  was a hard line, whatever was blurred.
- **Dark round holes in torn matter were FACING, not gaps**: pieces churned up from
  inside, lining a dent, or tipped over while still lit as the ground they were.
  Near the planet a piece that does not know which way is out faces away from its
  middle (`uHeart`, `vOut`).
- **Haze stands for matter too fine to draw** (`uMode` 2, pieces 1 and 2 of the mist
  list): one puff along each loose piece's flight, one rising off torn ground, warm
  with its heat. How much of a puff is hidden is worked out per PUFF in the vertex
  shader: cut pixel by pixel, every flake in front was a hard dark hole in it.
- **Under the crust a planet is already molten, and tearing UNCOVERS it**
  (`collision_inner.glsl`): drawn heat by how deep in its planet matter came from,
  not added to the physics. The crust goes in patches of noise fixed in the planet,
  opening with the damage. `innerHeat` on the body ("Molten inside"), -1 = by size
  and density (`collision::InnerHeat`), 0 for gas giants.
- **Torn surface and dust are meant to be hard to tell apart**: haze of the ground's
  own colour lies on it (mist piece 3), and its edge against the sky thins out in the
  lay pass. Colour runs red, orange, yellow, white by heat (`glow`), and the heat
  itself varies over wide stretches fixed in the planet. List codes are particle*64 +
  piece (63 = inside).
- A gap with matter on both sides is closed in the lay pass. Widening the pieces
  instead made the whole planet pebbly.
- The particle count is read when a collision is prepared: changed before contact
  it is prepared again, changed during one it waits for the next.
- Outside the pair, the centre of mass goes by everything else's gravity
  (`PhysicsObject::Update`, `collCom`); where each planet is from there, its
  particles say. Frames are recorded, so scrubbing and reset work as for any body.
- **The time step is the user's and is never changed** (2026-12-22, at the
  user's word; it used to come down by itself before a collision). The worker
  divides each recorded step as finely as the physics needs. A step that would
  carry two planets past each other begins the collision from where they are.
- Not there yet: more than two bodies, the raytracer.
- **A planet in pieces cannot be landed on** (`CanLand`), so it has no ground
  sky either (`skyBand` goes by `CanLand`). Standing on one when it starts to
  come apart puts you back where you came down from at once (`StepLanding`).
- **Its air shell dims nothing behind it** while it is in pieces (alpha 0 in
  atmosphereFrag): the fire is in and past the air, and a sphere's limb, where
  the path through it is longest, drew a dark ring across the fire.
- **Rings** (`Sph::rp`, `Pair::sheets`, `DrawCollisionRings`, ringSheetVert.glsl):
  each ring is a sheet of about 12 000 points shared by area, on circular
  orbits round its planet, pulled by the same tree as the matter and weighing
  nothing. Closer to matter than 0.7 of a particle's spacing, a point has run
  into it and is gone. Recorded per frame as int16 within 12 radii of the
  centre of mass. Drawn with the ring's own fragment shader: each point keeps
  how far across the ring it began (`u`), so gaps and ringlets ride with the
  matter; stretched, it is thinner (`vThin`), and stretched or turned out of
  its plane it stops thickening edge on (`vFlat`, else torn scraps read as
  blades). A dead point is drawn where its living neighbours are, or the
  sheet stretched out to where it died. Before contact it is the ordinary ring.
- **At true brightness the rings are invisible during the fire**: lit by the
  Sun they are millions of times dimmer than the glow, and the exposure
  follows the glow. Hot Matter turned far down shows them.
- **The air** (`collision::AirOf`, `airShock` in atmosphereFrag; the shell is
  drawn round the planet's matter as it moves): a thin layer of plasma at
  about 11 000 K in front of the incoming planet (from before the rocks
  touch), the air blown off over where they met, and a blast running round
  the planet faster than the ground's shock, hot behind it and cooling. Glow
  by the same black-body law as rock, times an emissivity (cool air hardly
  shines), violet-white past 5 500 K. Hot Matter scales it too. **The shell
  fades out** as the planet tears and once the blast has passed (`since`
  1.5 to 4): a sphere of air over matter that is no longer a sphere drew as a
  black circle in the fire. The plasma must be a thin band round the other
  planet's surface; filling its inside drew faceted blocks.
- **Outlines are enlarged along a curve** (cubic B-spline over 4 x 4 texels of the
  small picture: the coverage at the edge against the sky, and colour and facing
  where a near piece lies over matter further back). Enlarged texel by texel the
  summed picture showed its own texels as stair-steps.
- **Against the sky, torn ground frays into dust** by how much of the sky is round
  a pixel, read from a half-size picture of what is matter and how far off
  (`far`, made after the sum, with mips; `uStage` 2). It also tells the melt
  which neighbours lie well in front or behind.
- **A surface piece is cut flat on its outer side** (`vTop`) once struck ground is
  exposed: round tops read as balls standing on the surface. The relief map is
  off on ground the shock has broken (old mountains showed through).
- **A flying haze puff on its own is a long faint streak**: a soft round one in
  black sky read as a dot. Haze along flight and dust lying on ground go by how
  crowded the matter is.
- A piece the camera is inside is not drawn (it showed as a flat slab hiding
  everything). Deep inside pieces are kept only near the camera.
- Still seen: a few thin crisp slivers at the limb where the shock was weak.
- **Hot matter is as bright as in life** (`glowLight` in collision_light.glsl):
  a black body's visible light against sunlit white ground (= 1) is
  4.8e6 exp(-25924 / T): 11 at 2000 K, 850 at 3000 K, 60 000 at the Sun's
  surface. Held under 2e4 so 16-bit pictures cannot overflow. The plain auto
  exposure does the rest, and the blinding moment is the exposure not yet
  caught up. **Do not soften the exposure for it**: the user asked for that
  explicitly. Light & Exposure -> Advanced -> **Hot Matter** (`hotMatterStops`,
  saved, 0 = true) moves the glow and the light it casts together.
- The drawn Sun is a look, about 3 to 6 x a sunlit planet, so a collision
  outshines it on screen.
- **It is a light** (`Pair::shine`, worked out per recorded frame on the
  worker: every exposed bit's area x that black-body term, plus the contact
  patch at 5900 K fading over the first moments). In Sun units: about 1e-6
  early, 1e-5 once molten. Other bodies get it as a star (main.cpp, ranked by
  colour / d^2, never on the colliding pair); the pair's own matter gets it as
  eight lamps where the glowing patches are, each as wide as its patch, plus
  one for the flash (`Shine`, k-means on the worker started from the last
  frame's lamps; `glowOn`, `glowAll`, `uGlowAt[9]`). One lamp at the middle of
  the glow sat in the gap between the planets and lit nothing beside the edge.
- **The faces going dark next to the flash is right**: the line is thousands
  of times brighter than ground it lights. The meter shows the brightest thing
  and lets the rest fade, as for stars, planets and galaxies (the user's call,
  2026-12-20: keep the highlight meter as it is for self-lit matter).

## A small body striking a planet: a crater, not particles (impact.cpp, 2026-12-20)

Under `kImpactRatio` (0.15) of the other's radius a ticked body does not come
apart with it: with 10 000 particles shared by volume an asteroid got a handful
or none. `collision::Pace` hands such a pair to `ImpactPace`. Test scene:
`/tmp/claude-1000/s/053531018786/scratchpad/impact.json` (not kept: Earth and a
50 km asteroid at 20 km/s; 720 km crater, 3e26 J).

- **Scaling laws** (Collins, Melosh and Marcus 2005): transient and final
  crater from size, speed, angle, both densities and the planet's gravity;
  simple or complex past 3.2 km x 9.81/g; time to open 0.8 sqrt(D/g). The step
  is left as the user set it.
- **At contact** the impactor's momentum goes into the planet and it is part of
  it from that recorded step (`absorbedInto`, `absorbedStep`; `inertSlot()` is
  true from there, so it is not drawn, felt or stepped, and scrubbing back
  before it shows it again). `CarryOn` drops impacts not yet reached; a reset,
  a project load and a delete forget them all (`ForgetImpacts`: they hold
  indices). Not saved in a project.
- **(Replaced 2026-12-24, see "Impacts rebuilt" below.)** Thrown-out rock and vapour (14 000 + 2 500 points) were on Kepler orbits
  round the planet's middle, worked out once in double (Housen and Holsapple:
  faster and earlier near the middle, about 45 degrees, more downrange when
  oblique) and solved in the vertex shader (impactVert.glsl), so a frame is a
  function of the clock alone. Lit by the planet's lights with its shadow,
  glowing by heat, heated again coming down through the air.
- **The crater** is drawn by the planet shader (impact_crater.glsl, up to four:
  `craterN/A/B/C` on RenderedObject, uploaded every draw like the ring count):
  bowl, rim, flat floor and peak when complex, blanket and rays, slope into
  the normal, the melt floor and blanket glowing as they cool. It grows over
  the time to open.
- **The fireball is a light** at the true black-body brightness, on the planet
  struck too (main.cpp, after the collision glow), and the air gets the
  collision's shock kept near the crater (`uCollP`: plasma band, heat, reach;
  -1 plasma = a planet collision, which is unchanged).
- `collision::Dress` sets all of this up once a frame, before the light list.
- Seen in two runs (far, and zoomed on the site): flash, the exposure pulled
  down, the spray, then a glowing crater cooling. 60 to 78 fps. Not looked at:
  the ground view over a crater (no hollow in the landing ground yet), an
  airless world, a grazing hit.


### Through the air first: meteors, airbursts, and what is left at the ground (2026-12-22)

On a world with air (`airDensity` on the body, kg/m^3 at the ground, -1 =
the Earth's 1.225; slider "Air at the ground" under Simulate collision) a small
body is caught at the top of the air (12 scale heights, H = 7.2 km x 9.81/g)
and its fall is worked out ONCE (`fallThrough`, impact.cpp): drag, ablation
(Ceplecha, sigma 1.4e-8 s^2/m^2), break-up when the air's pressure beats its
strength (Collins: 10^(2.107 + 0.0624 sqrt(rho)) Pa), then a pancake that
spreads to 7 times its width. Iron ablates a fifth as much and spreads to 4
(fitted to Meteor Crater: 12.6 km/s at the ground, a 1.18 km crater; the
real one is 1.2 km). Checked: Chelyabinsk brightest at 34 km (measured 30),
Tunguska at 12 km (5 to 10), a 1 m stone stops at 38 km.

- Stopped in the air: a meteor, or past 4e13 J an airburst with the blast
  in the air (`e.burst`). Reaches the ground over 2 km/s: a crater from what
  is left (`modelFor` takes the leftover mass and speed). Hardly touched (90%
  of speed and mass left): the body flies on, drawn, with a trail only.
- A tenth of the energy left in the air is light, as a light like the
  fireball's, at the head (`Entry::Ls`, smoothed as the wake glows on).
- **The trail** (trailVert/Frag.glsl, `buildTrail`): 2000 glow points by
  time and 2000 dust points by length, every one a function of the clock.
  Glow radiance = power / (4 pi s^2 1361), against sunlit white. Dust is the
  mass that boiled off, tau = 100 m^2/kg x mass / area, lit by the Sun and
  spreading for an hour. Stored in the planet's own axes, so it turns with it.
- **A light next to dust must be floored at the dust's size** (also in
  impactVert): without it the dust at the light's own place came out ~1e30
  and held the exposure down for minutes.
- **A sprite over 400 px gives up coverage by the area it lost** (both
  shaders). Capped at full strength, a 50 km impact's vapour plume around the
  camera was thousands of capped sprites in one flat disc.
- The step is left alone (it used to come down to a three-hundredth of the
  time through the air): entry and contact are found within a step exactly.
- Projects: `projects/impacts.json` (Earth: 1 m, 19 m at 18 degrees, 60 m,
  50 m iron, 2 km, 50 km, 25 s apart, right to left across the view) and
  `projects/impacts_moon.json` (the same bodies, no air: all craters).
  Made by a script not kept; at 0.02 s a step and Playback 4, about real time.
- Not looked at closely: each trail at its own moment (the harness runs the
  clock unevenly); the flashes darken the Earth for seconds, by the meter.

### Hot Matter Range, and the air goes WITH the ground's shock (2026-12-22)

- **Hot Matter Range** (`hotMatterRange`, Light & Exposure -> Advanced, saved,
  1 = true): a brightness against sunlit white above 1 is raised to the power
  `range`, so white-hot rock comes down most and dim red not at all. Every glow
  site does it (`hotSqueeze` in collision_light.glsl, impactVert, trailVert,
  impact_crater via `uCraterC.w`, atmosphereFrag's `airGlow`), and so does the
  light the matter casts (`collision::HotSqueezeShare`: lamps carry the mean
  brightness of their matter, `Shine::white`; the flash, the fireball, the
  meteor head). A new glow site needs it too.
- **A planet's air in a collision rides the ground's own shock front**
  (atmosphereFrag, `uCollP.y < 0`): same start, straight distance through the
  planet, `rate` = `Pair::front(k)`. As the wall passes the air flares, stops
  being a blue sky, and is thrown off behind it. It used to be a separate blast
  1.6 times faster, glowing for minutes behind: a sphere of the planet's old
  shape standing over matter that had torn out from under it, the thing the
  user kept seeing. Timed fades were tried and rejected ("not timed together,
  actually with it"). Impacts keep their own blast near the crater.
- **Check a collision right after contact, not long after**: the first headless
  check looked minutes past it, where the shell had already gone, and wrongly
  reported nothing was there.

## Rings respond to what passes by, and a ring sheet is joined by where its points ARE (2026-12-22)

**A planet's rings become points when something raises a tide on them**
(`src/ringDyn.{h,cpp}`, `rings::Step` once a frame before `collision::Dress`).
Only planets with Simulate collision ticked. Trigger: a body's tide across the
ring's outer edge, 2 (m/M)(r/d)^3, over 1e-4, from the newest recorded step.
Then about 12 000 points laid out as the drawn ring, on circular orbits with
J2 (from the spin: 0.12 w^2 R^3 / GM, Saturn 0.0168, real 0.0163), pulled by
every body near enough (direct minus indirect term), leapfrog, one recorded
record per planet step. Drawn by the collision's sheet shader
(`Renderer::DrawRingSheets`); a collision that follows takes the points over
as they are (`rings::Take` in collision.cpp). Dropped when the planet's
recording is cleared back past where they began, so a reset gives the drawn
ring back.

- **True sizes are small.** An Earth-mass body at 3.5 Saturn radii moves the
  ring 0.025 radii in and 0.011 out of the plane: under a pixel. The test
  project `projects/ring_flyby.json` uses a 10-Earth-mass body at 3.2 radii
  (0.2 radii out of the plane, visible). Saturn is at rest in it: at its real
  orbital speed it leaves the saved camera in the time of the pass.
- Not on a worker thread: the step is cheap at the time steps the trigger
  accepts (it refuses a step that would need over 400 substeps).
- Exploration's change of step (`ForgetRecording`) drops the points: the ring
  goes back to its drawn shape there.

**Joined by where the points started, a ring sheet wound itself up.** Inner
rows orbit faster, so after a few orbits each triangle reached round the ring
and every pixel was covered dozens of times: a flat opaque sheet with no gaps.
That was the bright white wedge in collisions. `rings::RowShifts` measures how
far each row has slid round against the first (circular mean over its points),
and ringSheetVert builds its triangles from the vertex number and looks
neighbours up through that shift (`rShift`, binding 17, `uRow0`). Both draws
use it; there is no index buffer any more. Stretch is still measured against
the point's own starting neighbours.

**Ring light.** Measured on Saturn in milky_way at 8 degrees phase: B ring 0.87
to 0.96 of the disc's median, which is what real photometry says, so the
reflectance was left alone (an opposition surge would only show within a few
degrees). Added: **planetshine** in ringFrag, the planet as a Lambert sphere of
albedo 0.45 by phase. Its middle is in the ring's plane, so a point source there
lights nothing; the light comes from the half disc above (and below) the plane,
as from a height of 0.21 x its angular radius, on both faces. About +5% on
Saturn's inner ring by day; it is what lights the night side.

## What a collision throws out falls back as a blanket (2026-12-22)

`Pair::fallout` (collision.cpp, on the worker, every recorded frame). A torn
particle that has been over 1.25 radii from both planets and comes within 1.06
of one has LANDED. Where on that planet is said by the starting places
(`Origin::p`) of the unbroken surface particles within 3 spacings of it, so the
spot is in the planet's own axes whatever its spin or squeeze. Its mass is laid
on a 128 x 64 map per planet: a third round where it came down (1.5 spacings
wide), two thirds spread wide (0.7 rad), standing for the fine matter the vapour
carries. One SPH particle is hundreds of km; the blanket is what it stands for.
Each cell keeps kg a steradian, heat (at least 900 K on landing, then cooling as
exposed rock does, slower the thicker it lies) and how much came from the other
planet. Recorded per frame (`blankRecs`, RGBA16, log thickness) and restored by
`CarryOn`, so scrubbing and going on from a rewind work.

- The lay pass (`uBlank0/1`, units 10 and 11, mixed by `uBlankMix`) tints the
  unbroken ground toward the rock of where it came from (`Pair::rock`: the
  picture's mean colour, basalt for a world whose mean is blue), keeping the
  ground's own light and dark, at most 85%. It adds NO glow. The first version
  replaced the colour and glowed by the map's heat: on a wrecked planet that
  was one flat smooth red sheet over everything (the map is ~300 km a cell),
  with black holes where a noise threshold left it thin. Sea under hot ground
  goes white as steam. The worker still records the coat's heat; nothing reads
  it now.
- Torn sea floor is rock now (collisionFrag): torn Earth matter used to keep
  the ocean's dark blue.
- **Upload a texture on its OWN unit.** The first build sent each new frame of
  the map with unit 0 active, which holds the picture being laid (`uAlbedo`):
  on every frame a step arrived the planets took their colour from the map.
  It flickered from the moment collision mode began. Fixed; not looked at since.

## Clouds stay through a collision; bodies shade each other (2026-12-22)

- **A planet in collision mode keeps its clouds.** It is drawn by
  collisionLayFrag, not defaultFrag, so its deck used to vanish the moment the
  pair went into collision mode. The lay pass now draws the same deck
  (`cloudField` from clouds_common.glsl, the planet's own `rtCloudP0/P1` in
  `Pair::Skin`, `uCloudP[4]`) over ground that is still whole, and clears it
  where the shock front has come by, on the same timing the air uses
  (`1 - smoothstep(-0.02, 0.04, age)`), with a ragged edge. It is lit as
  defaultFrag lights it (a layer over the lit ground: its own pseudo-normal,
  self-shadow, terminator reaching past the ground's, sunset band, and the
  ground under it shaded), so the deck does not change at the switch.
- **A collision's first frame was drawn without the planets' pictures.**
  `begin` set up the pair but the skins (pictures, clouds, rock) were only
  filled at the top of the NEXT `Pace`, so the frame the pair switched to the
  collision drawing showed flat colours (or a previous collision's pictures):
  the planets jumped 11% brighter for one frame. `dress()` now runs right
  after `begin` too. What is left at the switch is a steady ~3% (the two
  shaders light whole ground slightly differently).
- **Shadows of one body on another** (`occShadow` in defaultFrag; `litOcc`,
  `litSunR` on RenderedObject, chosen in main.cpp's light loop). Only the
  strongest light; at most four casters a body (planets and small bodies). A
  caster is kept only if it is between the body and the light, its penumbra
  reaches the body, it covers over a thousandth of the light's disc, and the
  shadow is over half a pixel on screen. The shader works out the overlap of
  the light's disc and the caster's, so umbra, penumbra and a transit's dimming
  come from the two angular sizes. On the planet's surface and its cloud deck;
  not on rings, atmospheres, or matter in collision mode.
- Hot Matter defaults are now **-9.5 stops** and Range **93%** (the user's
  values). No project stores its own.

## Every planet simulates collision (2026-12-22)

`simulateCollision` is on by default (PhysicsObject, PodObject, the loader's
fallback), at the user's word: every planet and small body in every project,
generated ones included, since no project stored the key as false. It is saved
only when turned OFF. It still needs `simulatePhysics`, and only planets and
small bodies are ever paired (`usable`).

## A planet collision's shock goes by the blow (2026-12-22)

One strength rule, `shockStrength(a, D)` in collision_shock.glsl and its CPU
mirror `collision::ShockStrength`: (1.15 a / (a + 0.55 D))^1.5, capped at 1,
where a = `Pair::blow(k)` = how hard x the striking planet's radius over this
one's, D the straight distance from where it struck (radii; 2 = far side).

- **Speed**: `Pair::front(k)` is the planet's own pace times
  0.5 + 0.5 sqrt(min(1, blow)): a planet-sized blow at full speed is as before,
  a small or slow one runs at about half.
- **Reach**: ground damage already went by strength; now the clouds (lay pass)
  and the air (atmosphereFrag, `uCollS`) are only taken where the strength is
  over ~0.1-0.3, and the air's flare dims with it. The whole shell fades after
  the blast (renderer.cpp DrawAtmosphere) only when the strength at the far
  side (D = 2) is over ~0.12-0.30, i.e. the blast swept the whole planet.
- The ^1.5 makes every collision's shock weaker away from where it struck than
  before, the large ones too (equal planets: 0.41 at the far side, was 0.55).

## A planet's air takes the planet's shape in a collision (2026-12-22)

`Pair::shapeOf` (worker, every recorded frame) measures each planet's whole
matter (bs < 0.5): its spread about its middle along its three axes (Jacobi),
against the spread when the collision began (`base`), as a symmetric stretch
in `Meta::shape` (clamped 0.5 to 1.9 an axis). `AirOf` interpolates it,
renderAtmosphere sends `uShape` and its inverse (identity on every other draw:
the program is shared), and atmosphereFrag works out the whole shell where the
planet is round again: camera, ray, lights into that space, the entry point
back out for depth. So a drawn-out or squashed planet has its air drawn out or
squashed with it. The shell's mesh is twice the radius while in pieces
(`PhysicsObject::atmosphereGrow`) so the stretched air is not cut off.
Torn matter does not count; the air still fades as the planet tears.

## A planet in pieces has no selection ring (2026-12-22)

At the user's word, once a planet is in collision mode no ring is drawn round
it: not the editor's selection or find-my-thing ring, not exploration's focus
ring. `Renderer::PiecesOutline` (the screen hull of its matter,
`collision::Outline`, placed as `AirOf` places the air, without matter flung
over 1.6 radii out) still places its name: over its matter's middle and
extent, where the old circle sat on the sphere it was, at the pair's common
centre of mass (a planet in pieces has its position there). Exploration keeps
the hulls in `gPiecesHull`. Editor picking still uses the old circle.

## Sound: music and effects (audio.h, 2026-12-22)

`src/audio.{h,cpp}` on miniaudio (`vendor/include/miniaudio.h`, public domain,
one header; its implementation is compiled once as C in `src/miniaudio_impl.c`).
It reaches PipeWire / PulseAudio / ALSA at run time, nothing to install.
Not started in `--compare`; with no sound output everything is a no-op.

- **Music** is every .mp3 / .flac / .wav in `assets/music` (no OGG: that would
  need stb_vorbis). The name is the tag: "Artist - Title.mp3", no dash = title
  only. The list plays in name order from the moment the world has loaded, one
  song after another; each time it has all been played it is shuffled (never
  the same song twice across the seam). Streamed, music at 0.6 volume.
- **Effects**: `audio::Effect("name")` plays `assets/sounds/name.wav|mp3|flac`
  once, over the music; a missing file is silent. Nothing calls it yet: it is
  there for button clicks and the like.
- **The player** (`musicPlayer.cpp`, drawn from main's loop before EndFrame,
  hidden while recording): in exploration "Title · Artist" alone, muted, in
  the bottom-right corner while a song plays, one line above the scale bar
  (right-aligned with it: the bar sits exactly where the corner is). In the editor a round button in
  that corner, a pause sign while playing (with "Title · Artist" beside it and
  a ring round it showing how far the song is) and a play sign when paused;
  with the mouse over it, it opens into the player: title, artist, time,
  a bar to click or drag through the song, previous / play-pause / next.
  Previous restarts the song after its first 3 seconds. Volume sits level with
  the title at the top right: the speaker mutes and unmutes, the short bar sets
  the level (drag or wheel). The bar is the slider's position and the gain its
  square; saved as `musicVolume` in settings.json when it is let go
  (`audio::TakeVolumeDirty`, polled in main's loop). Its colours, corners
  and fonts are the UI theme's (popup background, border, text, muted text).
- The two test tracks are Satie (public domain and CC0, `assets/music/CREDITS.txt`).

## Idle drift in exploration (2026-12-22)

`src/exploreDrift.cpp`, `Renderer::StepExploreDrift` (called in
`DrawExplorationUI` after the trip step). Twenty seconds with no key, button,
wheel or mouse movement (`ExploreInputNow`: GLFW directly, plus `scrollEvents`,
which the scroll callback counts BEFORE ImGui can take the event), while time is
paused, flying, not landed and with no trip, aim, search or menu, puts the UI
away (`atlasVisible`) and drifts the camera. Any input stops it where it is and
gives the UI back only if it was on when the drift began (`drift.atlasWas`).

- **What it drifts round is picked once**: the body largest in the view, if
  over about 1.5 degrees of radius (a turn in 4 minutes); else a cloud filling a
  good share of the view, round its middle (7 minutes); else, or within 5% of a
  body's radius of its surface, a slow sway of the view in place, no movement.
- **The view turns WITH the orbit**, so what was in the frame stays there; a
  subject further than half the view from the middle is eased in, no further.
  Turning it to centre the subject made the start a big swing.
- **No clipping**: the distance never goes under where it began, and a step
  that would come within 1.6 radii of another body turns the orbit round.
- **It also starts the moment a trip ends** (there or back: `tripWas`), round
  what the trip went to (`exploreLockObj`, else `FrameCloud()`), with the UI
  left as it is (`drift.hid` false) and with time playing too (not while keys
  fly the camera: `frameCamKeyed`). Any input stops it. Left alone 20 s with
  time paused, it puts the UI away as the idle one does.
- The harness cannot test it as-is: the Esc menu is open in a harness
  exploration run, and the harness runs at ~140 fps, so 20 s is ~3000 frames.

## A trip to a galaxy stops 2.8 of its radii out (2026-12-22)

Travel, fast travel, the search's jump and Take in all stopped at 5.7 x the
target's radius, and a galaxy's radius there (`ExploreTarget`) is its chunks'
bounding box, well past its stars. So a galaxy trip ended past 4 of its own
radii, where it is shown as a card (`GalaxyCardState`): a picture, not the live
galaxy. `TripRadius` (exploreSearch.cpp) frames a galaxy by
`galaxyDesc.radius` instead, so the trip ends 2.8 radii out, the disc filling a
45-degree view, under the card line. Bodies and the user's own clouds are as
before. `ExploreTarget` itself is unchanged (labels and the drift use it).

## A galaxy's card and its live drawing CROSSFADE (2026-12-22)

The switch at 4 reaches (and at a card's largest size) used to be a cut.
`RenderedObject::cardMix[slot]` (per live view) is how much of what shows is
the card, eased toward 1 or 0 over 0.6 s by `Renderer::StepCardMix`; the card is
laid at that share (`cardWeightMul` into `DrawCardFace`'s weight) and the live
galaxy drawn with the rest (`cardLiveGain`, multiplied into the star-field gain
in `PrepCloudLook` and the dust strength in `UploadCloudLook`, so light and dust
fade together, in both phases and the density pass). Both are drawn only for
the 0.6 s of a fade.

- Fading out: `GalaxyCardState`'s near exit draws a still valid card at the
  share. Fading in: its card path, and `GalaxyCardBake`'s two display points
  (`ShowCardMixed`): a redraw in steps used to show the card whole mid-fade.
- Only for a real galaxy (promotion keeps one that large real); a stand-in or
  a cluster card switches as before. Unset, or unseen for 120 frames, the mix
  is the target at once, so a galaxy first seen far away is simply a card.
- Checked once, flying out across the line (`UNIVERSE_TEST=200
  UNIVERSE_CAM_DIST=6e9 CAM_FLY=0,0,-1.5e8 CAM_FLY_VIEW=1`): the mix ran 0 to 1
  over 9 frames there with no jump, and the stills show no step.

### A blast moves the clouds; the thrown-out cloud is shaded as a body (2026-12-22)

- `cloud_blast.glsl` (`uBlastN/A/B`, up to 4 a planet, filled in `collision::Dress` by
  `addBlast`): the globe's deck and the ground view's weather lookup are READ from
  where their cloud was before the air moved it, so nothing is made: pushed out
  behind the front, piled at it, thinner behind it, a condensation ring where the
  overpressure is 0.02 to 1 atm, and a hole over ground zero (the fireball three
  times over) that fills back in an hour. Front: Sedov-Taylor until it slows to
  sound, then 340 m/s. Ground hits put a tenth of the blow into the air, bursts
  half of what they left there. Ground zero is in the body's axes; the ground view
  turns it into the frame under the eye (landing.cpp, beside `uToMap`).
- Rock and vapour puffs (impactVert/Frag) are lit as round heaps toward the
  strongest light, with a billowed edge, and what lies on the cloud's far side
  from the light (about where it struck, `uSite`) is in its shadow (to 8%).
  They used to be lit evenly, which made the plume a flat disc.
- **A sprite near the ground is cut along a STRAIGHT line** by the depth test (it
  is flat, at one depth), which read as an image standing in the ground. Each
  puff is depth-tested at its front (`gl_Position` pulled toward the camera by its
  radius) and the part of the round puff under the planet's surface fades out
  (`vRel`, `vRr`). The meteor trail's sprites still have the straight cut.
- **That was not enough** (the user, next day: a half disc standing on the
  ground with a hard bottom edge). Two faults: a sprite capped at 400 px kept
  measuring the ground in the radius of the whole puff, and one depth for the
  whole sprite still cut it where ground lay in front of its middle. Now
  everything is measured on the DRAWN radius, and each pixel writes the depth of
  the round puff's front there (`gl_FragDepth`), with the fade reaching 0
  exactly where that front meets the ground.
- **Puffs are billows, not discs** (impactFrag): a 64^3 tileable cellular
  texture made once on the CPU (`billowTexture`, unit 5), two reads a pixel,
  cuts the outline into heads, shades them (slope from `dFdx`/`dFdy` of the
  same reads, so no extra reads) and, while hot, lets the fire show through
  the deep creases while the heads are smoke (`vHeat`). Vapour is soot grey.
- **The fireball rises into a mushroom, as a VOLUME** (`Mush`, `makeMush`,
  `mushNow` in impact.cpp; fireballVert/Frag.glsl): for a ground hit with air
  (a quarter of the blow) and an airburst (all it left in the air). A first
  version built it of ~700 sprite puffs; the user said explosions "should not
  seem like balls", and sprites cannot shade one another. Now it is marched,
  at the end of `DrawImpacts`, in the nebulae's reduced-size pass
  (`BeginNebulaPass` / `EndNebulaPass`, the same blend), so no call site
  changed. Shape: a distance field (a ball that rises and flattens into a
  cap, a stem, a skirt at its foot), cut into rounded heads by the billow
  texture. 56 steps a ray, 4 toward the strongest light for self-shadow, the
  planet's shadow analytic; the ground is the planet's sphere (the ray stops
  there), so it meets the ground exactly at any distance. Fire is black body
  by a heat field (deep inside the cap, hotter in its creases), seen only where
  the smoke in front is thin. Lengths are in the cap's radius, camera-relative.
  Scaling: fireball 70 m x kt^0.4, top 20 km x Mt^0.25 (held at 120 km), cap at
  most a tenth of the planet's radius, so the 2 km and 50 km bodies get a
  giant dome too. None under a kiloton; no stem for a burst higher than 0.8 of
  its top. Not lit by its own fire; casts no shadow on the ground.
- **The march skips empty space** by the smooth shape's distance (`shape()`;
  a billow pushes the surface at most `kReach` 0.4 cap radii), then even steps
  of at most 0.07 cap radii; the smoke is thick, so rays end a few steps in.
- **One blast front for the clouds and the air** (`blastFront`: Sedov-Taylor
  then sound; `airFront`). The air shell's impact blast was a fixed 2 km/s
  front, hot within three crater radii, gone by a few hundred km: a giant's
  blast showed nothing past its own dome. Now it is the front the cloud push
  uses (the shader takes a constant speed, so it gets the MEAN speed that puts
  the front where it is now), hot out to where it was half an atmosphere
  (`Rhot`), and a band of squeezed, denser air rides the front while it is over
  0.3% of an atmosphere (`front`, `uCollF`).
- **Small pieces fly out as streaks** (`kFrag` 4000, `Impact::sp`,
  impactStreakVert/Frag): from the inner part of the crater, faster and lower
  than the rock, on the same Kepler orbits; about half are sparks of melt that
  cool as they go, the rest dark clods. Each is a thin quad from where it was
  0.06 x the crater's opening time ago to where it is now, one instance each.
- **Smoke is thick**: the volume's optical depth is 26 a cap radius (was 9,
  which read as see-through), vapour puffs 0.75 / grow (was 0.35 / grow^2).
- Cheaper: the volume draws only the screen rectangle its bounds can cover
  (`uRect`; whole pass if a corner is behind the camera) and looks toward the
  sun on every other sample; a puff under 4 px skips its billow lookups.
- **The fireball burns the land it can see** (`scorch`, `uCraterD`, in the
  crater slots; a burst takes a slot with no bowl): out to 0.42 MJ/m^2 of its
  light (0.3% of the blow for a ground hit, Collins et al.; a tenth for a
  burst, which must be lower than that radius), no further than its horizon
  from the top it rises to. Charred in patches, not on sea (told by blue in the
  colour), with fires at ~1150 K for hours. Only on a world with air.
 was the meteor TRAIL's dust**, not
  the puffs: a large body boils off enough that its 2000 dust sprites pile into
  one solid disc, depth-tested at its middle. The trail now draws with
  impactFrag too (trailFrag.glsl is gone): billows, per-pixel depth, the
  ground fade; its glow points are a plain soft glow (`vHeat < 0`).
- Not built yet: the trail splitting into vortices, base surge.

### Impacts rebuilt from what each piece stands for (2026-12-24)

The user: the small stuff too big with no trails, 4 fps at the blast, the big
dust dome covering the fireball, "somehow wrong fundamentally". It was, three
ways. Built and compiled on the driver; not run or looked at by me.

- **A mushroom cloud is a buoyant fireball, and only exists while the fireball
  is smaller than the air is deep** (about 100 Mt: a fireball a scale height
  across). Bigger, it blows out of the top of the air; airless, there is
  nothing to float in. `makeVolume` picks: `makeMush` under 100 Mt x
  (H/7.2 km)^2.5 with air, else `makePlume`: hot vapour expanding at 0.3 of
  the impact speed (2 km/s to 0.9 escape), rising until gravity turns it
  (`tTop` = vp / g), spreading to 0.55 of the planet's radius, falling back.
  The 2 km and 50 km bodies used to get the mushroom with its height and cap
  held at caps: a 640 km dome.
- **Opacity follows mass**: the plume's `uK` is kappa x 3 impactor masses /
  (pi Rh Rv), 0.6 to 26, so it thins as it spreads. **A young fireball glows
  all over** (`uSurf`, both kinds): smoke takes over the outside as it cools.
  At a constant optical depth of 26 a cap radius the fire was hidden behind
  cold grey smoke from the first frame.
- **The ejecta are a CURTAIN, drawn as one sheet** (`throwOut`, kCurtX 48
  rings log-spaced by launch distance x kCurtP 256 azimuths, impactCurtainVert/
  Frag, the points read from SSBO binding 23, one index buffer for every
  impact). Each grid point has its own orbit; one still in the ground or come
  down is not drawn. Optical depth = `uTau0` (6) x the patch's area at launch
  over its area now, so it thins and tears where it is drawn out; tears are a
  fixed pattern on the sheet (billow texture at its grid coordinates), so they
  stretch into rays. Lit as a particle layer on the lit side, forward-scattered
  from behind. 14 000 rock + 2 500 vapour sprites, each kilometres wide, stood
  for that sheet as DOTS, and with 50x overdraw and per-pixel depth they were
  the 4 fps. impactVert.glsl is gone.
- **Sparks and clods** (streaks, kFrag 4000): 0.6 px wide, trail 0.2 x the
  opening time, and they glow again coming back down through the air.
- **Everything of an impact is drawn in ONE reduced-size pass** (the nebulae's,
  `BeginNebulaPass` at the top of `DrawImpacts`): the fireballs first, each
  pixel writing the depth where it has hidden half of what is behind it (else
  where its ray ends; `uNF`, `uLen`), then the curtain, streaks and trails,
  depth-tested against that, blended premultiplied-over with transmittance as
  alpha (`GL_ONE, ONE_MINUS_SRC_ALPHA, ZERO, ONE_MINUS_SRC_ALPHA`). The volume
  used to be laid over the scene LAST, so dust in front of a fireball showed
  the fireball through it ("a dust cloud and then I see the explosion through
  it"). A body in front of a fireball now hides it too. Sizes in pixels go by
  the pass's own viewport. The pass opens only while something is in flight
  (craters stay in `gImpacts` for good). Light toward the sun: the nearest look
  reads the billows, the three further ones only the smooth shape.


### A big impact's plume is a FAN, and the round ball was the meteor trail (2026-12-24)

The user asked whether "the round one" was what a big impact looks like. Found
by switching each part off in turn in harness stills (Earth, 50 km body at
20 km/s, 20 s a frame, side-on and from above at 85, 46 and 21 degrees):

- **The round brown ball was the TRAIL's dust**, not the explosion. Its width
  came from the hot wake (`wake()`: 160 km for this body) and then grew by
  `sqrt(1 + a/30)` times that, so 2000 puffs of 700 km piled into a ball
  thousands of km across. A wake wider than the air is deep blows out upward
  (that is the plume) and does not spread dust sideways: the dust's start
  width is held to 2 scale heights (never under the body), and the turbulent
  growth is in metres (`min(w0, 2 km)`), so small meteors are unchanged.
- **The plume is ballistic, cut to a cone** (`makePlume`, `mushNow`,
  fireballFrag `uPlOn`): the air stops what goes sideways, so the vapour leaves
  up the hole the body bored (a column, as wide as the fireball, up to 5 scale
  heights, `hB`) and fans out above it. At t every bit is inside a ball of
  radius vp t round a centre fallen 1/2 g t^2 below `hB`, within 38 degrees of
  the axis (Shoemaker-Levy 9's plumes). Most of the mass is slow, so density
  goes as (1 - e^2)^2.5 of the speed share and the outer half is rays, fixed
  by the direction thrown (they stretch as it flies). Material in free flight
  does not billow: billows of a fixed size made it read as a boulder.
- **It leans by the impact angle** (`Mush::down`, `asym` = cos^2 of the angle,
  from `strike`'s new `downBody`): the axis tilts downrange by
  `0.8 asym` (tan) and stretches that way (1 + 0.6 asym), squeezed uprange.
  The crater stays round: the shock evens out once the body is buried, the
  vapour leaves before that (Pierazzo and Melosh 2000).
- **What comes back down glows** where it is falling (below 2 hB - hc) and in
  the air (under 120 km on an Earth), most downrange (`gFall`, ~2600 K).
- **Thrown-out matter is made of the ground** (`impact_rock.glsl`, `rockAt`):
  the planet's picture, read at the spot each part of the curtain left from
  and each ray of the plume points to, over a patch about 0.04 rad round the
  site (the crater itself is too small to show the ground's patterns). Sea
  gives pale spray and steam. The curtain's tears are pushed about by a wider
  pattern and thinned where the ground is dark, so rays are not evenly spaced.
  `Impact::R0` is the target's turn at contact (from the two frames `c, down`
  and `dirBody, downBody`).
- A first build made the plume a hollow shell; that is a blast in air, not a
  free expansion, and at this mass (optical depth in the thousands) it would
  not show anyway. Gone.
- Not looked at: the 2 km body, a world without air, the ground view.

### Close up: the plume's shading, impacts under the ground view's sky, fire in the creases (2026-12-24)

- **The plume went dark from close by** (the user: "the dark part gets less
  visible when I get closer"). Its look toward the sun counted the whole
  cone's outline as full smoke, though most of it is thin rays, so all but its
  skin sat in shadow: dark brown, visible only over bright ground, gone
  against space. The far looks now read `plumeSmooth` (the plume's own density
  without rays). From close it is sunlit tan dust; from far the fan is lighter.
- **Impacts were invisible below about 1000 km**: the ground view's sky over
  the globe (`LandSkyShare`) is drawn after them and covered them.
  `DrawImpacts` is now called after `DrawLanding` at the four sites that have
  both. They are no longer hazed by that air.
- **Fire lies under the smooth shape, billows stand out of it** (fireballFrag,
  `gD0`): the heat goes by the distance before billows, so it is just under
  the surface in the creases and deep under the heads. Soot near the fire is
  lit by it (`glowOf(core) x 0.25`, through the smoke between). A third,
  finer billow size near the surface (mushroom only).
- **Seen**: a 50 m iron at 15 km/s from 400 km (FOV 3.5): an orange fireball
  with dark heads in it at 2 s, dark by 6 s.
- **What hides the fire is Hot Matter at -9.5 stops**: under it nothing below
  about 3000 K shows (2000 K is 11x sunlit white at true brightness, 0.015
  with the dial). A fireball is fire-coloured for only its first few seconds.
  Not changed: it is the user's setting.
- Seen and not explained: with the camera 160 km from the site the iron did
  not strike at all in the harness (no entry, no impact); at 400 km it did.
- The meteor's dust trail of a 50 m body draws as a thick even rope as wide
  as the fireball (the wake, capped at 2 scale heights). Not changed yet.

### A large impact reaches the whole planet, and grows into a collision (2026-12-25)

Asked for by the user: impacts should lead up to planets breaking, so that at
the largest a crater looks almost like a collision. Built, and the two changed
shaders compiled and linked on the driver; **not run or looked at by me.**

`globalOf` (impact.cpp) works out, per impact and from its size alone, what
`impact_global.glsl` draws (functions only, shared by `impact_crater.glsl` and
atmosphereFrag; times in sqrt(R/g), angles from the site):

- **The shock through the planet** by the collision's own rule (`igShock`, a
  third copy of `shockStrength` / `ShockStrength`: change all three), blow =
  how hard x impactor radius over planet radius, speed as `Pair::front`. Same
  ground look as the collision's lay pass (rubble, dust and spray behind the
  front, the lifted wall, glow where strongest), plus a faint dust ring off dry
  land where it only shakes (strength 0.004 to 0.04). Strong again for a moment
  at the antipode (x20 within 0.1 rad). On the Earth: a 50 km body shakes dust
  to about 2000 km; just under the 15% handover it breaks the ground over a
  hemisphere, as the collision does.
- **The sea**: a wave at deep-water speed (4 km deep) from a SEA site only (the
  picture read at the site's uv, `uCraterF.xy`), a tenth of the crater's depth
  high at its rim, falling as 1/distance, white where it breaks. The sea boiled
  off near the site (a third of the blow into 4 km of water) is white steam for
  about three days: 600 km for a 50 km body, the whole sea at the handover.
- **Melt sheet** larger than the crater (0.3 of the blow at 5.6 MJ/kg, a tenth
  of the crater deep): only the largest; a hemisphere at the handover. The melt
  cools slower for craters over 5 km (`meltHeat`): this changes large craters.
- **Rock raining back down** (5% of the blow, 45-degree ballistic flight on a
  sphere, mass faster than v as v^-1.65): a sheet of meteors glowing at ten
  scale heights in the air (atmosphereFrag, `uImpG`), arriving at each place
  at its flight time (11 min at 0.3 rad on the Earth, 41 at the antipode), only
  where it comes in faster than 2.5 to 4.5 km/s. Chicxulub size: about 10x
  sunlit white at 2000 km, 0.3x at 6400 km. Where it lands
  thick enough (1.5e7 J/m^2) land burns for about three hours.
- **Rock vapour and dust round the planet** (impactor mass x (v/12 km/s)^2,
  0.3 to 4 times it, at 0.3 m^2/kg), spreading a little ahead of the rain:
  holds at 2300 K while it radiates its heat of condensing (90 s for a 10 km
  body, 3 h for 50 km), then cools and, once cool, settles over two months.
  Opacity capped at 2.5 so the burning ground still shows through at the
  largest sizes. Lit dust is grey-brown; on the night side it is a dark veil.
  Only from 1e21 J; only the strongest impact on a planet drives it.
- **Air thrown off over the site** out to sqrt(2H/R) x (vapour / air above the
  horizon)^(1/4), at most 1 rad (Vickery and Melosh). It replaces the old
  guessed cap for ground impacts; bursts keep the old one.
- An impact strong enough keeps `impactAir` on (with no blast of its own
  drawn) after its blast in the air is over, so the veil lasts.
- **The whole-planet air terms carry their own site and clock** (`impS`,
  `uImpS`), apart from the blast fields, which are whichever blast came last.
  Sharing them drew the strongest impact's terms at the last blast's place: in
  impacts.json the 50 km body's air-stripped hole sat on the Tunguska burst
  (the user: "the third one looks different"). The thrown-off air is a term of
  its own in the march now; the blast keeps its old cap round its own site.

Not done: lightning in plumes (offered as optional), the ground view (from
below about 1000 km the air shell fades out and its sky has none of this), an
airless world's vapour, the check at the handover against a real collision.
All of this is at true brightness, so Hot Matter at -9.5 stops shows the 2300 K
glows faintly.

### Trail, jets, base surge and a longer fireball (2026-12-25)

The four items left over from the close-up round. Built, the changed shaders
compiled and linked on the driver; **not run or looked at by me.**

- **The meteor's dust trail** (trailVert, `buildTrail`) was an even straight
  rope. Now: it starts at half the hot wake's width (the dust is the wake's
  core); the wind blows it, with speed and direction changing with height
  (a few sines of height, ~10 to 35 m/s, per entry by `uSeed`), so it bends
  into a zigzag over minutes as Chelyabinsk's did; in the first minute it
  splits into two strands twisting round each other (side by a hash of the
  point, angle by metres along the way, `TrailPt::pad0`, over 7 dust widths);
  past 20 s it clumps along its length (1D noise, mass kept on average); and
  its lower end is drawn up into the fireball rising where it ended
  (`uRise`: the mushroom's height now, falling off over 4 dust widths or
  2 km from the end). Not for a plume.
- **Sparks and clods** (impactStreakVert) are strips of 10 segments along their
  own curved paths, not one straight quad. A spark's tail is as hot as it
  was there (cooling); a clod leaves dust 3 x as far back, widening as
  0.03 of the transient crater x sqrt(time since it passed), up to 40 px,
  thinning as it widens: radial dust jets. 22 vertices an instance, 3 orbit
  solves each.
- **Base surge**: the mushroom's skirt is a ring of billows rolling out over
  a thin carpet of dust, out to 2.2 cap radii (it stopped at 1.5), fast at
  first, slowing (time constant 0.3 of the rise time), and growing taller.
- **The fireball glows longer**: `tGlow` = 0.32 sqrt(kt) s, ten times the
  second thermal pulse (Glasstone and Dolan), where it was 3 Y^0.3 (Mt). Same
  at a kiloton; the 50 m iron's (2.4 Mt in the air) 16 s where it was 4,
  100 Mt 100 s where it was 12. The scorch's timing goes with it.

### Lightning in the mushroom, and a body the air hardly touches strikes (2026-12-25)

- **Lightning** (`bolt()` in fireballFrag, `uBolt`): from 4 s after it went
  off, cells of about 3 km of a mushroom's dusty, cooled cloud (density over
  0.3, heat under 0.3) discharge now and then: a flash a third of a second
  long, a few strokes, every 3 to 12 s per cell, three cells in ten. Bright
  along a channel through the cell and lighting the cloud round it, blue-white,
  through Hot Matter like any glow. Not in a plume. Not looked at.
- **A body big enough to pass through the air untouched flew through the
  planet.** The entry step handed out a whole frame of steps (`return wanted`),
  the body crossed the last 86 km of air and the ground within it, and the
  next call saw it moving away. Found at the 15% handover (an 890 km body on
  the Earth never struck). Such an entry now goes straight on to the ground
  test in the same call. Probably also the 50 m iron that "did not strike" with
  the camera 160 km off.
- **The handover does not match yet** (harness stills, 890 km impact against
  a 1020 km collision, the same camera): the impact is a flat orange veil over
  a hemisphere with the plume as a small beige ball on the limb; the collision
  is blazing white fire with sparks and torn matter. The big impact's plume and
  heat are far too tame at that end.
