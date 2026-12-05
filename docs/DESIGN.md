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
| Cloud depth (`cloudDepth`) vs a surface: alpha-blend hit distance, fog in front of the cloud | in / out | `numosApplyCloudComposite` |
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

**Ground Level: Auto** (`rtx.atmosphere.groundLevelAuto`, default on) measures it instead:

- *Probes* (`ground_probe.comp`, only with a host TLAS): 64 rays a frame, straight down from 4 NUMOS
  km above the camera to 4 km below it, from points of an R2 sequence spread over a disc of 3 sigma
  around the camera with a density falling as 1 / r. Hosts that know their terrain can add
  `FrameInputs::groundPoints` (or use them alone, without a TLAS).
- *Only what the camera sees*: a probe hit counts only inside the cone around the camera's forward that
  holds the frustum, with nothing in the TLAS between the camera and the hit (a second ray). A host's TLAS
  holds what its frame drew: outside the frustum, or behind other geometry, the street or roof above may be
  culled, and the probe falls to the terrain or river bed below, which the low quantile took for the ground
  and which changed with every turn of the camera (haze redesign PT-22).
- *Readback*: the hits come back through a three-slot readback ring (`IGpu::readBuffer`, which never
  blocks) a few frames later. Each slot keeps the render-to-world offset of the frame that cast it,
  so the hits land in world coordinates even under a moving world origin or the camera-world
  override. The field lives on the CPU because the datum has CPU consumers (the args' camera
  altitude, the sky-view LUT key, lightning placement, "Center Layer at Player") and because a few
  frames of latency are irrelevant for something this smooth; a GPU-only field would have needed a
  second, GPU-side copy of every one of those.
- *A low statistic*: hits land in world-anchored cells of sigma / 2; a cell keeps its last 64 hits and
  takes their 25th percentile. Roofs, canopies and rocks are always above the ground, never below,
  and the ground between buildings and under trees is reached by most probes, so the low quantile
  measures the ground.
- *Heavy low-pass*: the field at a point is the normalized Gaussian convolution (sigma =
  `groundSmoothingMeters`, NUMOS metres, so it scales with World Scale) of the measured cells, pulled
  toward the mean of everything measured this session where no cell is near. Unmeasured places (no
  hit, beyond the loaded scene) carry no weight; far from every measurement the field is that mean, so
  it is defined everywhere and has no edges. Without any measurement the configured level is used.
- *Stability*: the field is a function of where, not when. A jump or a climb does not move the datum
  (it depends on horizontal position only), and walking moves it only as fast as the smoothed land
  rises. The only time dependence is a place's measurement improving: a new cell's weight fades in
  over 4 s and a refined estimate moves at most 20 NUMOS m/s. Within 2 s of a camera cut (load,
  teleport) both apply at once.
- *The level in force* follows the field only while the camera moves (half a true metre from where it last
  followed) or within 10 s of a cut, at most 4 true metres per second; standing still it is held, and a
  re-measurement (a new `groundSmoothingMeters`, which discards the field) glides instead of jumping. The level
  used is never above the camera's feet (1.7 true metres below the camera).
- *Interiors* (`FrameInputs::interior`): nothing is measured. The level is the floor the camera entered at
  (1.7 true metres below it), lowered as the camera goes down, so it is never above the camera. The field
  is discarded on leaving.
- *A different world*: when the cloud anchor jumps (`cloudAnchorCutKm`: a teleport, a load, an interior
  or another worldspace) or the host sets `FrameInputs::worldChanged`, the field is discarded (cells and
  session mean) and probes still in flight are dropped: places at the same coordinates can be unrelated
  (an interior under a city, the main menu's scene). Until fresh probes return (two or three frames)
  the configured level applies. A camera cut alone (another camera, a scope, a menu over the same
  world) keeps the field.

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
