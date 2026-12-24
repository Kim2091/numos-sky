// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// NUMOS renderer: the per-frame entry point a host drives (DESIGN.md "Frame flow").
//
//   renderer.setSettings(settings);                 // any time; read at the next beginFrame
//   renderer.beginFrame(gpu, inputs);               // CPU state + pre-scene GPU work (LUTs, bakes)
//   ... host renders its scene, producing linear view Z ...
//   renderer.dispatchPostDepth(gpu, linearViewZ, miss); // screen clouds, near-field haze
//   const FrameOutputs& out = renderer.outputs();   // textures/samplers/args to bind, lights to add
//
// All GPU work is recorded through the IGpu passed in; NUMOS never touches the host API itself.
//
// Frame contract:
// - Call beginFrame and then dispatchPostDepth exactly once each per rendered frame, in that order,
//   with the same IGpu, both while that IGpu is recording the frame's command stream. The cloud
//   pass's temporal history assumes one dispatchPostDepth per beginFrame.
// - outputs() after beginFrame: args, the LUTs and maps, samplers, lights[], radianceScale, night sky.
//   After dispatchPostDepth: also cloudRender / cloudDepth and the aerial perspective's near field
//   (apNearScatter, apFroxelLighting / apFroxelAux) for this frame; between the two calls those hold
//   the previous frame's. The reference stays valid
//   for the Renderer's lifetime; its contents change at the next beginFrame.
// - Every GpuHandle in FrameOutputs belongs to NUMOS: never destroy or write it. Handles may change
//   from one frame to the next (a resolution or setting change re-creates a texture; the old one is
//   passed to IGpu::destroy, which defers the free), so read them again every frame.
// - NUMOS emits IGpu::barrier() between its own dependent passes, and once at the start of
//   dispatchPostDepth (which covers the host's linearViewZ write for a host that honours barrier()).
//   It emits none after its last pass: before the host's own shaders read the outputs, the host
//   needs a barrier (or automatic hazard tracking).
//
// Threading: a Renderer is not thread-safe. Call all its methods from one thread at a time, normally
// the thread recording the IGpu (IGpu calls happen synchronously inside beginFrame,
// dispatchPostDepth and releaseGpuResources, on the calling thread). Separate Renderer instances are
// independent, apart from requestLightningStrike (process-wide) and one-shot log messages. The
// settings functions (settings.h) are pure and may run on any thread.

#include <cstdint>
#include <memory>
#include <string>

#include "numos/gpu.h"
#include "numos/math.h"
#include "numos/settings.h"
#include "numos/lib/atmosphere_args.h"
#include "numos/lib/cloud_lens.h"
#include "numos/lib/haze_v3_volume.h"
#include "numos/util/camera.h"

namespace numos {

struct WeatherSnapshot;  // numos/weather.h

// A positional light for the aerial perspective's near field (local-light glow in the air and fog).
// NUMOS reduces every emitter to an area-matched sphere (AerialPerspectiveLight in
// lib/aerial_perspective_light.h).
struct LocalLight {
  enum class Type : uint8_t { Sphere, Rect, Disk, Cylinder };
  Type    type = Type::Sphere;
  Vector3 position;              // world units, render space
  // Physical, not pre-exposed (NUMOS applies FrameOutputs::radianceScale itself); already scaled for
  // volumetrics (Remix: radiance * volumetric scale).
  Vector3 radiance;
  float   radius = 0.0f;         // Sphere: radius. Cylinder: radius.
  Vector2 dimensions;            // Rect: full width/height. Disk: half extents.
  float   axisLength = 0.0f;     // Cylinder
  // Optional spot shaping.
  bool    shaped = false;
  Vector3 shapingDirection;
  float   cosConeAngle = 0.0f;
  float   coneSoftness = 0.0f;
  float   focusExponent = 0.0f;
  // Optional shaping (a gobo) for the haze: the light's layer in FrameInputs::lightShapingAtlas, -1 for
  // none. The layer maps directions in the cone's frame, x along shapingTangent (perpendicular to
  // shapingDirection), y along cross(shapingDirection, shapingTangent), each as tan(angle) over
  // tan(cone half-angle), onto [-1, 1] (uv = 0.5 + 0.5 x). Only for shaped lights.
  int32_t shapingLayer = -1;
  Vector3 shapingTangent;
};

// Where a magnifier lens sits in one frame (Lens). Render space, world units.
struct LensGeometry {
  Vector3 eyepieceCenter;
  float   eyepieceRadius = 0.0f;  // a rectangle's half height
  // A rectangle's half width over its half height; 0 for a circular eyepiece.
  float   apertureAspect = 0.0f;
  Vector3 axis;                   // normalized, pointing out of the objective
  Vector3 right;                  // a rectangle's half-width direction: normalized, perpendicular to the axis
  Vector3 up;                     // a rectangle's half-height direction: normalized, perpendicular to the axis
  Vector3 objectiveCenter;        // where the magnified rays start
  float   magnification = 1.0f;
};

// A magnifier in front of the camera, such as a telescopic sight (DESIGN.md "Lenses"). A camera ray
// that meets the eyepiece plane inside the eyepiece leaves the objective with the tangent of its
// angle to the axis divided by the magnification. The screen clouds are marched along those rays
// and their history is reprojected through the lens. The host's linear view Z of a lens pixel is
// its virtual distance (the camera ray's distance to the eyepiece plane plus the distance from the
// objective to the surface) times the camera ray's cosine to the forward axis.
struct Lens {
  bool active = false;          // the lens exists this frame, at `current`
  bool previousActive = false;  // a lens was in this slot on the previous frame, at `previous`
  // `previous` is the same lens as `current` and its image may keep its history (no cut, no zoom jump).
  bool historyValid = false;
  LensGeometry current;
  LensGeometry previous;
};

static constexpr uint32_t kMaxLenses = CLOUD_MAX_LENSES;

// Fog volumes the v3 haze uses at once (the nearest in view), and at most in one block of its grid.
static constexpr uint32_t kFogVolumeLimit = HAZE_MAX_VOLUMES;
static constexpr uint32_t kFogVolumeBlockCap = HAZE_VOLUME_BLOCK_CAP;

// A local fog volume for the v3 haze (rtx.atmosphere.hazeMode 1 and 2): a box or an ellipsoid with soft
// edges and its own fog, for rooms, basements, smoke and modder-placed mist. Render space, world units.
struct FogVolume {
  enum Shape : uint32_t { Box = 0, Ellipsoid = 1 };
  enum Blend : uint32_t {
    Add = 0,       // adds its fog to the fog around it
    Subtract = 1,  // removes `subtractShare` of the fog inside it (keeps fog out of a room)
    Replace = 2,   // replaces the fog inside it with its own
  };
  Vector3  center;
  // The half extents as vectors (the volume's rotation and size). A sphere: three equal, orthogonal axes.
  Vector3  halfAxisX = Vector3(1.0f, 0.0f, 0.0f);
  Vector3  halfAxisY = Vector3(0.0f, 1.0f, 0.0f);
  Vector3  halfAxisZ = Vector3(0.0f, 0.0f, 1.0f);
  uint32_t shape = Ellipsoid;
  uint32_t blend = Add;
  float    softness = 0.25f;         // the edge's fade, as a share of the half size (0-1)
  float    visibilityMeters = 50.0f; // its fog's visibility (2% contrast) in meters; Add and Replace
  float    subtractShare = 1.0f;     // Subtract: the share of the fog removed (0-1)
  Vector3  albedo = Vector3(0.9f, 0.9f, 0.9f);
  float    anisotropy = 0.3f;
  Vector3  emission;                 // emitted radiance per meter of its fog (fire, glowing gas)
  Vector3  ambient;                  // isotropic radiance its fog scatters (light bounced around a room)
};

// Copied by beginFrame. The pointers in it (localLights, fogVolumes, groundPoints, weather) must stay valid
// until dispatchPostDepth of the same frame returns.
struct FrameInputs {
  uint32_t frameIndex = 0;          // increments by one per rendered frame
  float    deltaSeconds = 0.0f;     // seconds since the previous frame (drives wind, time of day, lightning)
  bool     cameraCut = false;       // history reset this frame (teleport, load)
  uint32_t lastCameraCutFrame = 0;  // frameIndex of the most recent cut
  // The world under the camera may be a different one this frame (a save loaded, an interior or
  // another worldspace entered), even if the camera barely moved: places at the same coordinates can
  // be unrelated. Discards what NUMOS measured about the world (the ground field). NUMOS also assumes
  // this on its own when the cloud anchor jumps (rtx.atmosphere.cloudAnchorCutKm); a camera cut alone
  // does not imply it.
  bool     worldChanged = false;

  // The camera is inside an interior cell (a room with no sky of its own). The host may keep its last exterior
  // weather indoors so leaving does not flash; with this set NUMOS still drops what has no place indoors:
  // cloud layer 2, a ground-hugging deck that would sit inside the room. The v3 haze takes the interior's own
  // fog (Interior Fog Visibility, or hostFogVisibilityWorldUnits) instead of the exterior's height fog and freezes
  // the ground level. It does NOT drop the sun or the sky: rooms have windows, and the scene's visibility of the
  // sun and sky (Scene Shadows) keeps their light where it comes in. Only `sealed`, or a frame with nothing to
  // measure that visibility by (no opaqueTlas, or Scene Shadows off), takes them out of the haze.
  bool     interior = false;
  // With `interior`: the host has checked that this interior lets no daylight in (no open window, door or
  // hole to the outside). The haze then takes no sun or sky light in it, whatever the scene's rays find through
  // gaps in the walls or geometry the host left out. Leave it false when unsure: a false "sealed" darkens a lit
  // room, a missing one only costs the measurement's own leaks.
  bool     sealed = false;
  // A fog the host's game draws (Remix: the D3D9 fixed-function fog), as a visibility in world units (the
  // distance at which contrast falls to 2 %), 0 for none, and its colour (linear, 0-1). NUMOS converts the
  // distance with the haze's scale (unitsPerMeter x hazeWorldScale), like every other host length. The v3 haze's fog is at least this dense: outdoors at the
  // fog's base max(Fog Visibility, this), in an interior max(Interior Fog Visibility, this); its tint follows
  // the denser of the two. The host smooths it; NUMOS takes it as given.
  float    hostFogVisibilityWorldUnits = 0.0f;
  Vector3  hostFogColor = Vector3(1.0f, 1.0f, 1.0f);

  // Camera. `camera` is the shader constant block NUMOS binds; makeCamera() builds one from plain
  // matrices for hosts that have no such struct. Positions are in render space (world units).
  // Matrices are column-major (element (row r, column c) at m[c * 4 + r]) and act on column vectors.
  Camera  camera {};
  Vector3 cameraPosition;           // the viewpoint being rendered (free camera included)
  Vector3 cameraPositionGame;       // the game's own camera (equals cameraPosition without a free camera)
  Vector3 cameraForward;            // normalized, render space
  // Must equal camera.viewToWorld / camera.projectionToView (unjittered); used on the CPU.
  float   viewToWorld[16] = {};
  float   projectionToView[16] = {};

  // Conventions. Every length and position in these inputs (and in FrameOutputs, linearViewZ and
  // the host shader API) is in the host's world units; NUMOS converts them with one factor, game
  // units per NUMOS metre = unitsPerMeter (or hostUnitsPerMeter) x rtx.atmosphere.worldScale
  // (FrameOutputs::args.worldUnitsPerKm / 1000). Radiances need no conversion.
  bool    zUp = false;              // engine up axis is Z (else Y)
  float   hostUnitsPerMeter = 0.0f; // fallback when rtx.atmosphere.unitsPerMeter is 0 (Remix: 100 * rtx.sceneScale)
  bool    hasWorldOrigin = false;   // host renders around a moving origin: world = render + worldOrigin
  Vector3 worldOrigin;

  uint32_t renderWidth = 0;         // internal render resolution (cloud screen pass extent)
  uint32_t renderHeight = 0;
  // The resolution the host's upscaler outputs (0: the render resolution, no upscaling). With the render
  // resolution it sets the automatic screen-cloud march rate (rtx.atmosphere.cloudMarchRate = 0).
  uint32_t outputWidth = 0;
  uint32_t outputHeight = 0;

  // Optional host resources.
  GpuHandle opaqueTlas = 0;         // scene TLAS for the aerial perspective's sun, sky and light visibility and the
                                    // ground probes (groundLevelAuto); 0 = unshadowed, no probes
  GpuHandle blueNoise = 0;          // Texture2DArray R8, 128x128x64 blue noise (Remix's asset); 0 = NUMOS's own copy
  // The haze's light shaping atlas (Texture2DArray RGBA, square layers with mips; LocalLight::shapingLayer),
  // filled by the host each frame. 0 = no light has shaping.
  GpuHandle lightShapingAtlas = 0;
  uint32_t  lightShapingLayers = 0;  // layers in use
  uint32_t  lightShapingSize = 0;    // a layer's top mip size in texels
  const LocalLight* localLights = nullptr;
  uint32_t localLightCount = 0;
  // Local fog volumes for the v3 haze (FogVolume). The kFogVolumeLimit nearest in view are used.
  // In priority order, lowest first: where more than kFogVolumeBlockCap volumes overlap, the highest-priority
  // ones are kept, and the kept ones are added up from the lowest.
  const FogVolume* fogVolumes = nullptr;
  uint32_t fogVolumeCount = 0;
  // Optional points on the ground (render space), for rtx.atmosphere.groundLevelAuto: a host that
  // knows its terrain (a heightfield query under and around the player) passes some each frame. They
  // join NUMOS's own probes against opaqueTlas, or stand in for them without a TLAS.
  const Vector3* groundPoints = nullptr;
  uint32_t groundPointCount = 0;
  // Optional, for the ground probes against opaqueTlas: the instance mask bits, in the host's own
  // convention, of surfaces that are ground although they are not in the opaque bit (0x08, the mask of
  // every NUMOS ray against opaqueTlas). A host whose water surfaces are instances under another bit
  // names that bit here, and the measured level by a lake or the sea is the water's and not the bed's.
  // Whatever else shares the bit (glass, say) then counts as well, as a roof does: it lies above the
  // ground and the measurement takes the low of what it sees. Do not name bits that hold particles,
  // decals or anything that can lie under the ground. 0 = opaque instances only.
  uint32_t groundSurfaceMask = 0;
  bool     hostSkyOverride = false; // a host sky (dome light) replaces the atmosphere: aerial perspective off
  float    volumetricsHandoffWorldUnits = 0.0f; // host froxel volumetrics range; aerial perspective starts here (0 = none)
  // The host writes FrameOutputs::apLightInjection each frame (its own local-light sampling, e.g.
  // Remix's volume ReSTIR); NUMOS adds it to the near field the next frame. See numos_host.slangh.
  bool     hostLocalLightInjection = false;
  // The host reads FrameOutputs::apNearScatter under haze v3 only through the shader helpers (hazeNearLookup,
  // numosEvaluateHaze/numosApplyHaze, hazeGlow, hazeIntegratedRead), never as a plain texture. Only then does
  // rtx.atmosphere.hazeSunPhasePerPixel take effect: it doubles the volume's depth and puts the sun's lobes,
  // without their phase, into its second half (args.hazeSunLobe).
  bool     hostReadsSunLobe = false;
  bool     debugViewActive = false; // keep the cloud screen pass running for host debug views

  // Magnifier lenses by slot. A lens keeps its slot while it exists, and a lens that disappeared
  // keeps previousActive for one frame, so the pixels it covered drop their history. Without a lens
  // the screen clouds skip every lens test.
  Lens     lenses[kMaxLenses];

  const WeatherSnapshot* weather = nullptr; // blended weather, or null to use Settings alone

  // A lightning strike this frame (a scripted strike, or a test), on top of the automatic ones
  // (lightningStrikesPerMinute); ignored while lightningEnable is off. At lightningStrikePosition
  // (render space) when lightningStrikeAtPosition, else placed as an automatic strike is.
  bool     lightningStrike = false;
  bool     lightningStrikeAtPosition = false;
  Vector3  lightningStrikePosition;
};

// A directional or point light NUMOS wants in the host's scene (sun, moons, lightning).
struct EmittedLight {
  enum class Type : uint8_t { Distant, Sphere };
  Type    type = Type::Distant;
  bool    active = false;           // false: remove/hide the host light for this slot
  Vector3 direction;                // Distant: propagation direction, render space
  float   halfAngle = 0.0f;         // Distant: angular radius (radians)
  Vector3 position;                 // Sphere: render space
  float   radius = 0.0f;            // Sphere
  Vector3 radiance;                 // pre-exposed (x FrameOutputs::radianceScale), Remix light convention
  bool    cloudShadowed = false;    // host shaders apply the cloud shadow (sampleCloudGroundShadowFromMap) to this light
};

struct FrameOutputs {
  AtmosphereArgs args {};           // bind as its own constant buffer for host shaders
  // Textures (0 when not produced this frame).
  GpuHandle transmittanceLut = 0, multiscatteringLut = 0, skyViewLut = 0;
  GpuHandle cloudSkyTransmittanceLut = 0;
  GpuHandle cloudShadowMap = 0;  // the cloud sun-space shadow map (Texture3D, RG16F); see numos_host.slangh
  GpuHandle cloudSecondaryLut = 0;
  GpuHandle cloudRender = 0, cloudDepth = 0;
  // Aerial perspective (docs/aerial-perspective-v2.md): near-field in-scatter, far-field LUT, the
  // near field's radiance cache (for numosAirSegment) and the host's local-light injection target.
  GpuHandle apNearScatter = 0, apFarScatter = 0, apFarTransmittance = 0;
  GpuHandle apFroxelLighting = 0, apFroxelAux = 0, apLightInjection = 0;
  // Structured buffers for the composite's per-pixel local-light glow (AerialPerspectiveLight[],
  // and uint cluster lists whose per-tile part apLightTileOffset addresses). Always valid while the
  // aerial perspective runs; args.apLocalLightCount gates their use.
  GpuHandle apLights = 0, apLightClusters = 0;
  // Per froxel column (Texture2D, R32F): the deepest visible surface of its screen tile, forward
  // distance in world units, 1e30 where the tile sees the sky. The near-field composite's
  // depth-aware upsample reads it (the numosApplyAerialPerspective overload that takes apTileDepth).
  GpuHandle apTileDepth = 0;
  // Haze v3 reference mode (Texture2D, RGBA32F, render resolution): per pixel, the reference's summed
  // in-scatter over the near field in rgb and the frames summed in a. 0 outside the reference mode.
  // In v3 and reference modes apNearScatter names the v3 integrated volume (lib/haze_v3.slangh). While
  // args.hazeSunLobe is set it is twice as deep (the sun's lobes in the second half): read it only through
  // the helpers (hazeIntegratedZ, hazeIntegratedRead), see FrameInputs::hostReadsSunLobe.
  GpuHandle hazeReference = 0;
  // Haze v3 with Scene Shadows and a TLAS (Texture3D, RGBA16F, froxel columns x (HAZE_FAR_SUN_SAMPLES + 1)):
  // the sun's visibility of the air past the froxel range, which numosApplyHaze's hazeFarSun takes. 0, with
  // args.hazeFarSunShadow 0, when this frame's dispatchPostDepth did not write it.
  GpuHandle hazeFarSun = 0;
  // Haze v3 fog light table (rtx.atmosphere.hazeFogLightTable; Texture2D, RGBA32F, lib/haze_v3_fog_light_table.h):
  // the sky and diffusion part of the fog's light per fog height, written this frame by computeLuts. Bind it as
  // AtmosphereFogLightTable and define ATMOSPHERE_FOG_LIGHT_TABLE_AVAILABLE in the shaders that call numosHazeFarFog,
  // numosHazeSkyFog, numosHazeFogCloud, numosEvaluateHaze / numosApplyHaze or numosHazeSegment
  // (shaders/numos/host/numos_host.slangh), and they read it instead of the full model. 0, with args.hazeFogLightTable
  // 0, when the setting is off or this frame wrote none; bind any 2D float4 texture then (nothing reads it).
  GpuHandle hazeFogLightTable = 0;
  // Haze v3 rolling fog noise volume (rtx.atmosphere.hazeRollNoiseTexture; Texture3D, R8 unorm, lib/haze_v3_roll_noise.h):
  // the rolling fog's noise, baked once, which this frame's lit medium read instead of the hashed noise. Bind it as
  // AtmosphereHazeRollNoise and define ATMOSPHERE_HAZE_ROLL_NOISE_AVAILABLE in the shaders that call numosApplyHaze
  // (shaders/numos/host/numos_host.slangh), and the per-pixel lamp glow takes the same wisps. 0, with args.hazeRollNoise
  // 0, when the setting is off; bind any 3D float texture then (nothing reads it).
  GpuHandle hazeRollNoise = 0;
  // Haze v3 cloud fog shortcut (rtx.atmosphere.hazeCloudFogShortcut): true while the setting is on under v3 haze. A host
  // then runs the shaders that call numosApplyCloudComposite in a version built with ATMOSPHERE_HAZE_CLOUD_FOG_SHORTCUT
  // defined (shaders/numos/host/numos_host.slangh): a cloud far above the fog takes the sky's fog (numosHazeSkyFog), which
  // the haze composite then reuses, instead of the fog to the cloud worked out again. Without the define (and while
  // this is false) the cloud composite compiles and runs as before. With the fog light table bound the table form does
  // this already, so the define changes nothing while the table is on.
  bool hazeCloudFogShortcut = false;
  // Haze v3 sky fog LUT (rtx.atmosphere.hazeSkyFogLut; Texture2D, RGBA32F, lib/haze_v3_sky_fog_lut.h): the fog past the
  // froxel range per direction for this frame's camera, written this frame by computeLuts. Bind it as
  // AtmosphereHazeSkyFogLut and define ATMOSPHERE_HAZE_SKY_FOG_LUT_AVAILABLE in the shaders that call numosEvaluateHaze
  // / numosApplyHaze or numosApplyCloudComposite (shaders/numos/host/numos_host.slangh), and sky pixels and the fog over
  // clouds read it instead of the far fog's nodes. 0 when the setting is off or this frame wrote none: bind a 1x1
  // stand-in then (the readers see its size and work the fog out as before), or run a version without the define.
  GpuHandle hazeSkyFogLut = 0;
  // The light shaping atlas the haze reads (FrameInputs::lightShapingAtlas, or a 1x1 white stand-in), for
  // the composite's per-pixel glow (numosApplyHaze), and a linear, clamped, mipmapped sampler for it.
  GpuHandle hazeShapingAtlas = 0;
  GpuHandle hazeShapingSampler = 0;
  // Haze v3: the local fog volumes (a constant buffer, ConstantBuffer<HazeFogVolumeList>, args.hazeVolumeCount of
  // them) and which of them may touch each block of the haze grid (StructuredBuffer<uint2>, lib/haze_v3_volume.h),
  // for the composite's per-pixel lamp glow (the numosApplyHaze overloads that take them), so lamp halos agree with
  // the froxels inside fog and clearing volumes. The mask is written by dispatchPostDepth while args.hazeVolumeCount
  // is not 0, and read only then. Both 0 outside haze v3; bind any constant and any structured buffer then.
  GpuHandle hazeVolumes = 0;
  GpuHandle hazeVolumeMask = 0;
  GpuHandle cloudNvdfSdf = 0, cloudDetailNoise3D = 0; // for debug views
  // Samplers.
  GpuHandle skyViewSampler = 0;     // linear, clamp
  GpuHandle cloudNoiseSampler = 0;  // linear, repeat, mips
  GpuHandle linearClampSampler = 0;
  bool cloudCompositeActive = false;
  // Pre-exposure (rtx.atmosphere.radianceAutoScale): every radiance NUMOS produces, in its textures,
  // through args in host shaders, and in lights[], is physical x radianceScale (a power of two, 1 in
  // daylight). Divide by it, or fold it into exposure; multiply the host's own lights by it.
  float radianceScale = 1.0f;
  // Night sky data (Renderer::setNightSkyAssets), for the host's sky shaders: the NightSky* globals
  // of numos_host.slangh. 0 until the assets are set and fully uploaded (args.nightSkyFlags bit 0).
  GpuHandle nightSkyStarCells = 0, nightSkyStars = 0, nightSkyMilkyWay = 0;  // structured buffers
  GpuHandle nightSkyStarlightLow = 0, nightSkyMoon = 0;                       // textures
  // Lights: [0] sun, [1..4] moons, [5] lightning. The lightning light is a sphere at the strike,
  // active only while a flash lasts (rtx.atmosphere.lightningSceneLight), carrying the same luminous
  // intensity as the flash NUMOS draws in the clouds and the haze; not cloudShadowed (it sits in the
  // cloud, which diffuses its light rather than blocking it).
  static constexpr uint32_t kSunLight = 0, kFirstMoonLight = 1, kLightningLight = 1 + kMaxMoons;
  EmittedLight lights[2 + kMaxMoons];
  // The ground level in force this frame, in the engine's own units along its up axis (the value
  // rtx.atmosphere.groundLevelWorldUnits would need to give the same result), and whether it was
  // measured from the scene (rtx.atmosphere.groundLevelAuto with data) or is the configured one.
  float groundLevelWorldUnits = 0.0f;
  // Photometry: NUMOS's illuminance unit in lux (and its radiance unit in cd/m^2): the real sun's
  // 1.27e5 lux over sunIlluminance x sunIntensity's luminance, the calibration the night sky is built
  // on. Physical: divide a host's pre-exposure out first. Hosts use it for photometers and to state
  // their own lights' calibration in physical units.
  float luxPerUnit = 1.0f;
  // rtx.atmosphere.nightGainStops as the factor in force this frame (1 by day, faded in through twilight).
  float nightGain = 1.0f;
  // The factors in force on the star field (Night Gain + Star Gain), the moonlight (Night Gain +
  // Moonlight Gain) and the moon discs on top of the moonlight (Moon Disc Gain), faded in the same way.
  float starGain = 1.0f;
  float moonlightGain = 1.0f;
  float moonDiscGain = 1.0f;
  bool  groundLevelMeasured = false;
  // The screen clouds' march stride this frame: 1 full rate, 2 quarter, 4 sixteenth (cloudMarchRate, or
  // its Auto choice).
  uint32_t cloudMarchStride = 1;
  // Local fog volumes (FrameInputs::fogVolumes and the test volume) this frame: given, in view, and used (the
  // kFogVolumeLimit nearest in view). Only the v3 haze uses them; under Legacy all but `offered` are 0.
  uint32_t fogVolumesOffered = 0;
  uint32_t fogVolumesInView = 0;
  uint32_t fogVolumesUsed = 0;
  // Blocks of the haze grid (8 x 8 froxels by one slice) where more than kFogVolumeBlockCap volumes touch and
  // the lowest-priority ones are left out, as last read back from the GPU (a few frames late). Over 0, the
  // host should tell the author that too many fog volumes stack in one place.
  uint32_t fogVolumeBlocksOverCap = 0;
  // The half march (cloudMarchRate 4, or Auto with cloudMarchHalfAuto): every other pixel in a
  // checkerboard each frame. cloudMarchStride is 1 then.
  bool cloudMarchHalf = false;
};

// The night sky's data (assets/nightsky/*.bin, built by tools/build_nightsky_assets.py). The host
// loads the files and passes their bytes; NUMOS copies them and streams them to the GPU over the next
// few frames (a few MB per frame). Missing pieces switch off what needs them: no stars without
// `stars` and `milkyWay` and `starlightLow`; the moon falls back to a uniform albedo without `moon`.
struct NightSkyAssets {
  const void* stars = nullptr;        size_t starsSize = 0;
  const void* milkyWay = nullptr;     size_t milkyWaySize = 0;
  const void* starlightLow = nullptr; size_t starlightLowSize = 0;
  const void* moon = nullptr;         size_t moonSize = 0;
  // Optional surface maps for the game moons (Settings::moons[i]), in the moon.bin format; a game
  // moon without one wears `moon`. tools/build_nightsky_assets.py --custom-moon makes them.
  const void* gameMoons[kMaxMoons] = {}; size_t gameMoonSizes[kMaxMoons] = {};
  // True: that map's average color shows on the disc too (a red moon looks red), while its light keeps
  // moon<N>.color. False: the map only says where the surface is brighter or darker.
  bool gameMoonOwnColor[kMaxMoons] = {};
};

// What the renderer's own clocks have accumulated: with the Settings and the weather it fixes the
// exact sky (where every cloud is and how it has evolved, the moon and stars), so a seed (seed.h)
// can carry it. Opaque units: read it from one Renderer and give it to another.
struct SimulationState {
  float  cloudAdvectOffset[2] = {};    // the wind's accumulated drift of the cloud field
  float  cloudEvolutionOffset[2] = {}; // the clouds' accumulated evolution
  float  timeOfDayHours = 12.0f;       // the running time of day (timeCycleEnable)
  double animationSeconds = 0.0;       // the animation clock (star scintillation)
};

// The host creates one compute pipeline per pass from the built SPIR-V (passInfo()/loadPassSpirv() in
// shaders.h); NUMOS only references passes by index, through DispatchDesc::pass.
class Renderer {
public:
  Renderer();
  ~Renderer();
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;

  void setSettings(const Settings& settings);
  // Returns false (and logs why) for data that does not parse; what parsed is still used.
  bool setNightSkyAssets(const NightSkyAssets& assets);
  const Settings& settings() const;

  void beginFrame(IGpu& gpu, const FrameInputs& inputs);
  // `linearViewZ`: Texture2D<float> at renderWidth x renderHeight (FrameInputs), the scene's distance
  // along the camera forward axis in world units (sign ignored); texels >= `missLinearViewZ` are sky.
  // The screen clouds read it, and the aerial perspective's near field keeps its samples in front of
  // the surfaces it shows (0: no depth, the near field is then sampled through walls).
  void dispatchPostDepth(IGpu& gpu, GpuHandle linearViewZ, float missLinearViewZ);
  const FrameOutputs& outputs() const;

  // Destroys, through IGpu::destroy, every GPU resource NUMOS created (call before destroying the
  // IGpu, or on a device reset). Host-owned handles (FrameInputs, linearViewZ) are untouched. The
  // Renderer stays usable: the next beginFrame re-creates everything and re-uploads the night sky.
  // Settings and night sky data are kept; all other frame state (cloud motion, temporal histories,
  // time-of-day progress, lightning) restarts as for a new Renderer.
  void releaseGpuResources(IGpu& gpu);

  // Manual lightning strike (UI "Test Strike"); thread-safe. Process-wide: the next frame of any
  // Renderer consumes it (and drops it while lightningEnable is off).
  static void requestLightningStrike();

  // The renderer's own clocks (SimulationState). A set takes effect from the next beginFrame; pass a
  // camera cut that frame, since the temporal histories do not follow the jump.
  SimulationState simulationState() const;
  void setSimulationState(const SimulationState& state);

  struct Impl;
private:
  std::unique_ptr<Impl> m_impl;
};

// Builds the Camera constant block from plain matrices (column-major, render space).
// `prev*` describe the previous frame (pass the current ones on the first frame).
Camera makeCamera(const float worldToView[16], const float viewToProjection[16],
                  const float prevWorldToView[16], const float prevViewToProjection[16],
                  float jitterX, float jitterY, uint32_t width, uint32_t height,
                  float nearPlane, bool rightHanded);

} // namespace numos
