// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#include "test_occluders.h"

#include <cmath>
#include <cstring>
#include <stdexcept>

#include "viewer_shared.h"

namespace numos::viewer {

namespace {

struct Box {
  float lo[3], hi[3];
};

std::vector<Box> sceneBoxes(bool town) {
  std::vector<Box> boxes;
  // The ground plane the viewer draws (y = 0), as a slab, so the ground probes find it.
  boxes.push_back({ { -3000.0f, -1.0f, -3000.0f }, { 3000.0f, 0.0f, 3000.0f } });
  // The slatted roof: beams along z, 1.5 m wide every 4 m along x, 10 to 10.5 m up, over x and z in [-20, 20].
  for (float x = -20.0f; x < 20.0f; x += 4.0f) {
    boxes.push_back({ { x, 10.0f, -20.0f }, { x + 1.5f, 10.5f, 20.0f } });
  }
  // The pillar ring: 24 pillars 25 m out, 1.5 m square, 15 m tall.
  for (int i = 0; i < 24; ++i) {
    const float a = float(i) * (6.28318530718f / 24.0f);
    const float cx = 25.0f * std::cos(a), cz = 25.0f * std::sin(a);
    boxes.push_back({ { cx - 0.75f, 0.0f, cz - 0.75f }, { cx + 0.75f, 15.0f, cz + 0.75f } });
  }
  if (!town) {
    return boxes;
  }
  // --occluders-town: a deterministic town from 40 m to 600 m out (a fixed hash, no RNG state).
  auto hash = [](int x, int z) {
    uint32_t h = uint32_t(x) * 73856093u ^ uint32_t(z) * 19349663u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return float(h & 0xFFFFu) / 65535.0f;
  };
  const float cell = 24.0f;    // street grid
  const float street = 8.0f;   // street width
  for (int gx = -25; gx < 25; ++gx) {
    for (int gz = -25; gz < 25; ++gz) {
      const float x0 = float(gx) * cell, z0 = float(gz) * cell;
      const float cx = x0 + 0.5f * cell, cz = z0 + 0.5f * cell;
      const float r = std::sqrt(cx * cx + cz * cz);
      if (r < 40.0f || r > 600.0f) {
        continue;
      }
      // Two buildings per block, 5-30 m tall.
      const float h0 = 5.0f + 25.0f * hash(gx, gz), h1 = 5.0f + 25.0f * hash(gz + 101, gx);
      const float half = 0.5f * (cell - street);
      boxes.push_back({ { x0, 0.0f, z0 }, { x0 + half - 0.5f, h0, z0 + cell - street } });
      boxes.push_back({ { x0 + half + 0.5f, 0.0f, z0 }, { x0 + 2.0f * half, h1, z0 + cell - street } });
      // Street poles along the street in front of the block: alternately 0.15 m and 0.3 m wide, 6 m tall.
      const float sz = z0 + cell - street + 1.0f;
      for (int k = 0; k < 4; ++k) {
        const float px = x0 + 3.0f + 6.0f * float(k);
        const float w = (k & 1) ? 0.15f : 0.075f;
        boxes.push_back({ { px - w, 0.0f, sz - w }, { px + w, 6.0f, sz + w } });
      }
      // A railing: two 0.05 m bars, 0.5 m and 1 m up, along the block's street side.
      boxes.push_back({ { x0, 0.475f, sz + 1.0f }, { x0 + cell - street, 0.525f, sz + 1.05f } });
      boxes.push_back({ { x0, 0.975f, sz + 1.0f }, { x0 + cell - street, 1.025f, sz + 1.05f } });
    }
  }
  return boxes;
}

uint32_t memoryType(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
    if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
      return i;
    }
  }
  throw std::runtime_error("--occluders: no suitable memory type");
}

VkBuffer makeBuffer(VkPhysicalDevice pd, VkDevice device, TestOccluders& o, VkDeviceSize size, VkBufferUsageFlags usage,
                    bool hostVisible, VkDeviceMemory* memoryOut = nullptr) {
  VkBufferCreateInfo bci { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
  bci.size = size;
  bci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  VkBuffer b;
  check(vkCreateBuffer(device, &bci, nullptr, &b), "vkCreateBuffer (occluders)");
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(device, b, &req);
  VkMemoryAllocateFlagsInfo flags { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
  flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkMemoryAllocateInfo mai { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
  mai.pNext = &flags;
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = memoryType(pd, req.memoryTypeBits, hostVisible
    ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
    : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkDeviceMemory m;
  check(vkAllocateMemory(device, &mai, nullptr, &m), "vkAllocateMemory (occluders)");
  check(vkBindBufferMemory(device, b, m, 0), "vkBindBufferMemory (occluders)");
  o.buffers.push_back(b);
  o.memories.push_back(m);
  if (memoryOut) {
    *memoryOut = m;
  }
  return b;
}

VkDeviceAddress addressOf(VkDevice device, VkBuffer b) {
  VkBufferDeviceAddressInfo info { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
  info.buffer = b;
  return vkGetBufferDeviceAddress(device, &info);
}

template <class T>
T deviceProc(VkDevice device, const char* name) {
  auto f = reinterpret_cast<T>(vkGetDeviceProcAddr(device, name));
  if (!f) {
    throw std::runtime_error(std::string("--occluders: missing ") + name);
  }
  return f;
}

}  // namespace

const std::vector<const char*>& testOccluderExtensions() {
  static const std::vector<const char*> e = { VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                                              VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                              VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME };
  return e;
}

bool testOccludersSupported(VkPhysicalDevice pd) {
  uint32_t count = 0;
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> props(count);
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &count, props.data());
  for (const char* want : testOccluderExtensions()) {
    bool found = false;
    for (const VkExtensionProperties& p : props) {
      found = found || std::strcmp(p.extensionName, want) == 0;
    }
    if (!found) {
      return false;
    }
  }
  return true;
}

TestOccluders buildTestOccluders(VkPhysicalDevice pd, VkDevice device, VkQueue queue, VkCommandPool pool, bool town) {
  auto createAs = deviceProc<PFN_vkCreateAccelerationStructureKHR>(device, "vkCreateAccelerationStructureKHR");
  auto sizes = deviceProc<PFN_vkGetAccelerationStructureBuildSizesKHR>(device, "vkGetAccelerationStructureBuildSizesKHR");
  auto build = deviceProc<PFN_vkCmdBuildAccelerationStructuresKHR>(device, "vkCmdBuildAccelerationStructuresKHR");
  auto asAddress = deviceProc<PFN_vkGetAccelerationStructureDeviceAddressKHR>(device,
    "vkGetAccelerationStructureDeviceAddressKHR");

  TestOccluders o;

  // ---- triangles: 12 per box ----
  std::vector<float> vertices;
  std::vector<uint32_t> indices;
  for (const Box& b : sceneBoxes(town)) {
    const uint32_t base = uint32_t(vertices.size() / 3);
    for (int c = 0; c < 8; ++c) {
      vertices.push_back((c & 1) ? b.hi[0] : b.lo[0]);
      vertices.push_back((c & 2) ? b.hi[1] : b.lo[1]);
      vertices.push_back((c & 4) ? b.hi[2] : b.lo[2]);
    }
    static const uint32_t kFaces[12][3] = { { 0, 1, 3 }, { 0, 3, 2 }, { 4, 6, 7 }, { 4, 7, 5 }, { 0, 4, 5 }, { 0, 5, 1 },
                                            { 2, 3, 7 }, { 2, 7, 6 }, { 0, 2, 6 }, { 0, 6, 4 }, { 1, 5, 7 }, { 1, 7, 3 } };
    for (const auto& f : kFaces) {
      indices.push_back(base + f[0]);
      indices.push_back(base + f[1]);
      indices.push_back(base + f[2]);
    }
  }
  const VkBufferUsageFlags inputUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
  VkDeviceMemory vm, im, instm;
  const VkBuffer vb = makeBuffer(pd, device, o, vertices.size() * sizeof(float), inputUsage, true, &vm);
  const VkBuffer ib = makeBuffer(pd, device, o, indices.size() * sizeof(uint32_t), inputUsage, true, &im);
  void* mapped;
  check(vkMapMemory(device, vm, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
  std::memcpy(mapped, vertices.data(), vertices.size() * sizeof(float));
  vkUnmapMemory(device, vm);
  check(vkMapMemory(device, im, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
  std::memcpy(mapped, indices.data(), indices.size() * sizeof(uint32_t));
  vkUnmapMemory(device, im);

  VkCommandBufferAllocateInfo cai { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
  cai.commandPool = pool;
  cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cai.commandBufferCount = 1;
  VkCommandBuffer cmd;
  check(vkAllocateCommandBuffers(device, &cai, &cmd), "vkAllocateCommandBuffers (occluders)");
  auto submit = [&](auto record) {
    check(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
    VkCommandBufferBeginInfo bi { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    record();
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkSubmitInfo si { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit (occluders)");
    check(vkQueueWaitIdle(queue), "vkQueueWaitIdle (occluders)");
  };

  // ---- bottom level ----
  VkAccelerationStructureGeometryKHR geometry { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
  geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
  geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
  auto& tri = geometry.geometry.triangles;
  tri.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
  tri.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
  tri.vertexData.deviceAddress = addressOf(device, vb);
  tri.vertexStride = 3 * sizeof(float);
  tri.maxVertex = uint32_t(vertices.size() / 3) - 1u;
  tri.indexType = VK_INDEX_TYPE_UINT32;
  tri.indexData.deviceAddress = addressOf(device, ib);
  const uint32_t triangleCount = uint32_t(indices.size() / 3);

  auto buildLevel = [&](VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR& geo,
                        uint32_t primitives, VkAccelerationStructureKHR& as) {
    VkAccelerationStructureBuildGeometryInfoKHR info { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    info.type = type;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = &geo;
    VkAccelerationStructureBuildSizesInfoKHR size { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &primitives, &size);
    const VkBuffer storage = makeBuffer(pd, device, o, size.accelerationStructureSize,
                                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false);
    const VkBuffer scratch = makeBuffer(pd, device, o, size.buildScratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    VkAccelerationStructureCreateInfoKHR aci { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
    aci.buffer = storage;
    aci.size = size.accelerationStructureSize;
    aci.type = type;
    check(createAs(device, &aci, nullptr, &as), "vkCreateAccelerationStructureKHR");
    info.dstAccelerationStructure = as;
    info.scratchData.deviceAddress = addressOf(device, scratch);
    VkAccelerationStructureBuildRangeInfoKHR range {};
    range.primitiveCount = primitives;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    submit([&] { build(cmd, 1, &info, &ranges); });
  };
  buildLevel(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, geometry, triangleCount, o.blas);

  // ---- top level: one instance, opaque mask (OBJECT_MASK_OPAQUE, 1 << 3) ----
  VkAccelerationStructureDeviceAddressInfoKHR ai { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
  ai.accelerationStructure = o.blas;
  VkAccelerationStructureInstanceKHR instance {};
  instance.transform.matrix[0][0] = instance.transform.matrix[1][1] = instance.transform.matrix[2][2] = 1.0f;
  instance.mask = 1u << 3;
  instance.flags = VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
  instance.accelerationStructureReference = asAddress(device, &ai);
  const VkBuffer instb = makeBuffer(pd, device, o, sizeof(instance), inputUsage, true, &instm);
  check(vkMapMemory(device, instm, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
  std::memcpy(mapped, &instance, sizeof(instance));
  vkUnmapMemory(device, instm);
  VkAccelerationStructureGeometryKHR instances { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
  instances.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
  instances.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
  instances.geometry.instances.data.deviceAddress = addressOf(device, instb);
  buildLevel(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, instances, 1u, o.tlas);

  vkFreeCommandBuffers(device, pool, 1, &cmd);
  return o;
}

void destroyTestOccluders(VkDevice device, TestOccluders& o) {
  if (o.tlas || o.blas) {
    auto destroyAs = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
      vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR"));
    if (destroyAs) {
      destroyAs(device, o.tlas, nullptr);
      destroyAs(device, o.blas, nullptr);
    }
  }
  for (VkBuffer b : o.buffers) vkDestroyBuffer(device, b, nullptr);
  for (VkDeviceMemory m : o.memories) vkFreeMemory(device, m, nullptr);
  o = TestOccluders {};
}

}  // namespace numos::viewer
