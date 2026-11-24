// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// The shader library's own math for tests/shader_math.cpp, compiled by slangc for the CPU. One thread
// per dispatch runs the case in testCase.mode and writes its results.

#define ATMOSPHERE_AVAILABLE
#define ATMOSPHERE_TRANSMITTANCE_LUT_AVAILABLE

#include "numos/util/shader_types.h"
#include "numos/lib/atmosphere_args.h"
#include "numos/util/camera.slangh"

struct TestCase {
  vec4 a;
  vec4 b;
  vec4 c;
  uint mode;
  uint flags;   // kTestWith*
  uint pixelX;  // of the 64 x 32 test camera
  uint pixelY;
};

layout(binding = 0) ConstantBuffer<AtmosphereArgs> testArgs;
layout(binding = 1) ConstantBuffer<TestCase> testCase;
layout(binding = 2) RWStructuredBuffer<vec4> testResults;
layout(binding = 3) Texture2D<float4> AtmosphereTransmittanceLut;
layout(binding = 4) Texture2D<float4> AtmosphereMultiscatteringLut;
layout(binding = 5) Texture2D<float4> AtmosphereSkyViewLut;
layout(binding = 6) SamplerState AtmosphereSkyViewSampler;
layout(binding = 7) Texture2D<float4> AtmosphereCloudSkyTransmittanceLut;
layout(binding = 8) Texture3D<float2> AtmosphereCloudShadowMap;
layout(binding = 9) SamplerState AtmosphereCloudNoise3DSampler;
layout(binding = 10) Texture2D<float4> AtmosphereCloudSecondaryLut;
layout(binding = 11) Texture2DArray<float> BlueNoise;
layout(binding = 12) Texture3D<float> AtmosphereCloudNvdfSdf;
layout(binding = 13) Texture3D<float4> AtmosphereCloudDetailNoise3D;
layout(binding = 14) ConstantBuffer<Camera> testCamera;
layout(binding = 15) Texture3D<float4> testEmptyVolume;  // no in-scatter
layout(binding = 16) Texture3D<float4> testClearVolume;  // transmittance and visibility 1
// The haze's scene visibility the cloud march reads (sun in A, sky in R), when the case sets
// AP_CLOUD_SCENE_SHADOW.
layout(binding = 25) Texture3D<float4> CloudSceneSunVisibility;
layout(binding = 26) Texture3D<float4> CloudSceneSkyVisibility;
#define CLOUD_SCENE_VISIBILITY_AVAILABLE

#include "numos/lib/atmosphere_common.slangh"
#include "numos/lib/cloud_march_common.slangh"
#include "numos/host/numos_host.slangh"

layout(binding = 17) StructuredBuffer<AerialPerspectiveLight> testLights;
layout(binding = 18) StructuredBuffer<uint> testClusters;
layout(binding = 19) Texture2D<float4> testCloudRender;
layout(binding = 20) Texture2D<float4> testCloudDepth;
layout(binding = 21) Texture2D<float> testTileDepth;
layout(binding = 22) Texture3D<float4> testNearScatter;
layout(binding = 23) Texture3D<float4> testFarScatter;
layout(binding = 24) Texture3D<float4> testFarTransmittance;

static const uint kTestSegment = 0u;    // apIntegrateSegment
static const uint kTestSky = 1u;        // the baked sky's light on a point below it
static const uint kTestFarFog = 2u;     // the host's far fog
static const uint kTestExtinction = 3u; // closed-form transmittance
static const uint kTestCloud = 4u;      // one cloud march
static const uint kTestComposite = 5u;  // the host's composite, over volumes without in-scatter
static const uint kTestAirSegment = 6u; // the host's segment for secondary rays
static const uint kTestPixel = 7u;      // a pixel as a host composites it: the clouds, then the air
static const uint kTestRay = 8u;        // a pixel's direction (Y-up) and forward distance per distance

// testCase.flags
static const uint kTestWithCloudDepth = 1u;  // the host passes the cloud's depth
static const uint kTestWithTileDepth = 2u;   // and takes the depth-aware overload

[shader("compute")]
[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  const AtmosphereArgs args = testArgs;
  const vec3 dir = normalize(testCase.a.xyz);
  const float lengthWorld = testCase.a.w;
  const uint mode = testCase.mode;
  if (mode == kTestSegment) {
    vec3 inScatter = vec3(0.0f);
    vec3 transmittance = vec3(1.0f);
    const uint steps = 64u;
    const vec3 skyAmbient = apSkyAmbient(args, AtmosphereSkyViewLut, AtmosphereSkyViewSampler);
    for (uint i = 0u; i < steps; ++i) {
      apIntegrateSegment(args.cameraPosition + dir * ((float(i) + 0.5f) * lengthWorld / float(steps)), dir,
                         lengthWorld / float(steps), testCase.b.w > 0.0f, testCase.b.x, testCase.b.y, 1.0f, vec3(0.0f),
                         skyAmbient, args, AtmosphereTransmittanceLut, AtmosphereMultiscatteringLut, AtmosphereSkyViewSampler,
                         inScatter, transmittance);
    }
    testResults[0] = vec4(inScatter, 0.0f);
    testResults[1] = vec4(transmittance, 0.0f);
  } else if (mode == kTestSky) {
    vec3 meanSum = vec3(0.0f);
    vec3 cosineSum = vec3(0.0f);
    const uint rings = 32u;
    const uint azimuths = 64u;
    for (uint j = 0u; j < rings; ++j) {
      const float mu = (float(j) + 0.5f) / float(rings);
      for (uint i = 0u; i < azimuths; ++i) {
        const float phi = (float(i) + 0.5f) * 2.0f * kPi / float(azimuths);
        const float s = sqrt(1.0f - mu * mu);
        const vec3 sky = sampleSkyViewLutForRay(vec3(s * cos(phi), mu, s * sin(phi)), AtmosphereSkyViewLut,
                                                AtmosphereSkyViewSampler);
        meanSum += sky;
        cosineSum += sky * (2.0f * mu);
      }
    }
    testResults[0] = vec4(meanSum / float(rings * azimuths), 0.0f);    // mean upper-hemisphere radiance
    testResults[1] = vec4(cosineSum / float(rings * azimuths), 0.0f);  // irradiance / pi
    testResults[2] = vec4(sampleSkyViewLutForRay(dir, AtmosphereSkyViewLut, AtmosphereSkyViewSampler), 0.0f);
    testResults[3] = vec4(sampleMultiscatteringLut(AtmosphereMultiscatteringLut, AtmosphereSkyViewSampler,
                            max(args.cameraAltitudeKm, 0.0f), normalize(args.sunDirection).y, args) * args.sunIlluminance, 0.0f);
    testResults[5] = vec4(apSkyAmbient(args, AtmosphereSkyViewLut, AtmosphereSkyViewSampler), 0.0f);
    testResults[4] = vec4(sampleTransmittanceLut(AtmosphereTransmittanceLut, AtmosphereSkyViewSampler,
                            max(args.cameraAltitudeKm, 0.0f), 0.5f, args), 0.0f);
  } else if (mode == kTestFarFog) {
    testResults[0] = vec4(numosFarFogRadiance(dir, args), 0.0f);
  } else if (mode == kTestExtinction) {
    testResults[0] = vec4(apNearTransmittance(dir, lengthWorld, args), 0.0f);
    testResults[1] = vec4(apFogOpticalDepth(dir, 0.0f, lengthWorld, args));
  } else if (mode == kTestCloud) {
    // b.y: the surface's distance in km; b.w: the pixel's forward distance per distance, where the test
    // marches as the screen pass does, 0 for a march that takes all of the air light.
    // c.x: where the march starts, in km (0: at the camera).
    CloudShadeContext ctx = buildCloudShadeContext(args);
    if (testCase.b.w > 0.0f) {
      ctx.airFromKm = cloudAirFromKm(testCase.b.y, testCase.b.w, args);
    }
    cloudSceneVisibilityBeginRay(ctx, testCamera, dir, args);
    vec3 radiance = vec3(0.0f);
    float transmittance = 1.0f;
    float entryKm, meanKm;
    marchCloudLayers(dir, testCase.b.x, testCase.b.x, testCase.c.x, testCase.b.y, args.cloudViewSamples, ctx, args,
                     radiance, transmittance, entryKm, meanKm);
    testResults[0] = vec4(radiance, transmittance);
    testResults[1] = vec4(entryKm, meanKm, 0.0f, 0.0f);
    testResults[2] = vec4(ctx.skyRadianceDown, 0.0f);
    testResults[3] = vec4(ctx.sceneForwardPerKm, ctx.sceneUv, 0.0f);
  } else if (mode == kTestComposite) {
    // a.w: the surface's distance, 0 for a sky pixel; b: the radiance behind the air; c: the cloud
    // laid over it (cloudOverPixel).
    const uint2 pixel = uint2(32u, 16u);
    vec3 radiance = testCase.b.rgb;
    vec3 airInScatter, airTransmittance;
    apCompositeAir(testCamera, args, testEmptyVolume, testEmptyVolume, testClearVolume, testClearVolume,
                   testLights, testClusters, AtmosphereSkyViewSampler, pixel, !(lengthWorld > 0.0f), lengthWorld,
                   vec3(1.0f), vec3(1.0f), testCase.c, radiance, airInScatter, airTransmittance);
    testResults[0] = vec4(radiance, 0.0f);
    testResults[1] = vec4(airTransmittance, 0.0f);
    testResults[2] = vec4(airInScatter, 0.0f);
  } else if (mode == kTestPixel) {
    // a.w: the surface's distance, 0 for a sky pixel; b: the radiance behind.
    const uint2 pixel = uint2(testCase.pixelX, testCase.pixelY);
    const bool miss = !(lengthWorld > 0.0f);
    vec3 radiance = testCase.b.rgb;
    vec3 alphaBlend = vec3(0.0f);
    vec3 foreground = vec3(0.0f);
    vec4 cloud;
    numosApplyCloudComposite(testCamera, args, testCloudRender, testCloudDepth, testFarScatter, testFarTransmittance,
                             AtmosphereSkyViewSampler, pixel, miss, lengthWorld, 1.0f, vec3(1.0f), radiance,
                             alphaBlend, false, 0.0f, foreground, 0.0f, false, cloud);
    const float meanKm = testCloudDepth.Load(int3(pixel, 0)).y;
    if (testCase.flags == (kTestWithCloudDepth | kTestWithTileDepth)) {
      numosApplyAerialPerspective(testCamera, args, false, testNearScatter, testTileDepth, testFarScatter,
                                  testFarTransmittance, testClearVolume, testLights, testClusters,
                                  AtmosphereSkyViewSampler, pixel, miss, lengthWorld, vec3(1.0f), vec3(1.0f),
                                  cloud, radiance, meanKm);
    } else if (testCase.flags == kTestWithTileDepth) {
      numosApplyAerialPerspective(testCamera, args, false, testNearScatter, testTileDepth, testFarScatter,
                                  testFarTransmittance, testClearVolume, testLights, testClusters,
                                  AtmosphereSkyViewSampler, pixel, miss, lengthWorld, vec3(1.0f), vec3(1.0f),
                                  cloud, radiance);
    } else if (testCase.flags == kTestWithCloudDepth) {
      numosApplyAerialPerspective(testCamera, args, false, testNearScatter, testFarScatter,
                                  testFarTransmittance, testClearVolume, testLights, testClusters,
                                  AtmosphereSkyViewSampler, pixel, miss, lengthWorld, vec3(1.0f), vec3(1.0f),
                                  cloud, radiance, meanKm);
    } else {
      numosApplyAerialPerspective(testCamera, args, false, testNearScatter, testFarScatter,
                                  testFarTransmittance, testClearVolume, testLights, testClusters,
                                  AtmosphereSkyViewSampler, pixel, miss, lengthWorld, vec3(1.0f), vec3(1.0f),
                                  cloud, radiance);
    }
    testResults[0] = vec4(radiance, 0.0f);
    testResults[1] = cloud;
  } else if (mode == kTestRay) {
    const CameraDirections ray = cameraScreenUVToDirection(testCamera,
      cameraPixelCoordinateToScreenUV(testCamera, int2(testCase.pixelX, testCase.pixelY)), false);
    testResults[0] = vec4(normalize(worldToAtmosphereYUp(ray.worldDirection, args.isZUp != 0u, args.flipUpAxis != 0u)),
                          abs(ray.viewDirection.z));
  } else if (mode == kTestAirSegment) {
    vec3 transmittance;
    testResults[0] = vec4(numosAirSegment(testCamera, args, args.cameraPosition, dir, lengthWorld, 16u, 0.5f,
                                          testClearVolume, testClearVolume, AtmosphereSkyViewSampler,
                                          AtmosphereTransmittanceLut, AtmosphereMultiscatteringLut,
                                          AtmosphereCloudShadowMap, AtmosphereCloudNoise3DSampler, transmittance), 0.0f);
  }
}
