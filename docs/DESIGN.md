# NUMOS library design

Goal: a sky, atmosphere and cloud renderer that any renderer can embed. Remix is one host among many, not a special case.

## What a host gets

| Piece | Form |
| --- | --- |
| CPU core | C++17 static library `numos`, no third-party dependencies. Namespace `numos`. |
| Shaders | Slang source plus prebuilt SPIR-V for every pass variant, with a generated binding table per variant. DXIL is a later target (Slang emits it). |
| GPU access | `numos::IGpu`, a small interface the host implements over its own API: textures, buffers, samplers, constant uploads, compute dispatch with declared resource access. A reference Vulkan implementation ships in `backends/vulkan`. |
| Host shader API | `shaders/numos/host/numos_host.slangh`: the functions a host's own shaders call (sky radiance for a ray, cloud shadow at a point, aerial perspective and cloud composite). They take their resources as parameters, so the host binds them wherever it likes. |
| Settings | `numos::Settings`, a plain struct with defaults, plus a key table (string key, type, range, description) for config files and generated UI. Keys keep the `rtx.atmosphere.*` names, so existing Remix configs load unchanged. |

## Frame flow

```
host                                   numos
----                                   -----
setSettings(settings)        ───▶      (any time; applied at next beginFrame)
beginFrame(gpu, FrameInputs) ───▶      CPU: time of day, anchors, wind, lightning, weather blend, args;
                                       GPU: sky LUTs, cloud bakes, shadow maps, secondary LUT,
                                       aerial perspective (uses the host TLAS if given)
  ... host renders its scene, producing linear view depth ...
dispatchPostDepth(gpu, depth)───▶      screen-space cloud pass
outputs()                    ◀───      textures, samplers, args buffer, sun/moon light descriptions
  ... host shaders call numos_host functions with those outputs; host composites ...
```

`FrameInputs` carries everything NUMOS used to read from Remix:

- frame index, delta time, camera cut;
- camera: the Camera constant block (makeCamera builds it from plain matrices), position in render space, the game's own camera position when a free camera is active;
- conventions: up axis, units per metre fallback, world origin (float);
- render extent (the cloud screen pass runs at it);
- optional: an opaque TLAS, local lights for aerial perspective glow, "host sky override active" (dome light), blue noise, a blended weather snapshot.
- optional: magnifier lenses in front of the camera (see [Lenses](#lenses)).

The full per-frame contract (call order, when outputs are valid, ownership, barriers, threading) is in the comments of `include/numos/renderer.h` and `include/numos/gpu.h`.

### Baked tables while the weather changes

A blend between two weathers moves the cloud layer's base and depth, the coverage and the air on every frame. Nothing may be baked whole on each of those frames:

- The cloud shadow maps (two maps of four levels) keep every level that still holds the cloud layer and bake the levels again in turn, a few rows per frame. While the layer moves, each level's window is widened by 100 m above and below it, and the rows per frame rise so that a round of all levels ends within 75 m of movement (`src/cloud_shadow_schedule.h`). Only a level whose window the layer has left, after a jump, is baked whole in that frame.
- The multiscattering table is baked over eight frames while the air drifts. If a part of the medium is more than 9% away from the last finished table, or anything but the medium changed, it is baked whole at once. Its key holds only what the bake reads (`normalizeForTransmittanceMsKey`), so clouds that change bake nothing.
- The transmittance and sky view tables are cheap and are baked whole whenever their inputs change.

`testWeatherBlendBakes` in `tests/main.cpp` counts the rows baked per frame through a ten second and a two second blend.

## Units and scale

The host's world and NUMOS's own differ by **one similarity transform**, applied where values cross
between them and nowhere else:

```
NUMOS km = axes(render-space vector) / worldUnitsPerKm        worldUnitsPerKm = 1000 x unitsPerMeter x worldScale
```

- `rtx.atmosphere.unitsPerMeter` is the measurement: what one game unit is (0 inherits
  `FrameInputs::hostUnitsPerMeter`).
- `rtx.atmosphere.worldScale` ("World Scale", default 1) is the one artistic choice: the size of
  NUMOS's world relative to the game's. 0.1 makes the whole sky a tenth of the size. It is a scale
  rather than a compression so that it multiplies straight into the measurement.
- `rtx.atmosphere.hazeWorldScale` ("Haze World Scale", default 1) is the same choice for the aerial
  perspective alone (the near and the far field, the height fog, local-light glow):
  `apWorldUnitsPerKm = 1000 x unitsPerMeter x hazeWorldScale`. At 1 the game's terrain is hazed for
  its measured distance. With the haze on World Scale below 1, terrain is hazed as if 1 / World
  Scale times as far away while the clouds over it are not, and distant land turns far bluer than
  the clouds above it.
- Inside NUMOS everything (planet, atmosphere, clouds, wind, haze, fog, local-light glow,
  lightning, LUTs, march steps, shadow maps) runs at full scale in its own metres and kilometres. A
  scaled NUMOS is therefore, by construction, the full-scale one shrunk: it looks and behaves
  identically, only smaller. The haze's metres are its own (Haze World Scale). Settings in metres or kilometres are NUMOS lengths and shrink with the
  world; settings in world units (`groundLevelWorldUnits`, `cloudVerticalOffsetWorldUnits`,
  `cameraWorldOverride`) are the game's and do not.
- Radiance is scale-invariant. A host light described by radiance and size needs no conversion (its
  size converts as a length); only a light described as intensity per distance squared would, and
  NUMOS takes none.

The conversion has one implementation per language: `Renderer::Impl::worldUnitsPerKm()` (with
`worldToCloudKm` / `cloudKmToWorld` / `cloudFrameCameraKm` for positions) on the CPU, and
`numosWorldToKm`, `numosKmToWorld`, `numosWorldToKmYUp`, `numosKmYUpToWorld` and
`numosWorldToCloudKm` (`lib/atmosphere_common.slangh`, reading `args.worldUnitsPerKm`) in the
shaders. The aerial perspective converts with `Renderer::Impl::hazeWorldUnitsPerKm()` and
`numosWorldToAirKm`, `numosAirKmToWorld`, `numosWorldToAirKmYUp` (`args.apWorldUnitsPerKm`), with
its eye `args.apCameraAltitudeKm` above the datum; its cloud shadow lookups convert world positions
with the clouds' scale. Positions are converted relative to the rendered camera (`args.cameraPosition`, whose cloud
frame position is `args.cameraWorldPosYUpKm`), so the world origin, the ground datum, the cloud
field's vertical offset and the camera-world override carry over with the camera.

Every crossing, and the side it converts on:

| Crossing | Direction | Where |
| --- | --- | --- |
| Camera position (and free camera, world origin, override) -> cloud anchor | in | `updateFrame` anchor, `cloudFrameCameraKm` |
| Ground datum `groundLevelWorldUnits` | in | `updateFrame` (`m_groundLevelYUpKm`) |
| Cloud vertical offset `cloudVerticalOffsetWorldUnits` | in | `cloudFrameCameraKm`; "Center Layer at Player" back out (`getCloudOffsetAtPlayer`) |
| Linear view Z -> surface distance for the cloud march | in | `cloudSurfaceDistanceKm` (cloud_render) |
| Cloud temporal reprojection (cloud distance, wind step, layer-2 follow step, camera move; docs/cloud-temporal-filter.md) | out / in | `cloudTemporalHistory` (cloud_render) |
| Cloud depth (`cloudDepth`) vs a surface: alpha-blend hit distance, fog in front of the cloud | in / out | `numosApplyCloudComposite`, or `numosEvaluateCloud` and `numosLayCloud` |
| `foregroundDepthKm` | in (host converts with `numosWorldToKm`) | `numosApplyCloudComposite` |
| Surface / volume point -> cloud shadow map | in | `sampleCloudGroundShadowFromMap` / `_OptionB`, `apCloudSunTransmittance` (`numosWorldToCloudKm`) |
| Froxel range `aerialPerspectiveFroxelRangeMeters` -> grid in world units | out | `apGrid` |
| Froxel / far-field segment lengths and positions -> media, fog, glow | in | `apSampleMedium`, `apIntegrateSegment`, `apFogOpticalDepth`, `apNearTransmittance`, far pass |
| Far-field slice distance -> world position | out | `aerial_perspective_far` |
| View distance -> far-field LUT | in | `numosApplyAerialPerspective`, `numosAerialPerspectiveAlongRay` |
| Medium coefficients per world unit | out | `numosAirMedium` |
| Host volumetrics handoff `volumetricsHandoffWorldUnits` | none (compared in world units) | `apStartDistance` |
| Local lights (position, size, cull radius) | none until integrated; glow path length converts in | `buildAerialPerspectiveLights`, `apLocalLightAirlight` |
| Sky-visibility shadow ray (1 NUMOS km) | out | froxel lighting pass |
| Sun shadow ray, local-light shadow ray | none (world-space geometry; sun ray unbounded) | froxel lighting pass |
| Lightning: host-placed strike in, strike as host light (position, radius) out, haze glow radius | in / out | `placeLightning`, `lightningRenderPosition`, `syncDistantLights`, `buildAerialPerspectiveLights` |
| Host light injection (`apLightInjection`) | none (radiance) | froxel lighting pass |
| Sun, moons | none (directions) | `syncDistantLights` |

Not exactly invariant: a few numerical guards are fixed in world units (`1e-4` on a light's
equivalent radius, `1e-6` / `1e-12` divide guards). They only matter for degenerate inputs (a lamp
under 0.1 mm at 1 unit per metre).

## Lenses

A host that magnifies part of the screen through a lens, such as a telescopic sight, passes it in `FrameInputs::lenses`: up to
`kMaxLenses` slots, each with this frame's and the previous frame's geometry. A camera ray that meets the eyepiece plane
inside the eyepiece (a disc, or a rectangle) leaves the objective with the tangent of its angle to the axis divided by the
magnification. The screen cloud pass (`cloud_render.comp.slang`, `lib/cloud_lens.slangh`) follows those rays:

- A pixel belongs to the lens its jittered camera ray passes through, the ray the host classified its depth with.
- Its marches go along the magnified directions. The march keeps the camera position as its origin; the objective is
  within the length of the sight of it.
- The host's linear view Z of a lens pixel is its virtual distance times the camera ray's cosine to the forward axis. The
  virtual distance is the camera ray's distance to the eyepiece plane plus the distance from the objective, so the march
  ends the eyepiece distance short of it.
- The history of a lens pixel is reprojected through the previous frame's lens in the same slot: the cloud point's
  direction from the previous objective, unmagnified, is the direction the previous camera saw it in. It is dropped when
  the slot has no history (`Lens::historyValid`, a camera cut) or the previous camera ray misses the previous eyepiece.
  A pixel outside every lens drops the history it would take from inside a previous lens.
- The cell march and full-rate neighborhoods use only samples from pixels of the same lens, or of none.

Without a lens the pass skips every lens test. The spatial denoise and the aerial perspective do not know about lenses.

## Ground level

Altitude zero for the sky, the height fog and the cloud field (both layers, the cloud shadow maps,
the reflection dome, the placement bake, lightning) is one datum, the ground level. Cloud heights are
heights above it, so a datum the game does not match puts the deck far above (or below) the player:
games rarely build their land at a fixed height, and the hand-set `groundLevelWorldUnits` is one
number for a whole map.

**Ground Level: Auto** (`rtx.atmosphere.groundLevelAuto`, default on) measures it instead. What it
measures is the level of the low ground of the region around the camera: the valley floor, the streets
of a town, the plain a hill stands on. A hill, a roof or a ridge the player climbs is above it, so the
fog and the deck stay where they were and the player rises out of them.

- *Probes* (`ground_probe.comp`, only with a host TLAS): 64 rays a frame, straight down from 4 NUMOS
  km above the camera to 4 km below it, from points of an R2 sequence spread over the part of a disc
  of 3 sigma around the camera that the view covers (the sector between the frustum's corners; the whole
  disc when the camera looks steeply up or down), with a density falling as 1 / r. Hosts that know their
  terrain can add `FrameInputs::groundPoints` (or use them alone, without a TLAS).
- *What counts as ground* is an instance mask: the opaque bit (0x08, as every NUMOS ray against the
  TLAS), and the bits the host names in `FrameInputs::groundSurfaceMask`, in the first place its water
  surfaces where those are instances under another bit (Remix: translucent materials, 0x01; FO4's
  water is one). A probe comes from above and stops at the first of them, so the level by a lake or the
  sea is the water's and the bed is never reached. Whatever shares the bit counts too (Remix's glass);
  it lies above the ground, like a roof, and the low statistics below take the low of what is seen. A
  water plane that runs on under the land (FO4's cell planes do) is not a leak: a probe reaches it only
  where the land over it is culled, and then, as the next point has it, it is not seen. Default 0:
  opaque instances only, and a host with another mask convention is not affected.
- *Only what the camera sees*: a probe hit counts only inside the view frustum (less a tenth at each
  edge) with nothing opaque in the TLAS between the camera and the hit (a second ray; water and glass
  do not hide what lies behind them). A host's TLAS holds what
  its frame drew: outside the frustum, or behind other geometry, the street or roof above may be culled,
  and the probe falls to the terrain or river bed below, which a low statistic takes for the ground and
  which changed with every turn of the camera (haze redesign PT-22). The frustum itself, not a cone
  around it: the frustum is convex, so the whole sight line to a hit inside it lies inside it, where
  nothing is frustum culled. A cone that holds the frustum also holds directions below and above the
  picture; the ground at the camera's feet is culled there, the sight line passes through where it was,
  and a hit far under the land counts as seen. What is left is sound for any host whose picture has no
  holes: the first thing a sight line meets is something the frame drew.
- *Readback*: the hits come back through a three-slot readback ring (`IGpu::readBuffer`, which never
  blocks) a few frames later. Each slot keeps the render-to-world offset of the frame that cast it,
  so the hits land in world coordinates even under a moving world origin or the camera-world
  override. The field lives on the CPU because the datum has CPU consumers (the args' camera
  altitude, the sky-view LUT key, lightning placement, "Center Layer at Player") and because a few
  frames of latency are irrelevant for something this slow; a GPU-only field would have needed a
  second, GPU-side copy of every one of those.
- *Bins that never forget* (`src/ground_field.h`): hits land in world-anchored bins of sigma / 16. A bin
  keeps a uniform random subset (a reservoir of 16) of every hit it was ever given and takes the first
  sample above their lowest quarter. Roofs, canopies and rocks are above the ground, never below, so
  the low statistic measures the ground under them; and because the bin holds its whole history, a view
  that shows only the roofs (from a rooftop) cannot undo what the view from the street measured. A
  quarter of a bin's samples may lie far too low (a probe through a hole in the TLAS) without moving it,
  and a bin has no say until hits from two different readbacks agree it exists, so one bad frame (the
  first after a load, culled for the place the camera left) says nothing.
- *The low ground of the region*: the field at a point is again a low quantile (the lowest quarter by
  weight, interpolated so it moves continuously), of the bins around it under a Gaussian weight (sigma =
  `groundSmoothingMeters`, NUMOS metres, so it scales with World Scale; 3 sigma reach). Each bin has
  one vote however many hits it holds, so the ground beside the camera, probed far more densely than the
  valley beyond, does not outvote it. A hill takes up little of the region and is above its lowest
  quarter: on its top the level is the valley's. Land that rises as a whole takes the level up with it.
  A mean (the previous design: a Gaussian mean of 2 km cells, each the low quantile of its last 64 hits)
  followed whatever the camera had looked at last, since the cells forgot within a second, and rose up
  every slope the camera faced.
- *Never above the camera's feet* (1.7 true metres below the camera): what the camera has seen so far can
  be the high ground alone (the slope it faces, the roofs around it), and whatever it stands on is at or
  above the ground. The limit is applied to the field's value before the rate limit below, so a jump
  moves nothing.
- *Stability*: the field is a function of where the camera is, not of where it looks or how high it
  stands. The only time dependence is the measurement of the region filling in (land the camera had not
  seen yet), and the level in force follows the field at a bounded rate: 0.1 true metres per metre the
  camera travels over the ground, plus 0.25 true metres a second. Standing still, turning, jumping and
  climbing a ladder therefore move it by a quarter of a metre a second at most, and a walk takes it along
  as the land changes. Within 2 s of a camera cut (a load, a teleport) the level is the field's own, and
  for 8 s more it may move 4 true metres a second: an arrival settles while the picture fades in. A
  re-measurement (a new `groundSmoothingMeters`, which discards the field) glides at that rate too.
- *Far off*: a level more than 40 true metres from the field closes the rest of the gap by a fifth a second,
  like a mist that lifts. An arrival on a mountain top sees only the summit in its first two seconds, and at the
  creep rate the fog's base stayed there for half an hour: all land below it lay in fog that grows by e per
  falloff height, one flat grey sheet to the horizon.
- *Nothing measured*: without a TLAS and without ground points, or with a TLAS in which the camera sees
  no ground (open sea, the first frames or seconds after a load), `FrameOutputs::groundLevelMeasured` is
  false. A configured level (`groundLevelWorldUnits` other than 0) then stays in force, for every
  consumer. With none, the host's origin would be a guess that can lie hundreds of metres off, so the
  camera's feet stand in: held where they first were, lowered as the camera goes down, seated again by a
  cut or a step over 25 true metres. The first measurement fades in from the stand-in, or from a configured level that
  was in force for more than half a second, over 2 s, so
  the fog and the clouds do not jump. A host that has never given a TLAS or ground points keeps the
  configured level, 0 included, and the v3 haze stands its height fog on the camera's own height less
  Haze Eye Height (as with `hazeGroundFromCamera`).
- *Interiors* (`FrameInputs::interior`): nothing is measured. The level is the floor the camera entered at
  (1.7 true metres below it), lowered as the camera goes down, so it is never above the camera. The field
  is discarded on leaving.
- *A different world*: when the cloud anchor jumps (`cloudAnchorCutKm`: a teleport, a load, an interior
  or another worldspace) or the host sets `FrameInputs::worldChanged`, the field is discarded
  (every bin) and probes still in flight are dropped: places at the same coordinates can be unrelated
  (an interior under a city, the main menu's scene). Until fresh probes return (a few
  frames; up to a third of a second where the region is large against what the camera sees of it) the
  configured level or the stand-in applies. A camera cut alone (another camera, a scope, a menu over the same
  world) keeps the field.

Limits. The level is what the camera has seen of the region, so it is too high until the low ground has
been in view: arriving at the foot of a hill facing it, the level starts at the camera's feet and comes
down as the valley comes into view (on the way up, or on turning round), at the rates above. The same
in a town on a rise: between the houses the level is the street's, and from the first roof, with the
lower land around the town in view, it sinks to that land's level, once (9 m over half a minute in
the test world, tests/ground_world.h), and stays there back in the street. It is a region being learnt,
not a level that follows the view: nothing learnt is forgotten until the world changes. A host that
knows its terrain (the heights of its loaded land) can push them as `groundPoints` and skip the
learning. Water
counts only where the host says which instances are water (`groundSurfaceMask`, above); a host whose
TLAS holds no water surface at all should push `groundPoints` on the surface instead, or the level by a
river or the sea is the bed's. A camera swimming at the surface holds the level 1.4 m under the water
(its feet), and a dive takes it down with the camera at the creep rate, and back. A host whose TLAS has holes the camera can see
through (objects culled while partly in view) is measured wrong: the probes cannot tell such a hole from
a pit. A host that renders through a free camera while it culls for another gives the probes the wrong
frustum.

**The v3 haze's height fog** stands on this level (`rtx.atmosphere.hazeGroundFromCamera`, default off),
so from a hill or a roof the fog lies below, and on low ground the camera is in it. Ground under the
level (a hollow, a river bed) keeps the fog's density at the level (`hazeFogColumn`). With the setting
on, the fog's ground is the camera's height less `hazeEyeHeightWorldUnits` and follows the player
everywhere.

**Haze Near Clear Zone** (`rtx.atmosphere.hazeNearFadeMeters`, v3 haze, 0 = off by default) fades the
fog and the air's haze in from nothing at the camera to full density at that distance (`hazeNearFade`,
smoothstep, at most the froxel range). Only the camera's own rays take it: the lit froxels, the lamps'
glow and the mean column `hazeTauMean`, which integrates the faded part with three Gauss-Legendre nodes
and adds the closed form from its edge on. The columns toward the lights, the rays of reflections and
bounces, and the local volumes are unfaded, so the fog is lit as before. The legacy haze and cloud
layer 2 keep their own `fogNearFadeMeters`, which v3 ignores.

**Rolling fog** (`rtx.atmosphere.hazeRoll*`, v3 haze, off by default) is a factor on the height fog's
density in the froxel grid's lit medium (`hazeRollFactor`, lib/haze_v3.slangh), world-anchored and blown
along by its own wind. It has two parts, both of which keep the fog's mean density. Banks (Patchiness) are
8 and 4 feature sizes across: fog with clear air between, and tops that rise and fall. Wisps (Turbulence)
are 1, 1/2 and 1/4 of a feature size across; Wisp Gaps (default 1) thresholds them into separate wisps with
clear gaps between, at 0 they are only a gentle unevenness. The feature size defaults to a twelfth of the
fog's visibility, so the wisps stay in proportion to how far one sees, and can be set in meters.

The wisps live in the froxel grid and nowhere else: there is no per-pixel pass for them. Near the camera a
froxel is about 1.6% of its distance wide and 6.5% deep (0.1 m by 0.6 m at 7 m with the default 8 px and 96
slices, at 16:9 and a 70 degree field of view),
so the grid resolves a wisp of a few meters over the first tens of meters, which is as far as a fog dense
enough to show such a wisp lets one see; a grid of 3 px and 256 slices gives the same picture to a third of
an 8-bit level on average. A slice takes the wisps' mean over its depth (`hazeRollFroxelFactor`, up to 6
samples), not its middle: with one sample a slice deeper than a wisp caught it by chance, and the fog turned to
noise as the camera moved forward. The wisps keep one shape at every distance: their edges soften and the whole
pattern fades into the even fog where the samples no longer resolve it. (The banks' two octaves still fade one
by one.) Every path that reads the camera's haze takes the wisps with it, lit as the fog around them: sky
and surface pixels, what the host lays in front of them, the local lights' glow, and the reference mode.
Secondary rays (`numosHazeSegment`) take the fog's mean, without rolling fog. What a wisp shows depends on
the fog: it stands out by about its own optical depth, so wisps of 3 m are plain in a fog of 40 m
visibility and faint in one of 300 m.

The wind's offset is kept on the CPU in cells of the noise's coarsest octave and wrapped to the noise's
period of 256 cells (src/haze_roll.h), so the float the shaders read never loses precision; every octave
moves by a whole multiple of it, so the wrap does not show. A host that renders around a moving origin passes it
in `FrameInputs::worldOrigin`; the shaders add it in feature sizes, wrapped the same way, so the fog stays in its
place in the world when the origin moves. The automatic feature size follows the fog's visibility. While it changes, an
offset beside the origin (`hazeRollHold`) keeps the pattern still at the camera, or it would scale around the world's
zero point and race past a camera far from there. With `rtx.atmosphere.hazeRollNoiseTexture` the lit medium reads the noise
from a volume baked once (lib/haze_v3_roll_noise.h; docs/aerial-perspective-v2.md): the same noise with a period
of 32 cells, so the wisps look the same but are other wisps and repeat every 32 feature sizes; the lamp glow takes
them only where the host binds the volume, and the reference mode keeps the hashed noise.

The datum is the field evaluated under the resolved camera anchor, and everything that has an
altitude hangs off that one value. That is what keeps the clouds, their shadows, the dome, layer 2,
the height fog and lightning in agreement with each other: none of them reads the field separately.

**Not done: the deck following the land at each point.** The exact form of this design puts the deck
base at base + G(x, z) everywhere, not base + G(camera). The two agree under the camera and differ at
distance d by G(x) - G(camera), at most |grad G| d. With the default smoothing the slope of G is small
on most maps, but World Scale works against it: a world scaled by 0.14 has seven times the relief in
NUMOS metres, and the difference 10 km out can reach hundreds of metres. Doing it exactly means
warping the cloud frame's altitude in every cloud shader: the height fractions
(`computeCloudHeightFractionC` and the explicit altitude sites, about 45 in all), the slab's bounding
shells widened by the field's range (the view march span, the light marches, the shadow map's depth
parameterization, which bake and lookup must share), the vertical optical-depth, Beer and horizon
maps, lightning placement and the far fog's analytic column. The field would reach the shaders as a
16 x 16 window in AtmosphereArgs (no new bindings). That is a rendering change across the whole cloud
system and it was not made blind: it needs GPU runs to validate. The CPU field above is already
world-anchored and is exactly the input it would use.

**Local fog volumes** (`FrameInputs::fogVolumes`, v3 haze only) are boxes and ellipsoids with a soft edge that
add fog, keep it out or replace it, each with its own colour, glow and ambient light. The host gives them in
priority order, lowest first. Their cost is bounded (measured on an RTX 5080 Laptop GPU at 1080p and froxel
size 4, the zones plan's phase 0b):

* only volumes in view are used: the bounding sphere against the froxel grid's frustum, then the
  `kFogVolumeLimit` (64) nearest, handed to the shaders in the host's order (`src/haze_volumes.h`);
* a small pass (`haze_v3_volume_mask`) writes, for every block of 8 x 8 froxels by one slice, 64 bits: one per
  volume that may touch the block, by its bounding sphere and then by its own shape widened by the block's
  size. The lit pass visits only those volumes, from the lowest bit up. The pass runs only while a volume is
  in view; without one the haze costs what it did before;
* at most `kFogVolumeBlockCap` (8) volumes per block, the highest in priority. A volume that fills the view
  costs about 0.12 ms with one sample a slice, so 8 stacked everywhere stay within 1 ms. (The lit pass has since
  taken each volume's mean over the slice from 4 samples, evaluated together; that has not been timed yet.) Where more stack, the lowest-priority ones are
  left out of that block, never thinned, so a "keep out" or "replace" volume still keeps the outdoor fog out.
  The pass counts such blocks (`FrameOutputs::fogVolumeBlocksOverCap`, a few frames late) so the host can warn;
* the volume list is a constant block, which cut the time per volume by about a third.

The lamp glow drawn per pixel reads the same list and mask (`FrameOutputs::hazeVolumes`,
`FrameOutputs::hazeVolumeMask`), so a lamp inside a "keep out" volume has no halo there.

The far field knows no volumes, so their fog fades out over the last fifth of the froxel range
(`hazeVolumeRangeFade`, as the rolling fog fades) instead of stopping at a plane that turns with the camera.
The reference haze tests every volume per sample, with the same fade. Overlapping volumes add up; a "keep out"
volume keeps out every other volume's fog too, whatever the order.

## Night gain

`rtx.atmosphere.nightGainStops` (default 0 = physical, range 0-16) multiplies the natural light of the night
together: the moons (their direct light, their discs, the sky and clouds they light), airglow, zodiacal light
and the star field. The sun, its twilight and lightning keep their physical levels. Small values are a
perception adjustment on a calibrated game (a dark-adapted, scotopic eye sees a moonlit night brighter than
a display shows it); large ones balance the night against a game whose own lights are not calibrated.

The factor in force (`src/night_gain.h`, `FrameOutputs::nightGain`) fades in through twilight. With
`twilight` the sun's sky relative to daylight and `night` the natural night sky (moons and night glow) on the
same scale, x = log2(twilight / (night * G)) is how many stops the twilight sky is above the boosted night.
The gain is complete at x <= 0, absent at x >= X, and a smoothstep in between, with X = the gain's size in
stops (at least 1) but never reaching into the day (X <= log2(1 / (night * G))). Over the blend the boosted
night stays as many stops under the twilight as the gain still has to go, so the total sky keeps falling as
the sun sets (tested over -30..+10 degrees for gains up to 12 stops) and settles on night * G. A full moon at
+10 completes near a sun depression of 6 degrees, at +2 near 11, a moonless night later. Everything keyed to
the sky's level uses the gained sky: NUMOS's pre-exposure (so a boosted night does not overflow) and the
level where a lightning flash ends.

Three more gains, each in stops (default 0, range -16..16), set the night's balance on top of Night Gain:

| Setting | Scales |
| --- | --- |
| `rtx.atmosphere.starGainStops` | the star field and Milky Way (`nightSkyGain`) and the starlight in the night glow's in-scatter |
| `rtx.atmosphere.moonlightGainStops` | the moons' light: the scene lights, the sky, clouds and ground they light, and so their discs |
| `rtx.atmosphere.moonDiscGainStops` | the drawn moon discs only (`MoonParams::discGain`, `evalMoonDisk`), on top of the moonlight |

Airglow and zodiacal light keep Night Gain alone. Each light's total gain g (Night Gain plus its own, held to
-16..16) fades in by the rule above for a gain of that size, against the same natural night: its factor is
2^(g x fade), with fade = log2(nightGainInForce) / g. A total of 0 or less fades over the stop above the
natural night instead, and a dimmed light only falls as the sun sets. The disc gain fades with the moonlight's
total. So by day every factor is 1, at night each is its full value, and each depends on its own settings
alone: Star Gain never changes the moon, nor Moonlight Gain the stars. The sky still keeps falling as the sun
sets, because it is the sum of the lights' shares of the night, each paired with its share of the twilight,
and every such pair falls on its own (`testNightGains`). `FrameOutputs::starGain`, `moonlightGain` and
`moonDiscGain` report the factors in force. The pre-exposure counts the gained starlight (its ~20% share of
the moonless glow) and the gained moonlight, so exposure follows what is lit, but not the disc gain: the
discs light nothing, and their radiance is capped below fp16's range anyway.

The whole night sky is lit by a fixed reference sun, the default `sunIlluminance` x `sunIntensity` (the real
sun's 1.27e5 lux): the moons, and the stars, Milky Way, airglow, zodiacal light and night glow in-scatter
(`AtmosphereArgs::nightSkyIlluminance`, x the pre-exposure, which the night sky shaders read in place of
`sunIlluminance`). So Sun Intensity and a weather preset's sunlight change only the sun and the daylight.
The night estimate behind the pre-exposure, which is relative to the current sun's daylight, scales the
night glow and the moons by the reference sun over the current one to match. With the default sun nothing
changes.

## Cirrus

Cirrus (`cloudCirrus*`, off by default) is not a third marched layer. It is too thin to have inner
structure worth marching and too finely streaked for a march's steps to resolve, so it is a textured
sphere around the planet (`lib/cloud_cirrus.slangh`): one optical depth per direction, from a baked
tiling map, lit by single scattering on a forward ice lobe, a floor for the higher orders, and the
sky.

- **Map.** `cloud_cirrus_map` bakes filaments (R) and patches (G) once per seed, with its own wrapping
  mip chain (`cloud_cirrus_map_mip`). Coverage, height and wind are applied where it is read, so weather
  never re-bakes it. It uses gradient noise: value noise changes every row at the same lattice lines,
  which the map's sharpening draws as straight edges across the streaks.
- **Camera rays.** `cloud_cirrus_composite` runs after the cloud filters and layers the cirrus with
  their result into its own texture, which `outputs().cloudRender` then returns. Hosts need no new
  bindings or shader changes, and the streaks stay out of the temporal history. `m_cloudRenderRT` is
  never written: it is next frame's history. Off, the pass does not run and the handle is unchanged.
- **Other rays.** `cloud_secondary_lut` adds it to the dome, so reflections and environment bakes see it.
- **Order.** Behind every other cloud and the scene, unless the eye is above the sheet, where it lies
  in front of what is below it.
- **Sun.** `cloud_cirrus_shadow` writes the beam's optical depth over a 40 km window of the sheet into
  the cloud shadow map's last layer, so `sampleCloudGroundShadowFromMap`, and through it every host,
  shades lights by it with no new binding. Past the window, and for clouds below the sheet, the sheet's
  mean stands in. The beam loses only the delta-scaled depth (`kCirrusBeamDepthScale`), because a strong
  forward peak stays in the beam. A camera ray sees the sun's disc through the full depth, in the alpha
  of `cloudRender`.
- **Sky light.** `cloud_sky_transmittance_lut` reduces the dome, so it holds the cirrus already.
- **Halo.** `cirrusPhase` adds the 22 degree ring to the ice phase function, per channel for its red inner
  edge, with darker sky inside it. It scales the sheet's light, so it shows only where there is cirrus, in
  the dome as on screen. Crystal shape and orientation are not modelled: there is no 46 degree halo, no
  sun dogs and no arcs.

## Altocumulus

Altocumulus (`cloudAltocumulus*`, off by default) is the second textured sheet: thin broken clouds, patches
of small water cloudlets at 5 to 6 km with clear sky between them. It is drawn the way the cirrus is and
shares its code (`lib/cloud_sheet.slangh`: the sphere, the sky's light, the air in front) and its passes.

- **Map.** `cloud_altocumulus_map` bakes four channels into an RGBA8 map with its own mip chain: cloudlets,
  ripples, patches and fine noise. It is a map of its own because both channels of the cirrus's are in use
  and a wider one would cost every host that has only cirrus. It is made (5.6 MB) and baked when the layer
  is first drawn, and baked again only for another seed.
- **Pattern.** `altocumulusColumnShare` takes five taps, or one where the sky between the patches is clear.
  The patch tap spans 90 km and says where the patches are, how thick each is and where its rim runs;
  toward the rim only the thickest lumps are left, so a patch breaks up into smaller and smaller
  cloudlets. In its middle they stay apart too, or a thick patch would be a smudge without edges. Two taps
  of cloudlets, of unrelated size and angle, and one of fine noise keep the tile from showing; another of
  the noise, finer still, tears the edges of cloudlets close overhead. The patch values are spread evenly over [0, 1], so coverage behaves the same with every seed.
- **Distance.** The mip is chosen from what a texel covers of the sheet. Averaged lumps would fall below the
  threshold and thin out toward the horizon, so it softens and drops with the mip: at coverages of 0.42 and
  0.6 the mean stays within about 6% up to a footprint of 2 km. Low in the sky a texel covers a long thin
  strip of the sheet; up to four looks along it keep the cloudlets sharp across it.
- **Light.** Droplets have a strong forward lobe and no halo, so cloudlets shine near the sun. Three orders
  of scattering, each weaker, less forward and less shaded; the second and third grow with the cloudlet's
  own depth, so thin ones take the sky's blue and thick ones are white and shade themselves a little. The
  sky's light comes from all around, the low sky and the haze below included.
- **Order.** `cloudSheetsWithCloud` (`lib/cloud_sheet_layers.slangh`) layers both sheets and the clouds by
  where the eye is. From the ground the altocumulus lies before the cirrus and behind the marched clouds; an
  eye above a sheet sees it before what is below it.
- **Sun.** `cloud_cirrus_shadow` writes its beam depth into the second channel of the cirrus's layer of the
  cloud shadow map, over a window of its own. The cirrus also shades the altocumulus by its mean.
- **Off.** No pass runs for it, no memory is held, and the picture is the same bit for bit. With only the
  cirrus on, the shared passes test one constant.

## Rules

1. **No host types cross the boundary.** No DXVK, Vulkan, D3D or ImGui types in public headers except the optional backends.
2. **The library never owns the frame.** The host calls it; it never calls back into the host except through `IGpu`.
3. **Explicit access, explicit barriers.** Every dispatch declares read/write per resource (by binding kind), and NUMOS calls `IGpu::barrier()` where the Remix integration emitted one, which covers its read-after-write hazards. A host without hazard tracking honours `barrier()` and orders its transfers; DXVK-based hosts also get the tracking for free.
4. **One shared args layout.** `AtmosphereArgs` is shared C++/Slang, guarded by a size and offset check, and is bound as its own constant buffer, never embedded in a host struct.
5. **Shared C++/Slang headers live in `namespace numos`** in C++, so they cannot collide with a host's own `vec3` or `mat4`.
6. **Pixel parity first.** Until the viewer and the Remix adapter match the imported Remix output, changes are structural only. Look changes come after.

## Layout

```
include/numos/        public C++ API (renderer.h, settings.h, gpu.h, shaders.h, weather.h, seed.h, math.h)
src/                  core (CPU) and pass orchestration
shaders/numos/passes/ compute passes (*.comp.slang)
shaders/numos/lib/    shared shader code and shared C++/Slang headers
shaders/numos/util/   vendored math/colour/camera helpers (from Remix, MIT)
shaders/numos/host/   functions host shaders call
backends/vulkan/      reference IGpu implementation
viewer/               standalone test app
tools/                shader build, binding-table generator
```

## Order of work

1. Restructure the shader tree under `shaders/numos/` (output stays byte-identical).
2. Shared headers: `namespace numos`, own math types, no DXVK.
3. Settings struct with defaults and key table.
4. CPU core: port of the args packing and frame state.
5. `IGpu` plus pass orchestration: port of the dispatch code.
6. Weather blender and presets.
7. Vulkan backend and viewer.
8. Remix adapter, in Remix.
