// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// Tests of the shader library's own math, without a GPU. CMake builds them when it has a slangc: it
// compiles the transmittance, multiscattering and sky-view bakes and tests/shaders/shader_math.comp.slang
// to C++, and this runs them on the arguments the renderer uploads. `--report` prints the luminances
// the checks compare.
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "numos/gpu.h"
#include "numos/lib/aerial_perspective_binding_indices.h"
#include "numos/lib/aerial_perspective_light.h"
#include "numos/lib/atmosphere_args.h"
#include "numos/renderer.h"
#include "numos/settings.h"
#include "numos/shaders.h"
#include "numos/weather.h"

using namespace numos;

static int g_failures = 0;
static bool g_report = false;
#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      ++g_failures;                                                     \
    }                                                                   \
  } while (0)

namespace {

// What slangc's C++ prelude passes textures through: the same layouts and the same virtual order.
struct CpuTextureDimensions {
  uint32_t shape, width, height, depth, numberOfLevels, arrayElementCount;
};
struct CpuSampler { void* state; };
struct CpuTextureInterface {
  virtual CpuTextureDimensions GetDimensions(int mipLevel = -1) = 0;
  virtual void Load(const int32_t* v, void* out, size_t size) = 0;
  virtual void Sample(CpuSampler sampler, const float* uv, void* out, size_t size) = 0;
  virtual void SampleLevel(CpuSampler sampler, const float* uv, float level, void* out, size_t size) = 0;
  virtual void* refAt(const uint32_t* v) = 0;
};

// One mip, four float channels, linear filtering; clamps, or repeats for the noise volumes.
class Image final : public CpuTextureInterface {
public:
  Image(uint32_t w, uint32_t h, uint32_t d, float fill, bool repeat = false, bool volume = false)
    : m_w(w), m_h(h), m_d(d), m_repeat(repeat), m_volume(volume), m_texels(size_t(w) * h * d * 4, fill) {}

  CpuTextureDimensions GetDimensions(int) override { return { 0u, m_w, m_h, m_d, 1u, 1u }; }
  void Load(const int32_t* v, void* out, size_t size) override {
    std::memcpy(out, texel(v[0], v[1], m_volume ? v[2] : 0), size);
  }
  void Sample(CpuSampler s, const float* uv, void* out, size_t size) override { SampleLevel(s, uv, 0.0f, out, size); }
  void SampleLevel(CpuSampler, const float* uv, float, void* out, size_t size) override {
    const float p[3] = { uv[0] * float(m_w) - 0.5f, uv[1] * float(m_h) - 0.5f, m_volume ? uv[2] * float(m_d) - 0.5f : 0.0f };
    const int base[3] = { int(std::floor(p[0])), int(std::floor(p[1])), int(std::floor(p[2])) };
    float value[4] = {};
    for (int k = 0; k < (m_volume ? 8 : 4); ++k) {
      float weight = 1.0f;
      for (int a = 0; a < (m_volume ? 3 : 2); ++a) {
        const float f = p[a] - float(base[a]);
        weight *= ((k >> a) & 1) ? f : 1.0f - f;
      }
      const float* t = texel(base[0] + (k & 1), base[1] + ((k >> 1) & 1), base[2] + ((k >> 2) & 1));
      for (int c = 0; c < 4; ++c) {
        value[c] += weight * t[c];
      }
    }
    std::memcpy(out, value, size);
  }
  void* refAt(const uint32_t* v) override { return texel(int(v[0]), int(v[1]), m_volume ? int(v[2]) : 0); }

private:
  int address(int v, uint32_t n) const {
    return m_repeat ? ((v % int(n)) + int(n)) % int(n) : std::min(std::max(v, 0), int(n) - 1);
  }
  float* texel(int x, int y, int z) {
    return &m_texels[((size_t(address(z, m_d)) * m_h + address(y, m_h)) * m_w + address(x, m_w)) * 4];
  }
  uint32_t m_w, m_h, m_d;
  bool m_repeat, m_volume;
  std::vector<float> m_texels;
};

struct Group {
  uint32_t start[3];
  uint32_t end[3];
};
using Entry = void (*)(Group*, void*, void*);

Entry loadEntry(const std::string& name) {
  const std::string path = std::string(NUMOS_SHADER_MATH_DIR) + "/numos_cpu_" + name + ".dll";
  const HMODULE module = LoadLibraryA(path.c_str());
  return module ? reinterpret_cast<Entry>(GetProcAddress(module, "main_0")) : nullptr;
}

// Runs every group, a band of rows per hardware thread (at most four).
void run(Entry entry, void* globals, uint32_t groupsX, uint32_t groupsY) {
  const uint32_t threads = std::min(4u, std::max(1u, std::thread::hardware_concurrency()));
  std::vector<std::thread> pool;
  for (uint32_t t = 0; t < threads; ++t) {
    pool.emplace_back([=] {
      Group g { { 0u, groupsY * t / threads, 0u }, { groupsX, groupsY * (t + 1u) / threads, 1u } };
      entry(&g, nullptr, globals);
    });
  }
  for (std::thread& t : pool) {
    t.join();
  }
}

// Keeps the constants of the far-field dispatch: the arguments the aerial perspective runs on.
class ArgsGpu final : public IGpu {
public:
  AtmosphereArgs aerial {};
  GpuHandle createTexture(const TextureDesc&) override { return m_next++; }
  GpuHandle createBuffer(const BufferDesc&) override { return m_next++; }
  GpuHandle createSampler(const SamplerDesc&) override { return m_next++; }
  void destroy(GpuHandle) override {}
  ConstantsRegion uploadConstants(const void* data, size_t size) override {
    const GpuHandle handle = m_next++;
    if (size == sizeof(AtmosphereArgs)) {
      std::memcpy(&m_uploads[handle], data, size);
    }
    return { handle, 0, size };
  }
  void updateBuffer(GpuHandle, size_t, size_t, const void*) override {}
  void copyBuffer(GpuHandle, size_t, GpuHandle, size_t, size_t) override {}
  void copyTexture(GpuHandle, GpuHandle) override {}
  void clearTexture(GpuHandle, const float*) override {}
  void uploadTexture(GpuHandle, uint32_t, const void*, size_t) override {}
  void dispatch(const DispatchDesc& d) override {
    if (d.pass != uint32_t(PassId::aerial_perspective_far)) {
      return;
    }
    for (uint32_t i = 0; i < d.bindingCount; ++i) {
      if (d.bindings[i].slot == AP_FAR_ATMOSPHERE_ARGS) {
        aerial = m_uploads[d.bindings[i].resource];
      }
    }
  }
  void barrier() override {}
  bool readBuffer(GpuHandle, void*, size_t) override { return false; }

private:
  GpuHandle m_next = 2;
  std::unordered_map<GpuHandle, AtmosphereArgs> m_uploads;
};

struct Frame {
  AtmosphereArgs host;    // FrameOutputs::args
  AtmosphereArgs aerial;  // what the aerial perspective and the cloud passes get
  Camera camera;
};

Settings fogScene(float sunElevation) {
  Settings s;
  applyWeather(weatherPreset(WeatherPreset::Fog, s), s);
  s.unitsPerMeter = 1.0f;
  s.sunElevation = sunElevation;
  s.realMoonEnabled = false;
  s.aerialPerspectiveLocalLights = false;
  return s;
}

Frame makeFrame(const Settings& s) {
  ArgsGpu gpu;
  Renderer renderer;
  renderer.setSettings(s);
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  FrameInputs in;
  in.frameIndex = 1;
  in.deltaSeconds = 1.0f / 60.0f;
  in.cameraCut = true;
  in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
  in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
  in.cameraPositionGame = in.cameraPosition;
  in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
  std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
  std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
  in.renderWidth = 64;
  in.renderHeight = 32;
  renderer.beginFrame(gpu, in);
  renderer.dispatchPostDepth(gpu, 0, 1e9f);
  return { renderer.outputs().args, gpu.aerial, in.camera };
}

float luminance(vec4 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }

// The values of tests/shaders/shader_math.comp.slang.
enum class Case : uint32_t { Segment, Sky, FarFog, Extinction, Cloud, Composite, AirSegment, Pixel, Ray };

const uint32_t kWithCloudDepth = 1u, kWithTileDepth = 2u;

struct CaseConstants {
  vec4 a, b, c;
  uint32_t mode, flags, pixelX, pixelY;
};

struct Results {
  vec4 v[8];
};

// The slices of a test's air column: fine enough that the filtered reads follow its exponentials.
const uint32_t kColumnSlices = 1024u;

// The bakes of one frame and the test shader over them.
class World {
public:
  std::vector<AerialPerspectiveLight> lights { AerialPerspectiveLight {} };
  std::vector<uint32_t> clusters { std::vector<uint32_t>(4096, 0u) };
  // What Case::Pixel composites: one cloud texel and one column of each air volume.
  Image cloudRender { 1, 1, 1, 0.0f }, cloudDepth { 1, 1, 1, 0.0f }, tileDepth { 1, 1, 1, 1e30f };
  Image nearScatter { 1, 1, kColumnSlices, 0.0f, false, true };
  Image farScatter { 1, 1, kColumnSlices, 0.0f, false, true };
  Image farTransmittance { 1, 1, kColumnSlices, 1.0f, false, true };
  // The haze's scene visibility the cloud march reads with AP_CLOUD_SCENE_SHADOW: sun in A, sky in R.
  Image sceneSun { 1, 1, 1, 1.0f, false, true }, sceneSky { 1, 1, 1, 1.0f, false, true };
  uint32_t flags = 0u, pixelX = 32u, pixelY = 16u;

  static bool load() {
    s_transmittance = loadEntry("transmittance");
    s_multiscattering = loadEntry("multiscattering");
    s_skyView = loadEntry("sky_view");
    s_math = loadEntry("shader_math");
    return s_transmittance && s_multiscattering && s_skyView && s_math;
  }

  // The sky view at a quarter of its resolution (times skyScale); the tests' scenes all share one
  // atmosphere, so also one transmittance and one multiscattering bake.
  explicit World(const Frame& frame, uint32_t skyScale = 1u)
    : m_skyView(128 * skyScale, 64 * skyScale, 1, 0.0f),
      m_black(1, 1, 1, 0.0f), m_blackVolume(1, 1, 1, 0.0f, true, true), m_blueNoise(1, 1, 1, 0.5f, true, true),
      m_noBody(1, 1, 1, 10.0f, true, true), m_noise(1, 1, 1, 0.5f, true, true),
      m_clearVolume(1, 1, 1, 1.0f, false, true), m_camera(frame.camera) {
    alignas(16) AtmosphereArgs args = frame.host;
    static Image transmittance(512, 128, 1, 0.0f);
    static Image multiscattering(32, 64, 1, 0.0f);
    static bool baked = false;
    m_transmittance = &transmittance;
    m_multiscattering = &multiscattering;
    if (!baked) {
      baked = true;
      bakeShared(args);
    }
    args.skyViewLutWidth = 128u * skyScale;
    args.skyViewLutHeight = 64u * skyScale;
    {
      struct {
        const AtmosphereArgs* args; CpuTextureInterface* t; CpuTextureInterface* ms; CpuSampler s;
        CpuTextureInterface* out; CpuTextureInterface* stars;
      } g { &args, m_transmittance, m_multiscattering, {}, &m_skyView, &m_black };
      run(s_skyView, &g, 8 * skyScale, 4 * skyScale);
    }
  }

  void bakeShared(const AtmosphereArgs& args) {
    {
      struct { const AtmosphereArgs* args; CpuTextureInterface* out; } g { &args, m_transmittance };
      run(s_transmittance, &g, 32, 8);
    }
    {
      struct {
        const AtmosphereArgs* args; CpuTextureInterface* t; CpuSampler s; CpuTextureInterface* out;
      } g { &args, m_transmittance, {}, m_multiscattering };
      run(s_multiscattering, &g, 4, 8);  // the twilight table is the second half
    }
  }

  Results eval(Case mode, const AtmosphereArgs& argsIn, vec4 a, vec4 b = vec4(0.0f), vec4 c = vec4(0.0f)) {
    alignas(16) AtmosphereArgs args = argsIn;
    // No cloud shadow maps here: the march marches its own light paths.
    args.cloudShadowLive = 0u;
    CaseConstants constants { a, b, c, uint32_t(mode), flags, pixelX, pixelY };
    Results results {};
    struct {
      const AtmosphereArgs* args; const CaseConstants* test; vec4* results; size_t resultCount;
      CpuTextureInterface* transmittance; CpuTextureInterface* multiscattering; CpuTextureInterface* skyView;
      CpuSampler skySampler; CpuTextureInterface* cloudSky; CpuTextureInterface* shadowMap;
      CpuSampler noiseSampler; CpuTextureInterface* cloudSecondary; CpuTextureInterface* blueNoise;
      CpuTextureInterface* sdf; CpuTextureInterface* detail; const Camera* camera;
      CpuTextureInterface* emptyVolume; CpuTextureInterface* clearVolume;
      CpuTextureInterface* sceneSun; CpuTextureInterface* sceneSky;
      const AerialPerspectiveLight* lights; size_t lightCount; const uint32_t* clusters; size_t clusterCount;
      CpuTextureInterface* cloudRender; CpuTextureInterface* cloudDepth; CpuTextureInterface* tileDepth;
      CpuTextureInterface* nearScatter; CpuTextureInterface* farScatter; CpuTextureInterface* farTransmittance;
    } g { &args, &constants, results.v, 8, m_transmittance, m_multiscattering, &m_skyView, {}, &m_black,
          &m_blackVolume, {}, &m_black, &m_blueNoise, &m_noBody, &m_noise, &m_camera, &m_blackVolume, &m_clearVolume,
          &sceneSun, &sceneSky,
          lights.data(), lights.size(), clusters.data(), clusters.size(),
          &cloudRender, &cloudDepth, &tileDepth, &nearScatter, &farScatter, &farTransmittance };
    Group one { { 0u, 0u, 0u }, { 1u, 1u, 1u } };
    s_math(&one, nullptr, &g);
    return results;
  }

private:
  static Entry s_transmittance, s_multiscattering, s_skyView, s_math;
  Image* m_transmittance = nullptr;
  Image* m_multiscattering = nullptr;
  Image m_skyView, m_black, m_blackVolume, m_blueNoise, m_noBody, m_noise,
    m_clearVolume;
  alignas(16) Camera m_camera;
};
Entry World::s_transmittance, World::s_multiscattering, World::s_skyView, World::s_math;

const vec4 kAlong(1.0f, 0.02f, 0.3f, 1000.0f);

Settings withMoon(float sunElevation, float moonElevation = 45.0f, float phase = 0.5f) {
  Settings s = fogScene(sunElevation);
  s.moons[0].enabled = true;
  s.moons[0].elevation = moonElevation;
  s.moons[0].phase = phase;
  return s;
}

bool same(vec4 a, vec4 b, float tolerance = 1e-5f) {
  const float x[4] = { a.x, a.y, a.z, a.w }, y[4] = { b.x, b.y, b.z, b.w };
  for (int i = 0; i < 4; ++i) {
    if (std::fabs(x[i] - y[i]) > tolerance * std::max({ std::fabs(x[i]), std::fabs(y[i]), 1e-30f })) {
      return false;
    }
  }
  return true;
}

// Everything that could light the fog, off.
AtmosphereArgs unlit(AtmosphereArgs args) {
  args.sunIlluminance = vec3(0.0f);
  args.nightGlowInScatter = vec3(0.0f);
  args.nightSkyIlluminance = vec3(0.0f);
  args.airglowEmission = vec3(0.0f);
  for (uint32_t i = 0; i < MAX_MOONS; ++i) {
    args.moons[i].illuminance = vec3(0.0f);
  }
  args.lightningFlashIntensity = 0.0f;
  args.apSkySunIlluminance = vec3(0.0f);
  args.apSkyAmbientWeight = 0.0f;  // the baked sky's light
  return args;
}

// The fog and the fog bank dim what is behind them alike under any light and under none.
void testExtinctionIgnoresLight() {
  const Settings scenes[] = { fogScene(60.0f), fogScene(-1.0f), fogScene(-6.0f), fogScene(-30.0f),
                              withMoon(-6.0f), withMoon(-30.0f) };
  const vec4 bankCase(0.5f, 0.1f, 0.0f, 0.0f);  // the jitter, the surface at 100 m
  const vec4 white(1.0f);
  Results closed0 {}, segment0 {}, bank0 {};
  bool first = true;
  for (const Settings& s : scenes) {
    const Frame f = makeFrame(s);
    World world(f);
    for (const AtmosphereArgs& args : { f.host, f.aerial, unlit(f.aerial) }) {
      const Results closed = world.eval(Case::Extinction, args, kAlong);
      const Results segment = world.eval(Case::Segment, args, kAlong, vec4(1.0f, 1.0f, 0.0f, 1.0f));
      const Results bank = world.eval(Case::Cloud, args, kAlong, bankCase);
      if (first) {
        closed0 = closed;
        segment0 = segment;
        bank0 = bank;
        first = false;
        // The Fog preset at the ground: 300 m of visibility, and a bank that a ray meets at once.
        CHECK(closed.v[0].y < 1e-3f && closed.v[1].x > 7.0f);
        CHECK(bank.v[0].w > 0.05f && bank.v[0].w < 0.8f && bank.v[1].x >= 0.0f);
      }
      CHECK(same(closed.v[0], closed0.v[0]) && same(closed.v[1], closed0.v[1]));
      CHECK(same(segment.v[1], segment0.v[1]));
      // The march's exit and the empty-pixel skip read only the transmittance and the entry.
      CHECK(std::fabs(bank.v[0].w - bank0.v[0].w) < 1e-5f && bank.v[1].x == bank0.v[1].x);
    }

    // The composite's three branches, with nothing lighting the fog: what is behind is dimmed all the same.
    const AtmosphereArgs dark = unlit(f.host);
    const float toSurface[] = { 200.0f, 5000.0f, 0.0f };  // inside the range, past it, the sky
    for (float distance : toSurface) {
      const Results lit = world.eval(Case::Composite, f.host, vec4(0.0f, 0.0f, 1.0f, distance), white);
      const Results none = world.eval(Case::Composite, dark, vec4(0.0f, 0.0f, 1.0f, distance), white);
      CHECK(same(lit.v[1], none.v[1]));
      CHECK(none.v[1].y < 0.2f);
      CHECK(same(none.v[0], none.v[1]) && luminance(none.v[2]) == 0.0f);
    }
  }
}

// The night sky lights the air and the fog, and only at night and only under open sky.
void testNightSkyLight() {
  const vec4 openSky(1.0f, 1.0f, 0.0f, 1.0f);
  {
    const Settings s = fogScene(-30.0f);
    Settings off = s;
    off.aerialPerspectiveNightSkyLight = false;
    const Frame f = makeFrame(s);
    const Frame fOff = makeFrame(off);
    World world(f);
    const float nits = f.host.apDebugNitsPerUnit;
    const Results open = world.eval(Case::Segment, f.aerial, kAlong, openSky);
    const Results before = world.eval(Case::Segment, fOff.aerial, kAlong, openSky);
    const Results closed = world.eval(Case::Segment, f.aerial, kAlong, vec4(1.0f, 0.0f, 0.0f, 1.0f));
    const Results sky = world.eval(Case::Sky, f.host, kAlong);
    const float fog = luminance(open.v[0]) * nits;
    // Physical: airglow, zodiacal light and the fog's albedo put it near 1e-4 cd/m^2, the sky's level.
    CHECK(fog > 2e-5f && fog < 4e-4f);
    CHECK(fog > 0.25f * luminance(sky.v[2]) * nits && fog < 2.0f * luminance(sky.v[2]) * nits);
    CHECK(luminance(before.v[0]) < 1e-6f * luminance(open.v[0]));
    CHECK(luminance(closed.v[0]) < 1e-6f * luminance(open.v[0]));  // a sealed room
    // The closed form beyond the range agrees with the integral.
    const Results farFog = world.eval(Case::FarFog, f.aerial, kAlong);
    CHECK(std::fabs(luminance(farFog.v[0]) / luminance(open.v[0]) - 1.0f) < 0.2f);
    // The air alone never exceeds the sky that the miss branch takes it out of.
    const vec4 up(1.0f, 0.4f, 0.3f, 50000.0f);
    const Results air = world.eval(Case::Segment, f.aerial, up, vec4(1.0f, 1.0f, 0.0f, 0.0f));
    const Results upSky = world.eval(Case::Sky, f.host, up);
    CHECK(luminance(air.v[0]) > 0.0f && luminance(air.v[0]) < luminance(upSky.v[2]));

    // It follows the night gain.
    Settings gained = s;
    gained.nightGainStops = 3.0f;
    const Frame fGained = makeFrame(gained);
    const Results bright = world.eval(Case::Segment, fGained.aerial, kAlong, openSky);
    const float ratio = luminance(bright.v[0]) * fGained.host.apDebugNitsPerUnit / fog;
    CHECK(std::fabs(ratio - 8.0f) < 0.2f);
  }
  // By day, bit for bit what it was.
  for (float sun : { 60.0f, 5.0f, 0.0f, -2.0f }) {
    const Settings s = fogScene(sun);
    Settings off = s;
    off.aerialPerspectiveNightSkyLight = false;
    const Frame f = makeFrame(s);
    const Frame fOff = makeFrame(off);
    World world(f);
    CHECK(same(world.eval(Case::Segment, f.aerial, kAlong, openSky).v[0],
               world.eval(Case::Segment, fOff.aerial, kAlong, openSky).v[0], 0.0f));
    CHECK(same(world.eval(Case::FarFog, f.host, kAlong).v[0], world.eval(Case::FarFog, fOff.host, kAlong).v[0], 0.0f));
  }
}

// Which light is the key, from a game's moon0 and from the real moon, and the host's evaluations lit by it.
void testKeyLight() {
  World world(makeFrame(fogScene(-30.0f)));  // both sides of every comparison read the same LUTs
  // The Fog preset's 1.2 km deck top: the sun reaches a visible cloud down to about 2.2 degrees under.
  const float reach = 2.0f * std::sqrt(2.0f * 1.2f / 6371.0f) * 180.0f / 3.14159265f;
  uint32_t moonKeys = 0, realMoonKeys = 0, realMoonOtherwise = 0;

  const auto check = [&](const Settings& s, float sun) {
    const Frame f = makeFrame(s);
    uint32_t expected = 0;
    float brightest = 0.0f;
    for (uint32_t i = 0; i < MAX_MOONS && sun < -reach; ++i) {
      const MoonParams& m = f.host.moons[i];
      const float light = 0.2126f * m.illuminance.x + 0.7152f * m.illuminance.y + 0.0722f * m.illuminance.z;
      const float elevation = std::asin(std::min(std::max(m.direction.y, -1.0f), 1.0f)) * 180.0f / 3.14159265f;
      if (((f.host.moonSkyLightMask >> i) & 1u) != 0u && elevation > -reach && light > brightest) {
        brightest = light;
        expected = i + 1u;
      }
    }
    CHECK(f.host.cloudKeyLight == expected);
    // The passes' arguments hold the key light, the host's the real sun; both evaluations agree.
    if (f.host.cloudKeyLight != 0u) {
      const MoonParams& m = f.host.moons[f.host.cloudKeyLight - 1u];
      CHECK(same(vec4(f.aerial.sunIlluminance, 0.0f), vec4(m.illuminance, 0.0f)));
      CHECK(same(vec4(f.aerial.sunDirection, 0.0f), vec4(m.direction, 0.0f)));
    }
    const vec4 hostFog = world.eval(Case::FarFog, f.host, kAlong).v[0];
    CHECK(same(hostFog, world.eval(Case::FarFog, f.aerial, kAlong).v[0]));
    CHECK(same(world.eval(Case::AirSegment, f.host, kAlong).v[0], world.eval(Case::AirSegment, f.aerial, kAlong).v[0]));
    return f;
  };

  for (float sun : { -30.0f, -6.0f, -0.5f, 20.0f }) {
    for (float phase : { 0.0f, 0.125f, 0.25f, 0.375f, 0.5f, 0.75f }) {
      for (float elevation : { -10.0f, -1.0f, 3.0f, 15.0f, 45.0f, 80.0f }) {
        const Frame f = check(withMoon(sun, elevation, phase), sun);
        const bool key = f.host.cloudKeyLight != 0u;
        moonKeys += key ? 1u : 0u;
        CHECK(!key || (sun < -reach && elevation > -reach));
        // A moon at least a quarter lit and well up lights a fully dark night.
        if (sun == -30.0f && elevation >= 15.0f && phase >= 0.25f && phase <= 0.75f) {
          CHECK(key);
        }
      }
    }
  }
  CHECK(moonKeys > 30u);

  for (int32_t day = 1; day <= 29; day += 2) {
    Settings s = fogScene(-30.0f);
    s.realMoonEnabled = true;
    s.dayOfYear = day;
    const Frame f = check(s, -30.0f);
    (f.host.cloudKeyLight != 0u ? realMoonKeys : realMoonOtherwise) += 1u;
  }
  CHECK(realMoonKeys > 0u && realMoonOtherwise > 0u);  // a lunation has both

  // Under a full moon the fog beyond the range was black: 100x and more below its moonlit value.
  Settings off = withMoon(-30.0f);
  off.aerialPerspectiveHostKeyLight = false;
  off.aerialPerspectiveTwilightSkyLight = false;  // which would floor it with the sky's light
  const float moonlit = luminance(world.eval(Case::FarFog, makeFrame(withMoon(-30.0f)).host, kAlong).v[0]);
  CHECK(moonlit > 50.0f * luminance(world.eval(Case::FarFog, makeFrame(off).host, kAlong).v[0]));
}

// Through twilight the fog is lit as its own sky would light it, with or without a moon, and by day
// nothing changes.
void testTwilight() {
  const vec4 openSky(1.0f, 1.0f, 0.0f, 1.0f);
  for (float sun : { -4.0f, -6.0f, -9.0f, -12.0f, -15.0f, -30.0f }) {
    for (int moon = 0; moon < 2; ++moon) {
      const Settings s = moon ? withMoon(sun) : fogScene(sun);
      const Frame f = makeFrame(s);
      World world(f);
      const float fog = luminance(world.eval(Case::Segment, f.aerial, kAlong, openSky).v[0]);
      const Results sky = world.eval(Case::Sky, f.host, kAlong);
      const float skyLight = 0.5f * luminance(sky.v[0]);
      // The four taps stand in for the whole sky.
      if (f.host.apSkyAmbientWeight > 0.0f) {
        CHECK(std::fabs(luminance(sky.v[5]) / skyLight - 1.0f) < 0.3f);
      }
      if (g_report) {
        std::printf("twilight sun %5.1f moon %d key %u: fog / sky light %.3f, taps / sky %.3f\n", sun, moon,
                    f.host.cloudKeyLight, fog / skyLight, luminance(sky.v[5]) / skyLight);
      }
      // Albedo 0.95 and the deck overhead take it a little under the sky's light.
      CHECK(fog > 0.64f * skyLight);
      if (!moon) {
        CHECK(fog < 1.3f * skyLight);  // and nothing is counted twice
      }
      CHECK(luminance(world.eval(Case::Segment, f.aerial, kAlong, vec4(0.0f, 0.0f, 0.0f, 1.0f)).v[0]) == 0.0f);
      // The air alone stays under the sky the miss branch takes it out of.
      const vec4 up(1.0f, 0.4f, 0.3f, 50000.0f);
      CHECK(luminance(world.eval(Case::Segment, f.aerial, up, vec4(1.0f, 1.0f, 0.0f, 0.0f)).v[0])
            < luminance(world.eval(Case::Sky, f.host, up).v[2]));
    }
  }
  {
    // As the key passes from the sun to a risen moon the fog holds its level.
    float handover = -1.0f;
    while (handover > -8.0f && makeFrame(withMoon(handover)).host.cloudKeyLight == 0u) {
      handover -= 0.05f;
    }
    const Frame before = makeFrame(withMoon(handover + 0.05f));
    const Frame after = makeFrame(withMoon(handover));
    CHECK(before.host.cloudKeyLight == 0u && after.host.cloudKeyLight == 1u);
    World worldBefore(before), worldAfter(after);
    const float a = luminance(worldBefore.eval(Case::Segment, before.aerial, kAlong, openSky).v[0]) * before.host.apDebugNitsPerUnit;
    const float b = luminance(worldAfter.eval(Case::Segment, after.aerial, kAlong, openSky).v[0]) * after.host.apDebugNitsPerUnit;
    CHECK(b > 0.75f * a && b < 1.1f * a);
  }
  for (float sun : { 60.0f, 5.0f, 0.5f }) {
    const Settings s = withMoon(sun);
    Settings off = s;
    off.aerialPerspectiveTwilightSkyLight = false;
    const Frame f = makeFrame(s);
    const Frame fOff = makeFrame(off);
    World world(f);
    CHECK(same(world.eval(Case::Segment, f.aerial, kAlong, openSky).v[0],
               world.eval(Case::Segment, fOff.aerial, kAlong, openSky).v[0], 0.0f));
    CHECK(same(world.eval(Case::FarFog, f.host, kAlong).v[0], world.eval(Case::FarFog, fOff.host, kAlong).v[0], 0.0f));
  }
}

// A cloud or a fog bank takes the night sky through its ambient: skyRadianceDown comes from the
// sky-view LUT, whose night holds the airglow, the zodiacal light and the starlight.
void testCloudNightAmbient() {
  const vec4 bankCase(0.5f, 0.1f, 0.0f, 0.0f);
  const Frame f = makeFrame(fogScene(-30.0f));
  World world(f);
  const float nits = f.host.apDebugNitsPerUnit;
  const Results bank = world.eval(Case::Cloud, f.aerial, kAlong, bankCase);
  const Results sky = world.eval(Case::Sky, f.host, kAlong);
  const float down = luminance(bank.v[2]);
  CHECK(down * nits > 5e-5f);  // the natural night sky
  CHECK(std::fabs(down / luminance(sky.v[1]) - 1.0f) < 0.3f);  // the irradiance of that sky, over pi
  const float perOpacity = luminance(bank.v[0]) / (1.0f - bank.v[0].w);
  CHECK(perOpacity > 0.4f * 0.5f * luminance(sky.v[0]) && perOpacity < 2.0f * 0.5f * luminance(sky.v[0]));
  // It is the sky's light: without it the moonless bank is black.
  Settings gained = fogScene(-30.0f);
  gained.nightGainStops = 3.0f;
  const Frame fGained = makeFrame(gained);
  World worldGained(fGained);
  const Results bright = worldGained.eval(Case::Cloud, fGained.aerial, kAlong, bankCase);
  const float ratio = luminance(bright.v[0]) * fGained.host.apDebugNitsPerUnit / (luminance(bank.v[0]) * nits);
  CHECK(std::fabs(ratio - 8.0f) < 0.4f);
}

// A lamp in a fog bank: the glow the mean field gives against a fine integral of the same homogeneous
// layer, its extinction, and the switch.
void testLampInCloud() {
  Settings s = fogScene(-30.0f);
  // A deep, even layer around the camera, no height fog or clear zone.
  s.fogVisibilityMeters = 0.0f;
  s.fogNearFadeMeters = 0.0f;
  s.cloudLayer2BaseHeightMeters = -100.0f;
  s.cloudLayer2DepthMeters = 2000.0f;
  s.cloudLayer2TypeMean = 0.0f;
  const Frame f = makeFrame(s);
  World world(f);
  AtmosphereArgs args = unlit(f.host);
  args.apLocalLightCount = 1u;
  args.apLocalLightIntensity = 1.0f;
  AerialPerspectiveLight lamp {};
  lamp.position = vec3(3.0f, 2.0f, 25.0f);  // render space
  lamp.radiance = vec3(1000.0f);
  lamp.equivalentRadius = 0.2f;
  lamp.influenceRadius = 1000.0f;
  world.lights[0] = lamp;
  const size_t tileList = size_t(args.apLocalLightTilesX) * args.apLocalLightTilesY * args.apFroxelSlices
                        * AERIAL_PERSPECTIVE_LIGHT_CLUSTER_STRIDE;
  if (tileList + size_t(args.apLocalLightTilesX) * args.apLocalLightTilesY * AERIAL_PERSPECTIVE_LIGHT_TILE_STRIDE
      > world.clusters.size()) {
    world.clusters.resize(tileList + size_t(args.apLocalLightTilesX) * args.apLocalLightTilesY * AERIAL_PERSPECTIVE_LIGHT_TILE_STRIDE);
  }
  for (uint32_t tile = 0; tile < args.apLocalLightTilesX * args.apLocalLightTilesY; ++tile) {
    world.clusters[tileList + tile * AERIAL_PERSPECTIVE_LIGHT_TILE_STRIDE] = 1u;
    world.clusters[tileList + tile * AERIAL_PERSPECTIVE_LIGHT_TILE_STRIDE + 1u] = 0u;
  }

  // Pixel (32, 16) of the 64x32 test camera.
  const float x = ((32.5f / 64.0f) * 2.0f - 1.0f), y = (1.0f - (16.5f / 32.0f) * 2.0f) / 1.777f;
  const float n = std::sqrt(x * x + y * y + 1.0f);
  const vec3 dir(x / n, y / n, 1.0f / n);
  const vec3 eye(args.cameraPosition);
  const vec3 toLamp = lamp.position - eye;
  const float surface = 120.0f;
  const float sigmaBody = args.cloudDensity * args.cloudLayer2DensityScale * (1.0f - 0.5f * (args.cameraWorldPosYUpKm.y + 0.1f) / 2.0f);
  const float exitT = 0.01f;
  const auto hg = [](float c, float g) {
    return (1.0f - g * g) / (4.0f * 3.14159265f * std::pow(1.0f + g * g - 2.0f * g * c, 1.5f));
  };

  // Three pixels: thinner than the mean field, the mean field itself, and reported opaque.
  const float bodyDepth = sigmaBody * surface * 0.001f;
  for (float share : { 0.4f, 1.0f, -1.0f }) {
    const float depth = (share > 0.0f ? share : 1.0f) * bodyDepth;
    const float opacity = share > 0.0f ? 1.0f - (std::exp(-depth) - exitT) / (1.0f - exitT) : 1.0f;
    const float sigma = depth / surface;  // per meter
    double reference = 0.0;
    const int steps = 100000;
    for (int i = 0; i < steps; ++i) {
      const float t = (float(i) + 0.5f) * surface / float(steps);
      const vec3 d = toLamp - dir * t;
      const float r = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
      const float sinSq = std::min(lamp.equivalentRadius * lamp.equivalentRadius / (r * r), 1.0f);
      const float solidAngle = 2.0f * 3.14159265f * (1.0f - std::sqrt(1.0f - sinSq));
      const float c = (dir.x * d.x + dir.y * d.y + dir.z * d.z) / r;
      const float phase = 0.7f * hg(c, args.cloudPhaseG1) + 0.3f * hg(c, -0.3f);
      reference += double(lamp.radiance.y * args.cloudColor.y * args.cloudLayer2Albedo.y * solidAngle * phase
                          * sigma * std::exp(-sigma * (t + r)) * surface / float(steps));
    }
    const vec4 a(0.0f, 0.0f, 1.0f, surface);
    const vec4 glow = world.eval(Case::Composite, args, a, vec4(0.0f), vec4(0.0f, 0.0f, 0.0f, opacity)).v[2];
    const vec4 air = world.eval(Case::Composite, args, a).v[2];
    if (g_report) {
      std::printf("lamp in cloud, opacity %.4f: glow %.3e, reference %.3e, without the layer %.3e\n",
                  opacity, glow.y, reference, air.y);
    }
    // The air's own glow and dimming are a few percent of it.
    CHECK(std::fabs(double(glow.y) / reference - 1.0) < 0.1);
    CHECK(glow.y > 10.0f * air.y);

    AtmosphereArgs lampsOff = args;
    lampsOff.apLocalLightCount = 0u;  // Local Lights off
    CHECK(luminance(world.eval(Case::Composite, lampsOff, a, vec4(0.0f), vec4(0.0f, 0.0f, 0.0f, opacity)).v[2]) == 0.0f);
    AtmosphereArgs layerOff = args;
    layerOff.apLightFlags &= ~AP_LIGHT_CLOUD_GLOW;
    CHECK(same(world.eval(Case::Composite, layerOff, a, vec4(0.0f), vec4(0.0f, 0.0f, 0.0f, opacity)).v[2], air, 0.0f));
  }

  // Local Lights off in the settings: no lamp reaches the passes or the composite at all.
  CHECK(f.host.apLocalLightCount == 0u && f.aerial.apLocalLightCount == 0u);
}

vec3 rgb(vec4 v) { return vec3(v.x, v.y, v.z); }

void setTexel(Image& image, uint32_t slice, vec4 value) {
  const uint32_t at[3] = { 0u, 0u, slice };
  std::memcpy(image.refAt(at), &value, sizeof(value));
}

void setCloud(World& world, vec3 radiance, float opacity, float entryKm, float meanKm) {
  setTexel(world.cloudRender, 0u, vec4(radiance, 1.0f - opacity));
  setTexel(world.cloudDepth, 0u, vec4(entryKm, meanKm, 0.0f, 0.0f));
}

// One pixel's air: a ray of the test camera, and the transmittances along it.
struct AirColumn {
  World& world;
  AtmosphereArgs args;      // the composite's
  AtmosphereArgs clearAir;  // the same without the height fog
  vec4 ray;                 // Y-up direction, forward distance per distance

  AirColumn(World& worldIn, const AtmosphereArgs& argsIn, uint32_t pixelY) : world(worldIn), args(argsIn) {
    world.pixelX = 32u;
    world.pixelY = pixelY;
    ray = world.eval(Case::Ray, args, vec4(0.0f, 0.0f, 1.0f, 0.0f)).v[0];
    args.apFroxelSlices = kColumnSlices;
    args.apFarSlices = kColumnSlices;
    args.cloudRenderRTEnable = 1u;
    clearAir = args;
    clearAir.fogExtinctionPerKm = 0.0f;
  }
  vec4 at(float distance) const { return vec4(ray.x, ray.y, ray.z, distance); }
  vec3 transmittance(float distance) const { return rgb(world.eval(Case::Extinction, args, at(distance)).v[0]); }
  vec3 airTransmittance(float distance) const { return rgb(world.eval(Case::Extinction, clearAir, at(distance)).v[0]); }
  float range() const { return args.apFroxelRange / ray.w; }
  static float sliceEnd(uint32_t slice, float linear, float logScale) {
    return linear * (std::exp(logScale * float(slice + 1u) / float(kColumnSlices)) - 1.0f);
  }

  // Air and fog that send back `source` per unit of their opacity, the same everywhere.
  void fillUniform(vec3 source) const {
    for (uint32_t k = 0; k < kColumnSlices; ++k) {
      const vec3 nearT = transmittance(sliceEnd(k, args.apFroxelLinearDepth, args.apFroxelLogScale) / ray.w);
      const vec3 farT = airTransmittance(sliceEnd(k, args.apFarLinearDepthKm, args.apFarLogScale) * args.apWorldUnitsPerKm);
      setTexel(world.nearScatter, k, vec4(source * (vec3(1.0f) - nearT), 1.0f));
      setTexel(world.farScatter, k, vec4(source * (vec3(1.0f) - farT), 1.0f));
      setTexel(world.farTransmittance, k, vec4(farT, 1.0f));
    }
  }
  // The air as the passes integrate it, under open sky. The scene hides the near field's sun by 1 -
  // sunVisibility.
  void fillLit(const AtmosphereArgs& aerial, float sunVisibility = 1.0f) const {
    const vec4 open(sunVisibility, 1.0f, 0.0f, 1.0f), openAir(1.0f, 1.0f, 0.0f, 0.0f);
    for (uint32_t k = 0; k < kColumnSlices; ++k) {
      const float nearEnd = sliceEnd(k, args.apFroxelLinearDepth, args.apFroxelLogScale) / ray.w;
      const float farEnd = sliceEnd(k, args.apFarLinearDepthKm, args.apFarLogScale) * args.apWorldUnitsPerKm;
      setTexel(world.nearScatter, k, world.eval(Case::Segment, aerial, at(nearEnd), open).v[0]);
      const Results airOnly = world.eval(Case::Segment, aerial, at(farEnd), openAir);
      setTexel(world.farScatter, k, airOnly.v[0]);
      setTexel(world.farTransmittance, k, vec4(airTransmittance(farEnd), 1.0f));
    }
  }
  void clearScatter() const {
    for (uint32_t k = 0; k < kColumnSlices; ++k) {
      setTexel(world.nearScatter, k, vec4(0.0f));
      setTexel(world.farScatter, k, vec4(0.0f));
    }
  }
  // The pixel as a host composites it. surface: 0 for the sky.
  vec3 pixel(float surface, vec3 behind, bool withDepth, bool withTileDepth = false) const {
    world.flags = (withDepth ? kWithCloudDepth : 0u) | (withTileDepth ? kWithTileDepth : 0u);
    return rgb(world.eval(Case::Pixel, args, vec4(0.0f, 0.0f, 1.0f, surface), vec4(behind, 0.0f)).v[0]);
  }
};

// `a` is within `tolerance` of `b`, per channel, as a share of `scale`.
bool near3(vec3 a, vec3 b, vec3 scale, float tolerance) {
  return std::fabs(a.x - b.x) <= tolerance * scale.x && std::fabs(a.y - b.y) <= tolerance * scale.y
      && std::fabs(a.z - b.z) <= tolerance * scale.z;
}

// Clouds in a medium whose source function is one constant J, where the radiance has a closed form:
// J seen through (1 - T), a sheet's light through what is in front of it, and what is behind the sheet
// through (1 - opacity) of it.
void testCloudInUniformAir() {
  const Frame f = makeFrame(fogScene(60.0f));
  World world(f);
  struct View { uint32_t pixelY; float altitudeKm; };
  float worst = 0.0f, worstOff = 0.0f;
  for (const uint32_t surfaceAir : { 0u, uint32_t(AP_COMPOSITE_SURFACE_AIR) })
  for (const View view : { View { 16u, 0.002f }, View { 12u, 0.002f }, View { 12u, 3.0f } }) {
    AtmosphereArgs args = f.host;
    args.apLightFlags = (args.apLightFlags & ~AP_COMPOSITE_SURFACE_AIR) | surfaceAir;
    args.apCameraAltitudeKm = view.altitudeKm;
    const AirColumn column(world, args, view.pixelY);
    AirColumn off = column;
    off.args.apLightFlags &= ~AP_COMPOSITE_CLOUD_DEPTH;
    const vec3 J = rgb(world.eval(Case::FarFog, column.args, column.at(0.0f)).v[0]);
    column.fillUniform(J);
    const float range = column.range();
    const float skyDistance = 20000.0f;
    const vec3 airInf = column.airTransmittance(skyDistance);
    const float fogInf = std::exp(-world.eval(Case::Extinction, column.args, column.at(1e30f)).v[1].x);
    // The air the cloud render holds in front of a cloud: over a surface none of the near air inside
    // the range, all of it again from twice the range.
    const auto airInCloud = [&](float distance, bool sky) {
      const vec3 air = J * (vec3(1.0f) - column.airTransmittance(distance));
      if (sky || surfaceAir == 0u) {
        return air;
      }
      const float held = std::min(std::max(distance / range - 1.0f, 0.0f), 1.0f);
      return air - J * (vec3(1.0f) - column.airTransmittance(std::min(distance, range))) * (1.0f - held);
    };

    const float surfaces[] = { 60.0f, 600.0f, 0.999f * range, 1.001f * range, 8000.0f, 0.0f };
    const float clouds[] = { 5.0f, 40.0f, 400.0f, 0.999f * range, 1.001f * range, 5000.0f };
    for (float surface : surfaces) {
      const bool miss = surface == 0.0f;
      const vec3 toEnd = miss ? airInf * fogInf : column.transmittance(surface);
      for (float behindShare : { 1.0f, 0.0f }) {
        const vec3 behind = J * behindShare;
        // A sky pixel comes in holding its whole column of air.
        const vec3 input = miss ? J * (vec3(1.0f) - airInf) + behind * airInf : behind;

        // No cloud: bit for bit the composite without a depth, whatever the depth says.
        setCloud(world, vec3(0.0f), 0.0f, 0.04f, 0.04f);
        const vec3 plain = off.pixel(surface, input, false);
        for (const vec3& same : { column.pixel(surface, input, true), column.pixel(surface, input, false),
                                  off.pixel(surface, input, true) }) {
          CHECK(std::memcmp(&same, &plain, 3 * sizeof(float)) == 0);
        }
        const vec3 plainDepthAware = off.pixel(surface, input, false, true);
        const vec3 depthAware = column.pixel(surface, input, true, true);
        CHECK(std::memcmp(&depthAware, &plainDepthAware, 3 * sizeof(float)) == 0);

        for (float distance : clouds) {
          if (!miss && distance >= surface) {
            continue;
          }
          const vec3 toCloud = column.transmittance(distance);
          const vec3 airToCloud = column.airTransmittance(distance);
          for (float opacity : { 0.02f, 0.5f, 1.0f }) {
            for (float lightShare : { 1.0f, 0.5f, 0.0f }) {
              const vec3 light = J * lightShare;
              setCloud(world, (airInCloud(distance, miss) + light * airToCloud) * opacity, opacity,
                       distance * 0.001f, distance * 0.001f);
              const vec3 expected = J * (vec3(1.0f) - toCloud) + toCloud * light * opacity
                                  + (J * (toCloud - toEnd) + toEnd * behind) * (1.0f - opacity);
              const vec3 got = column.pixel(surface, input, true);
              CHECK(near3(got, expected, J, 0.01f));
              CHECK(got.x <= 1.003f * J.x && got.y <= 1.003f * J.y && got.z <= 1.003f * J.z);
              CHECK(got.x >= 0.0f && got.y >= 0.0f && got.z >= 0.0f);
              CHECK(near3(got, column.pixel(surface, input, true, true), J, 1e-3f));
              worst = std::max(worst, std::fabs(got.y - expected.y) / J.y);
              // Without the depth, and with the setting off, it is one and the same.
              const vec3 without = column.pixel(surface, input, false);
              const vec3 switchedOff = off.pixel(surface, input, true);
              CHECK(std::memcmp(&without, &switchedOff, 3 * sizeof(float)) == 0);
              worstOff = std::max(worstOff, std::fabs(without.y - expected.y) / J.y);
            }
          }
        }

        // A cloud that crosses the range, marched finely: nothing is lost or made from its spread.
        if (miss || surface > 1.5f * range) {
          const float start = 0.5f * range, end = 1.5f * range, sigma = 2.0f / (end - start);
          const uint32_t steps = 64u;
          float kept = 1.0f, meanSum = 0.0f, weightSum = 0.0f;
          vec3 radiance(0.0f);
          for (uint32_t i = 0; i < steps; ++i) {
            const float t = start + (float(i) + 0.5f) * (end - start) / float(steps);
            const float covers = kept * (1.0f - std::exp(-sigma * (end - start) / float(steps)));
            const vec3 air = column.airTransmittance(t);
            radiance = radiance + (airInCloud(t, miss) + J * air) * covers;
            const float weight = covers * air.y;
            meanSum += weight * t;
            weightSum += weight;
            kept *= std::exp(-sigma * (end - start) / float(steps));
          }
          setCloud(world, radiance, 1.0f - kept, start * 0.001f, 0.001f * meanSum / weightSum);
          const vec3 expected = J * (vec3(1.0f) - toEnd * kept) + toEnd * behind * kept;
          CHECK(near3(column.pixel(surface, input, true), expected, J, 0.01f));
        }
      }
    }

    // A thin cloud high above the fog: continuous across the range and from hit to miss.
    if (view.altitudeKm > 1.0f) {
      const auto thin = [&](float distance, float surface) {
        const vec3 air = column.airTransmittance(distance);
        setCloud(world, (airInCloud(distance, surface == 0.0f) + J * 3.0f * air) * 0.05f, 0.05f, distance * 0.001f, distance * 0.001f);
        return column.pixel(surface, surface > 0.0f ? J * 0.2f : J * (vec3(1.0f) - airInf) + J * 0.2f * airInf, true);
      };
      CHECK(near3(thin(0.9999f * range, 0.0f), thin(1.0001f * range, 0.0f), J, 0.002f));
      CHECK(near3(thin(0.5f * range, 0.9999f * range), thin(0.5f * range, 1.0001f * range), J, 0.002f));
      CHECK(near3(thin(5000.0f, skyDistance), thin(5000.0f, 0.0f), J, 0.002f));
      CHECK(near3(thin(0.5f * range, skyDistance), thin(0.5f * range, 0.0f), J, 0.002f));
      for (float edge : { range, 2.0f * range }) {  // and over a surface, where the cloud's air changes
        CHECK(near3(thin(0.9999f * edge, skyDistance), thin(1.0001f * edge, skyDistance), J, 0.002f));
      }
    }
  }
  if (g_report) {
    std::printf("cloud in uniform air, worst error against the integral: %.4f of the source, without the depth %.4f\n",
                worst, worstOff);
  }
}

// The Fog preset's bank around the camera: how much of its own light the composite lets through,
// against the march's light integrated with the fog in front of every step.
void testFogBank() {
  for (float sun : { 60.0f, -30.0f }) {
    Settings s = fogScene(sun);
    s.cloudLayer2BaseHeightMeters = -20.0f;
    s.cloudLayer2DepthMeters = 220.0f;
    const Frame f = makeFrame(s);
    World world(f);
    const float nits = f.host.apDebugNitsPerUnit;
    struct Pixel { uint32_t y; float surface; };
    // Row 15 looks a degree up, 12 seven.
    for (const Pixel p : { Pixel { 15u, 0.0f }, Pixel { 15u, 200.0f }, Pixel { 15u, 5000.0f }, Pixel { 12u, 0.0f } }) {
      const AirColumn column(world, f.host, p.y);
      AirColumn off = column;
      off.args.apLightFlags &= ~AP_COMPOSITE_CLOUD_DEPTH;
      AirColumn dark = column, darkOff = off;
      dark.args = unlit(column.args);
      darkOff.args = unlit(off.args);

      const float marchEndKm = p.surface > 0.0f ? p.surface * 0.001f : 1e6f;
      const Results march = world.eval(Case::Cloud, f.aerial, column.at(0.0f),
                                       vec4(0.5f, marchEndKm, 0.0f, p.surface > 0.0f ? column.ray.w : 0.0f));
      const float opacity = 1.0f - march.v[0].w;
      setCloud(world, rgb(march.v[0]), opacity, march.v[1].x, march.v[1].y);

      // The reference: each stretch of the march's light through the fog in front of it.
      AtmosphereArgs fine = f.aerial;
      fine.cloudViewSamples = 256u;
      const float endMeters = p.surface > 0.0f ? p.surface : 4000.0f;
      float expected = 0.0f, last = 0.0f, lastMeters = 0.0f;
      const int stretches = 64;
      for (int i = 1; i <= stretches; ++i) {
        const float meters = endMeters * float(i * i) / float(stretches * stretches);
        const float light = luminance(world.eval(Case::Cloud, fine, column.at(0.0f), vec4(0.5f, meters * 0.001f, 0.0f, 0.0f)).v[0]);
        const float tau = world.eval(Case::Extinction, column.args, column.at(0.5f * (lastMeters + meters))).v[1].x;
        expected += (light - last) * std::exp(-tau);
        last = light;
        lastMeters = meters;
      }
      expected /= last;

      column.fillLit(f.aerial);
      const vec3 behind = p.surface > 0.0f ? vec3(0.0f) : rgb(world.eval(Case::Sky, f.host, column.at(0.0f)).v[2]);
      const float before = luminance(vec4(off.pixel(p.surface, behind, true), 0.0f));
      const float after = luminance(vec4(column.pixel(p.surface, behind, true), 0.0f));

      // The bank's own light alone: nothing lights the air or the fog and nothing is behind.
      column.clearScatter();
      const float own = luminance(march.v[0]);
      const float ownBefore = luminance(vec4(darkOff.pixel(p.surface, vec3(0.0f), true), 0.0f)) / own;
      const float ownAfter = luminance(vec4(dark.pixel(p.surface, vec3(0.0f), true), 0.0f)) / own;
      if (g_report) {
        std::printf("fog bank sun %3.0f row %u surface %4.0f: opacity %.3f mean %3.0f m, own light %.3e cd/m^2, kept %.2e -> %.3f "
                    "(integral %.3f), pixel %.3e -> %.3e cd/m^2\n",
                    sun, p.y, p.surface, opacity, march.v[1].y * 1000.0f, own * nits, ownBefore, ownAfter, expected,
                    before * nits, after * nits);
      }
      // One depth for the whole bank stays under the integral, whose near steps see less fog (exp is convex).
      CHECK(ownAfter > 0.55f * expected && ownAfter <= 1.02f * expected);
      CHECK(ownBefore < 0.7f * ownAfter);
      if (p.y == 15u && p.surface != 200.0f) {
        CHECK(ownBefore < 1e-3f && ownAfter > 0.2f);
        CHECK(opacity > 0.99f);
      }
    }
  }
}

// Fixes a frame's sun `angle` degrees in azimuth from a ray.
Frame sunBeside(Frame f, vec4 ray, float angle) {
  const float azimuth = std::atan2(ray.z, ray.x) + angle * 3.14159265f / 180.0f;
  const float y = f.host.sunDirection.y, flat = std::sqrt(std::max(1.0f - y * y, 0.0f));
  const vec3 sun(flat * std::cos(azimuth), y, flat * std::sin(azimuth));
  f.host.sunDirection = f.aerial.sunDirection = sun;
  f.host.apSkySunDirection = f.aerial.apSkySunDirection = sun;
  return f;
}

// A fog bank at sunset under a sharp Mie peak, in front of geometry that hides the sun: the march's
// air light, the open sky's, drew the sky's glow around the sun on that geometry.
void testGlowOnSurfaces() {
  struct Sun { float elevation; uint32_t pixelY; };  // row 14 looks 3 degrees up, 15 one
  for (const Sun sun : { Sun { 3.0f, 14u }, Sun { 1.0f, 15u }, Sun { 0.3f, 15u }, Sun { -1.0f, 15u } }) {
    Settings s = fogScene(sun.elevation);
    s.aerosolDensity = 2.5f;
    s.mieAnisotropy = 0.97f;
    const Frame frame = makeFrame(s);
    const uint32_t off = AP_COMPOSITE_SURFACE_AIR;
    const float angles[] = { 0.0f, 2.0f, 15.0f };
    const float surfaces[] = { 20.0f, 100.0f, 300.0f };
    float airBefore[3][3] {}, totalBefore[3][3] {}, totalAfter[3][3] {}, pixelBefore[3][3] {}, pixelAfter[3][3] {};
    float pixelOriginal[3][3] {};
    float nits = frame.host.apDebugNitsPerUnit;
    vec4 ray;
    {
      World probe(frame);
      ray = AirColumn(probe, frame.host, sun.pixelY).ray;
    }
    for (int a = 0; a < 3; ++a) {
      const Frame f = sunBeside(frame, ray, angles[a]);
      World world(f, 4u);  // the sky view at its full resolution, which holds the peak
      const AirColumn column(world, f.host, sun.pixelY);
      column.fillLit(f.aerial, 0.0f);
      for (int d = 0; d < 3; ++d) {
        const vec4 march(0.5f, surfaces[d] * 0.001f, 0.0f, column.ray.w);
        AtmosphereArgs before = f.aerial;
        before.apLightFlags &= ~off;
        AtmosphereArgs air = before;  // the air's term alone
        air.cloudColor = vec3(0.0f);
        air.cloudForwardPeakWeight = 0.0f;
        const vec4 at = column.at(0.0f);
        const Results was = world.eval(Case::Cloud, before, at, march);
        const Results now = world.eval(Case::Cloud, f.aerial, at, march);
        airBefore[a][d] = luminance(world.eval(Case::Cloud, air, at, march).v[0]) * nits;
        totalBefore[a][d] = luminance(was.v[0]) * nits;
        totalAfter[a][d] = luminance(now.v[0]) * nits;
        // The opacity and both depths are the same.
        CHECK(now.v[0].w == was.v[0].w && now.v[1].x == was.v[1].x && now.v[1].y == was.v[1].y);
        AtmosphereArgs airNow = air;
        airNow.apLightFlags |= off;
        CHECK(luminance(world.eval(Case::Cloud, airNow, at, march).v[0]) == 0.0f);  // it is the haze's

        if (a == 0) {
          // The air term alone: no aureole and no phase of the cloud is in it, and it needs the layer.
          AtmosphereArgs other = air;
          other.cloudPhaseG1 = 0.2f;
          const float narrow = luminance(world.eval(Case::Cloud, other, at, march).v[0]) * nits;
          // The cloud shadow on the air reads G1 a little, and nothing else does.
          CHECK(std::fabs(narrow - airBefore[a][d]) <= 0.05f * airBefore[a][d]);
          AtmosphereArgs noAureole = before;
          noAureole.cloudForwardPeakWeight = 0.0f;  // cloudDiskAureole off
          CHECK(same(world.eval(Case::Cloud, noAureole, at, march).v[0], was.v[0]));
          AtmosphereArgs noLayer = before;
          noLayer.cloudLayer2Enable = 0u;
          CHECK(luminance(world.eval(Case::Cloud, noLayer, at, march).v[0]) == 0.0f);
        }

        AirColumn pixel = column;
        setCloud(world, rgb(now.v[0]), 1.0f - now.v[0].w, now.v[1].x, now.v[1].y);
        pixelAfter[a][d] = luminance(vec4(pixel.pixel(surfaces[d], vec3(0.0f), true), 0.0f)) * nits;
        setCloud(world, rgb(was.v[0]), 1.0f - was.v[0].w, was.v[1].x, was.v[1].y);
        pixel.args.apLightFlags &= ~off;
        pixelBefore[a][d] = luminance(vec4(pixel.pixel(surfaces[d], vec3(0.0f), true), 0.0f)) * nits;
        pixelOriginal[a][d] = luminance(vec4(pixel.pixel(surfaces[d], vec3(0.0f), false), 0.0f)) * nits;
      }
    }
    for (int d = 0; d < 3; ++d) {
      // The peak was the air's, tens of times its own level beside the sun, and is gone.
      CHECK(airBefore[0][d] > 10.0f * airBefore[2][d] && airBefore[1][d] < 0.8f * airBefore[0][d]);
      CHECK(totalAfter[0][d] < 1.12f * totalAfter[2][d]);
      CHECK(totalAfter[2][d] > 0.9f * totalBefore[2][d] && totalAfter[2][d] <= 1.0001f * totalBefore[2][d]);
      if (surfaces[d] >= 100.0f && sun.elevation > 0.0f) {
        CHECK(totalBefore[0][d] > 1.4f * totalBefore[2][d]);
      }
      if (g_report) {
        std::printf("glow sun %4.1f surface %3.0f, at 0 / 2 / 15 deg from the sun: air %.2e %.2e %.2e, cloud %.2e %.2e %.2e"
                    " -> %.2e %.2e %.2e, pixel original %.2e %.2e %.2e, depth only %.2e %.2e %.2e -> %.2e %.2e %.2e cd/m^2\n",
                    sun.elevation, surfaces[d], airBefore[0][d], airBefore[1][d], airBefore[2][d], totalBefore[0][d],
                    totalBefore[1][d], totalBefore[2][d], totalAfter[0][d], totalAfter[1][d], totalAfter[2][d],
                    pixelOriginal[0][d], pixelOriginal[1][d], pixelOriginal[2][d], pixelBefore[0][d], pixelBefore[1][d],
                    pixelBefore[2][d], pixelAfter[0][d], pixelAfter[1][d], pixelAfter[2][d]);
      }
    }
  }
}

// A deck past the range keeps its look: on sky pixels bit for bit, over far surfaces away from the
// sun, and from hit to miss.
void testDistantCloudAir() {
  for (float mie : { 0.8f, 0.97f }) {
    Settings s = fogScene(11.0f);
    s.mieAnisotropy = mie;
    s.fogVisibilityMeters = 0.0f;
    s.cloudLayer2BaseHeightMeters = 600.0f;
    s.cloudLayer2DepthMeters = 300.0f;
    const Frame frame = makeFrame(s);
    vec4 ray;
    {
      World probe(frame);
      ray = AirColumn(probe, frame.host, 10u).ray;  // 11 degrees up
    }
    for (float angle : { 0.0f, 15.0f, 90.0f }) {
      const Frame f = sunBeside(frame, ray, angle);
      World world(f, 2u);
      const AirColumn column(world, f.host, 10u);
      column.fillLit(f.aerial);
      AtmosphereArgs now = f.aerial;
      now.cloudForwardPeakWeight = 0.0f;  // the aureole is the sky pixels' alone
      AtmosphereArgs was = now;
      was.apLightFlags &= ~AP_COMPOSITE_SURFACE_AIR;
      const float surface = 20000.0f;
      const vec4 toSky(0.5f, 1e9f, 0.0f, column.ray.w), toSurface(0.5f, surface * 0.001f, 0.0f, column.ray.w);
      const Results sky = world.eval(Case::Cloud, now, column.at(0.0f), toSky);
      const Results skyWas = world.eval(Case::Cloud, was, column.at(0.0f), toSky);
      CHECK(std::memcmp(&sky, &skyWas, sizeof(sky)) == 0);

      // The cloud's share of the pixel: the pixel less what shows through it.
      const auto share = [&](const Results& march, float surfaceDistance, bool surfaceAir) {
        AirColumn c = column;
        if (!surfaceAir) {
          c.args.apLightFlags &= ~AP_COMPOSITE_SURFACE_AIR;
        }
        const vec3 behind = surfaceDistance > 0.0f ? vec3(0.0f)
          : rgb(world.eval(Case::Sky, f.host, column.at(0.0f)).v[2]);
        setCloud(world, rgb(march.v[0]), 1.0f - march.v[0].w, march.v[1].x, march.v[1].y);
        const float covered = luminance(vec4(c.pixel(surfaceDistance, behind, true), 0.0f));
        setCloud(world, vec3(0.0f), 0.0f, -1.0f, 0.0f);
        return covered - march.v[0].w * luminance(vec4(c.pixel(surfaceDistance, behind, true), 0.0f));
      };
      const Results hit = world.eval(Case::Cloud, now, column.at(0.0f), toSurface);
      CHECK(hit.v[1].y * 1000.0f > column.range() && hit.v[0].w < 0.9f);
      const float onSky = share(sky, 0.0f, true);
      const float onSurface = share(hit, surface, true);
      const float onSurfaceWas = share(world.eval(Case::Cloud, was, column.at(0.0f), toSurface), surface, false);
      if (g_report) {
        std::printf("deck past the range, g %.2f, %2.0f deg from the sun: on sky %.3e, on a far surface %.3e -> %.3e cd/m^2\n",
                    mie, angle, onSky * f.host.apDebugNitsPerUnit, onSurfaceWas * f.host.apDebugNitsPerUnit,
                    onSurface * f.host.apDebugNitsPerUnit);
      }
      if (angle >= 15.0f) {
        CHECK(std::fabs(onSurface / onSky - 1.0f) < 0.05f);
        CHECK(std::fabs(onSurface / onSurfaceWas - 1.0f) < 0.05f);
      } else {
        CHECK(onSurface <= 1.05f * onSurfaceWas);
      }
    }
  }
}

void report() {
  std::printf("sun  moon  key |  sky horiz  skyMean/2  Psi_ms    glow*T   fog     farFogHost farFogKey bankT bank\n");
  struct Light { float sun; float moon; };
  for (const Light l : { Light { 30, 0 }, { 5, 0 }, { 0, 0 }, { -2, 0 }, { -3, 0 }, { -4, 0 }, { -6, 0 }, { -9, 0 },
                         { -12, 0 }, { -15, 0 }, { -30, 0 }, { -6, 1 }, { -12, 1 }, { -30, 1 } }) {
    Settings s = fogScene(l.sun);
    if (l.moon > 0.0f) {
      s.moons[0].enabled = true;
      s.moons[0].elevation = 45.0f;
      s.moons[0].phase = 0.5f;
    }
    const Frame f = makeFrame(s);
    World world(f);
    const float nits = f.host.apDebugNitsPerUnit;
    const Results sky = world.eval(Case::Sky, f.host, kAlong);
    const Results fog = world.eval(Case::Segment, f.aerial, kAlong, vec4(1.0f, 1.0f, 0.0f, 1.0f));
    const Results hostFog = world.eval(Case::FarFog, f.host, kAlong);
    const Results keyFog = world.eval(Case::FarFog, f.aerial, kAlong);
    const Results bank = world.eval(Case::Cloud, f.aerial, kAlong, vec4(0.5f, 0.1f, 0.0f, 0.0f));
    const vec4 glow(f.host.nightGlowInScatter * vec3(sky.v[4].x, sky.v[4].y, sky.v[4].z), 0.0f);
    std::printf("%5.1f %2.0f %2u | %9.2e %9.2e %9.2e %9.2e %9.2e %9.2e %9.2e %.4f %9.2e\n", l.sun, l.moon,
                f.host.cloudKeyLight, luminance(sky.v[2]) * nits, 0.5f * luminance(sky.v[0]) * nits,
                luminance(sky.v[3]) * nits, luminance(glow) * nits, luminance(fog.v[0]) * nits,
                luminance(hostFog.v[0]) * nits, luminance(keyFog.v[0]) * nits, bank.v[0].w,
                luminance(bank.v[0]) * nits);
  }
}

// The Fog preset's bank around the camera by day, in front of a surface 100 m away. Inside the haze's
// range the march takes the haze's scene visibility: none in a sealed room, so no light at all, and
// with full visibility the light it had. Past the range, and with the read off, nothing changes, and
// the bank's extinction never depends on the visibility.
void testCloudSceneShadow() {
  Settings s = fogScene(30.0f);
  s.cloudLayer2BaseHeightMeters = -20.0f;
  s.cloudLayer2DepthMeters = 220.0f;
  const Frame f = makeFrame(s);
  World world(f);
  CHECK(f.aerial.apFroxelSizeX != 0u && (f.aerial.apLightFlags & AP_CLOUD_SCENE_SHADOW) == 0u);
  world.pixelX = 32u;
  world.pixelY = 15u;  // a degree up
  const vec4 ray = world.eval(Case::Ray, f.aerial, vec4(0.0f, 0.0f, 1.0f, 0.0f)).v[0];
  const vec4 dir(ray.x, ray.y, ray.z, 0.0f);
  const AtmosphereArgs off = f.aerial;
  AtmosphereArgs on = off;
  on.apLightFlags |= AP_CLOUD_SCENE_SHADOW;
  const auto march = [&](const AtmosphereArgs& args, float sun, float sky, float fromKm, float toKm) {
    world.sceneSun = Image(1, 1, 1, sun, false, true);
    world.sceneSky = Image(1, 1, 1, sky, false, true);
    return world.eval(Case::Cloud, args, dir, vec4(0.5f, toKm, 0.0f, ray.w), vec4(fromKm, 0.0f, 0.0f, 0.0f));
  };

  const Results plain = march(off, 0.0f, 0.0f, 0.0f, 0.1f);
  const Results open = march(on, 1.0f, 1.0f, 0.0f, 0.1f);
  const Results sealed = march(on, 0.0f, 0.0f, 0.0f, 0.1f);
  const Results noSun = march(on, 0.0f, 1.0f, 0.0f, 0.1f);
  const Results noSky = march(on, 1.0f, 0.0f, 0.0f, 0.1f);
  // The ray meets the grid at its own pixel, with the pixel's forward distance per distance.
  CHECK(plain.v[3].x == 0.0f);
  CHECK(std::fabs(open.v[3].x / (ray.w * f.aerial.worldUnitsPerKm) - 1.0f) < 1e-3f);
  CHECK(std::fabs(open.v[3].y - 32.5f / 64.0f) < 1e-3f && std::fabs(open.v[3].z - 15.5f / 32.0f) < 1e-3f);
  CHECK(luminance(plain.v[0]) > 0.0f && plain.v[0].w < 0.9f);
  CHECK(same(open.v[0], plain.v[0]));
  CHECK(sealed.v[0].x == 0.0f && sealed.v[0].y == 0.0f && sealed.v[0].z == 0.0f);
  CHECK(luminance(noSun.v[0]) > 0.0f && luminance(noSun.v[0]) < 0.9f * luminance(plain.v[0]));
  CHECK(luminance(noSky.v[0]) > 0.0f && luminance(noSky.v[0]) < 0.9f * luminance(plain.v[0]));
  for (const Results& r : { open, sealed, noSun, noSky }) {
    CHECK(r.v[0].w == plain.v[0].w && r.v[1].x == plain.v[1].x && r.v[1].y == plain.v[1].y);
  }
  if (g_report) {
    std::printf("fog bank scene shadow: open %.3e, no sun %.3e, no sky %.3e, sealed %.3e\n",
                luminance(open.v[0]), luminance(noSun.v[0]), luminance(noSky.v[0]), luminance(sealed.v[0]));
  }

  // Past the range: bit for bit the march without the read.
  const float rangeKm = f.aerial.apFroxelRange / open.v[3].x;
  const Results farOff = march(off, 0.0f, 0.0f, 1.2f * rangeKm, 3.0f * rangeKm);
  const Results farSealed = march(on, 0.0f, 0.0f, 1.2f * rangeKm, 3.0f * rangeKm);
  CHECK(luminance(farOff.v[0]) > 0.0f);
  CHECK(std::memcmp(&farOff.v[0], &farSealed.v[0], sizeof(vec4)) == 0);
  CHECK(std::memcmp(&farOff.v[1], &farSealed.v[1], sizeof(vec4)) == 0);
  // Across it (the bank is opaque within the range, so from just inside it): only the part inside is dark.
  const Results acrossOff = march(off, 0.0f, 0.0f, 0.9f * rangeKm, 1.5f * rangeKm);
  const Results acrossSealed = march(on, 0.0f, 0.0f, 0.9f * rangeKm, 1.5f * rangeKm);
  CHECK(luminance(acrossSealed.v[0]) > 0.0f && luminance(acrossSealed.v[0]) < luminance(acrossOff.v[0]));
  CHECK(acrossSealed.v[0].w == acrossOff.v[0].w);
}

} // namespace

int main(int argc, char** argv) {
  g_report = argc > 1 && std::strcmp(argv[1], "--report") == 0;
  if (!World::load()) {
    std::printf("FAILED to load the shaders built for the CPU\n");
    return 1;
  }
  testExtinctionIgnoresLight();
  testNightSkyLight();
  testKeyLight();
  testTwilight();
  testCloudNightAmbient();
  testLampInCloud();
  testCloudInUniformAir();
  testFogBank();
  testGlowOnSurfaces();
  testDistantCloudAir();
  testCloudSceneShadow();
  if (g_report) {
    report();
  }
  std::printf(g_failures ? "%d FAILURES\n" : "shader math: all tests passed\n", g_failures);
  return g_failures ? 1 : 0;
}
