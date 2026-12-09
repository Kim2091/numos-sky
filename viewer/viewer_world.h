// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#pragma once

// TEST ONLY (viewer --world): the synthetic world of tests/ground_world.h as a real Vulkan TLAS, rebuilt
// every frame from what a game would have drawn for the frame's camera (frustum and occlusion culling,
// sunk LOD land beyond the loaded area, a sea bed far below, the lake's water surface under its own
// instance mask bit), so NUMOS's own ray passes (the ground
// probes, the haze's shadow rays) run on the GPU against a culled scene. The picture is drawn by
// viewer_scene.h, which holds the same world as formulas and shows all of it.
//
// One bottom-level structure per 100 m land tile (its triangles in world space; the LOD sink is the
// instance's translation), one unit cube instanced for every building, deck segment and the sea bed.

#include <cstring>
#include <stdexcept>
#include <vector>

#include <vulkan/vulkan.h>

#include "../tests/ground_scenarios.h"

namespace numos::viewer {

class ViewerWorld {
public:
  groundworld::Scene scene;

  ViewerWorld(VkPhysicalDevice physicalDevice, VkDevice device, VkQueue queue, VkCommandPool pool, uint32_t framesInFlight,
              const groundworld::HostModel& model)
    : m_physicalDevice(physicalDevice), m_device(device) {
    scene.model = model;
#define NUMOS_VIEWER_WORLD_FN(name) m_##name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    if (!m_##name) throw std::runtime_error("missing " #name)
    NUMOS_VIEWER_WORLD_FN(vkCreateAccelerationStructureKHR);
    NUMOS_VIEWER_WORLD_FN(vkDestroyAccelerationStructureKHR);
    NUMOS_VIEWER_WORLD_FN(vkGetAccelerationStructureBuildSizesKHR);
    NUMOS_VIEWER_WORLD_FN(vkGetAccelerationStructureDeviceAddressKHR);
    NUMOS_VIEWER_WORLD_FN(vkCmdBuildAccelerationStructuresKHR);
#undef NUMOS_VIEWER_WORLD_FN
    build(queue, pool, framesInFlight);
  }
  ~ViewerWorld() {
    for (VkAccelerationStructureKHR as : m_structures) {
      m_vkDestroyAccelerationStructureKHR(m_device, as, nullptr);
    }
    for (Buffer& b : m_buffers) {
      vkDestroyBuffer(m_device, b.buffer, nullptr);
      vkFreeMemory(m_device, b.memory, nullptr);
    }
  }
  ViewerWorld(const ViewerWorld&) = delete;
  ViewerWorld& operator=(const ViewerWorld&) = delete;

  // The frame's TLAS, as FrameInputs::opaqueTlas wants it.
  uint64_t tlas() const { return uint64_t(m_tlas); }
  uint32_t instancesLastFrame() const { return m_lastInstances; }

  // Culls for `view` and rebuilds the TLAS in `cmd` (recording), before anything of the frame uses it.
  void update(VkCommandBuffer cmd, const groundworld::View& view, uint32_t frameSlot) {
    scene.centre = view.position;
    scene.setView(view);
    VkAccelerationStructureInstanceKHR* out = static_cast<VkAccelerationStructureInstanceKHR*>(m_instanceBuffers[frameSlot].mapped);
    uint32_t count = 0;
    auto add = [&](VkDeviceAddress blas, float sx, float sy, float sz, float tx, float ty, float tz,
                   uint32_t mask = groundworld::kOpaqueMask) {
      VkAccelerationStructureInstanceKHR& i = out[count++];
      std::memset(&i, 0, sizeof(i));
      i.transform.matrix[0][0] = sx;
      i.transform.matrix[1][1] = sy;
      i.transform.matrix[2][2] = sz;
      i.transform.matrix[0][3] = tx;
      i.transform.matrix[1][3] = ty;
      i.transform.matrix[2][3] = tz;
      i.mask = mask;
      i.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR | VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
      i.accelerationStructureReference = blas;
    };
    using groundworld::World;
    for (const Tile& tile : m_tiles) {
      if (scene.present(tile.id)) {
        add(tile.address, 1.0f, 1.0f, 1.0f, 0.0f, scene.isLod(tile.x, tile.z) ? -float(scene.model.lodSinkMeters) : 0.0f, 0.0f);
      }
    }
    for (int ix = -6; ix <= 5; ++ix) {
      for (int iz = -6; iz <= 5; ++iz) {
        double top = 0.0;
        const int id = World::buildingOnLot(ix, iz, top);
        if (id >= 0 && scene.present(id)) {
          const float base = float(World::kTownLevel - 1.0);
          add(m_cubeAddress, float(2.0 * World::kLotHalf), float(top) - base, float(2.0 * World::kLotHalf),
              float((ix + 0.5) * World::kLot - World::kLotHalf), base, float((iz + 0.5) * World::kLot - World::kLotHalf));
        }
      }
    }
    for (int s = 0; s < 16; ++s) {
      if (scene.present(1000 + s)) {
        add(m_cubeAddress, 100.0f, float(World::kDeckThickness), float(2.0 * World::kDeckHalfWidth),
            float(s * 100.0 - World::kDeckHalfLength), float(World::kDeckTop - World::kDeckThickness),
            float(World::kDeckZ - World::kDeckHalfWidth));
      }
    }
    if (scene.model.seaBed) {
      add(m_cubeAddress, 12000.0f, 1.0f, 12000.0f, -6000.0f, float(World::kSeaBed) - 1.0f, -6000.0f);
    }
    // The lake's water: a slab per tile whose top is the surface, not opaque (its own mask bit).
    for (double z = World::kLakeZ - World::kLakeWaterHalf; scene.model.water && z < World::kLakeZ + World::kLakeWaterHalf; z += World::kTile) {
      for (double x = World::kLakeX - World::kLakeWaterHalf; x < World::kLakeX + World::kLakeWaterHalf; x += World::kTile) {
        if (scene.present(groundworld::Scene::waterId(x + 1.0, z + 1.0))) {
          add(m_cubeAddress, float(World::kTile), 0.5f, float(World::kTile), float(x), float(World::kLakeLevel) - 0.5f, float(z),
              groundworld::kWaterMask);
        }
      }
    }
    m_lastInstances = count;

    fullBarrier(cmd);
    VkAccelerationStructureGeometryKHR geometry { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
    geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geometry.geometry.instances.data.deviceAddress = m_instanceBuffers[frameSlot].address;
    VkAccelerationStructureBuildGeometryInfoKHR info { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.dstAccelerationStructure = m_tlas;
    info.geometryCount = 1;
    info.pGeometries = &geometry;
    info.scratchData.deviceAddress = m_tlasScratch;
    VkAccelerationStructureBuildRangeInfoKHR range {};
    range.primitiveCount = count;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    m_vkCmdBuildAccelerationStructuresKHR(cmd, 1, &info, &ranges);
    fullBarrier(cmd);
  }

private:
  struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    void* mapped = nullptr;
  };
  struct Tile {
    int id;
    double x, z;  // centre
    VkDeviceAddress address;
  };
  static constexpr uint32_t kTileQuads = 8;
  static constexpr uint32_t kTileVertices = (kTileQuads + 1) * (kTileQuads + 1);
  static constexpr uint32_t kTileTriangles = kTileQuads * kTileQuads * 2;

  static void check(VkResult r, const char* what) {
    if (r != VK_SUCCESS) throw std::runtime_error(std::string(what) + " failed");
  }
  static void fullBarrier(VkCommandBuffer cmd) {
    VkMemoryBarrier barrier { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
    barrier.srcAccessMask = barrier.dstAccessMask =
      VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
  }

  Buffer makeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible) {
    Buffer b;
    VkBufferCreateInfo bci { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = std::max<VkDeviceSize>(size, 256);
    bci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    check(vkCreateBuffer(m_device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(m_device, b.buffer, &req);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &mp);
    const VkMemoryPropertyFlags want = hostVisible
      ? VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
      : VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
      if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
        type = i;
        break;
      }
    }
    if (type == ~0u) throw std::runtime_error("no memory type for the world's buffers");
    VkMemoryAllocateFlagsInfo flags { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo mai { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.pNext = &flags;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    check(vkAllocateMemory(m_device, &mai, nullptr, &b.memory), "vkAllocateMemory");
    check(vkBindBufferMemory(m_device, b.buffer, b.memory, 0), "vkBindBufferMemory");
    VkBufferDeviceAddressInfo ai { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
    ai.buffer = b.buffer;
    b.address = vkGetBufferDeviceAddress(m_device, &ai);
    if (hostVisible) {
      check(vkMapMemory(m_device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "vkMapMemory");
    }
    m_buffers.push_back(b);
    return b;
  }

  VkAccelerationStructureKHR makeStructure(const Buffer& storage, VkDeviceSize offset, VkDeviceSize size,
                                           VkAccelerationStructureTypeKHR type, VkDeviceAddress& address) {
    VkAccelerationStructureCreateInfoKHR ci { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
    ci.buffer = storage.buffer;
    ci.offset = offset;
    ci.size = size;
    ci.type = type;
    VkAccelerationStructureKHR as;
    check(m_vkCreateAccelerationStructureKHR(m_device, &ci, nullptr, &as), "vkCreateAccelerationStructureKHR");
    VkAccelerationStructureDeviceAddressInfoKHR ai { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
    ai.accelerationStructure = as;
    address = m_vkGetAccelerationStructureDeviceAddressKHR(m_device, &ai);
    m_structures.push_back(as);
    return as;
  }

  void build(VkQueue queue, VkCommandPool pool, uint32_t framesInFlight) {
    using groundworld::World;
    VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
    VkPhysicalDeviceProperties2 props { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
    props.pNext = &asProps;
    vkGetPhysicalDeviceProperties2(m_physicalDevice, &props);
    const VkDeviceSize scratchAlign = std::max<VkDeviceSize>(asProps.minAccelerationStructureScratchOffsetAlignment, 16);
    auto up = [](VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; };

    // The land tiles the world holds, and their vertices (full detail, world space).
    const int reach = int(std::ceil(scene.model.drawMeters / World::kTile)) + 1;
    std::vector<float> vertices;
    for (int iz = -reach; iz < reach; ++iz) {
      for (int ix = -reach; ix < reach; ++ix) {
        const double cx = (ix + 0.5) * World::kTile, cz = (iz + 0.5) * World::kTile;
        if (!scene.exists(cx, cz)) {
          continue;
        }
        m_tiles.push_back({ groundworld::Scene::tileId(cx, cz), cx, cz, 0 });
        for (uint32_t j = 0; j <= kTileQuads; ++j) {
          for (uint32_t i = 0; i <= kTileQuads; ++i) {
            const double x = ix * World::kTile + World::kTile * i / kTileQuads, z = iz * World::kTile + World::kTile * j / kTileQuads;
            vertices.push_back(float(x));
            vertices.push_back(float(World::terrain(x, z)));
            vertices.push_back(float(z));
          }
        }
      }
    }
    // The unit cube (0..1 on each axis) comes last.
    const uint32_t cubeFirstVertex = uint32_t(vertices.size() / 3);
    for (int i = 0; i < 8; ++i) {
      vertices.push_back(float(i & 1));
      vertices.push_back(float((i >> 1) & 1));
      vertices.push_back(float((i >> 2) & 1));
    }
    std::vector<uint32_t> indices;
    for (uint32_t j = 0; j < kTileQuads; ++j) {
      for (uint32_t i = 0; i < kTileQuads; ++i) {
        const uint32_t a = j * (kTileQuads + 1) + i, b = a + 1, c = a + kTileQuads + 1, d = c + 1;
        indices.insert(indices.end(), { a, c, b, b, c, d });
      }
    }
    const uint32_t cubeFirstIndex = uint32_t(indices.size());
    const uint32_t cube[36] = { 0, 1, 3, 0, 3, 2,  4, 6, 7, 4, 7, 5,  0, 4, 5, 0, 5, 1,  2, 3, 7, 2, 7, 6,  0, 2, 6, 0, 6, 4,  1, 5, 7, 1, 7, 3 };
    indices.insert(indices.end(), cube, cube + 36);

    const VkBufferUsageFlags inputUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    const Buffer vertexBuffer = makeBuffer(vertices.size() * sizeof(float), inputUsage, true);
    const Buffer indexBuffer = makeBuffer(indices.size() * sizeof(uint32_t), inputUsage, true);
    std::memcpy(vertexBuffer.mapped, vertices.data(), vertices.size() * sizeof(float));
    std::memcpy(indexBuffer.mapped, indices.data(), indices.size() * sizeof(uint32_t));

    // Build inputs: every tile, then the cube.
    const size_t count = m_tiles.size() + 1;
    std::vector<VkAccelerationStructureGeometryKHR> geometries(count, VkAccelerationStructureGeometryKHR { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR });
    std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos(count, VkAccelerationStructureBuildGeometryInfoKHR { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR });
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges(count);
    std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> rangePointers(count);
    std::vector<VkDeviceSize> sizes(count), scratchSizes(count);
    VkDeviceSize storageTotal = 0, scratchTotal = 0;
    for (size_t n = 0; n < count; ++n) {
      const bool isCube = n == m_tiles.size();
      VkAccelerationStructureGeometryKHR& g = geometries[n];
      g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
      g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
      g.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
      g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
      g.geometry.triangles.vertexData.deviceAddress = vertexBuffer.address;
      g.geometry.triangles.vertexStride = 3 * sizeof(float);
      g.geometry.triangles.maxVertex = isCube ? 7 : kTileVertices - 1;
      g.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
      g.geometry.triangles.indexData.deviceAddress = indexBuffer.address;
      ranges[n].primitiveCount = isCube ? 12 : kTileTriangles;
      ranges[n].primitiveOffset = isCube ? cubeFirstIndex * sizeof(uint32_t) : 0;
      ranges[n].firstVertex = isCube ? cubeFirstVertex : uint32_t(n) * kTileVertices;
      rangePointers[n] = &ranges[n];
      VkAccelerationStructureBuildGeometryInfoKHR& info = infos[n];
      info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
      info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
      info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
      info.geometryCount = 1;
      info.pGeometries = &g;
      VkAccelerationStructureBuildSizesInfoKHR size { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
      m_vkGetAccelerationStructureBuildSizesKHR(m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
                                                &ranges[n].primitiveCount, &size);
      sizes[n] = up(size.accelerationStructureSize, 256);
      scratchSizes[n] = up(size.buildScratchSize, scratchAlign);
      storageTotal += sizes[n];
      scratchTotal += scratchSizes[n];
    }
    const Buffer storage = makeBuffer(storageTotal, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false);
    const Buffer scratch = makeBuffer(scratchTotal + scratchAlign, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    VkDeviceSize storageOffset = 0, scratchOffset = up(scratch.address, scratchAlign) - scratch.address;
    for (size_t n = 0; n < count; ++n) {
      VkDeviceAddress address = 0;
      infos[n].dstAccelerationStructure = makeStructure(storage, storageOffset, sizes[n], VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, address);
      infos[n].scratchData.deviceAddress = scratch.address + scratchOffset;
      storageOffset += sizes[n];
      scratchOffset += scratchSizes[n];
      (n == m_tiles.size() ? m_cubeAddress : m_tiles[n].address) = address;
    }

    // The TLAS, sized for everything at once.
    const uint32_t maxInstances = uint32_t(m_tiles.size()) + 144 + 16 + 1 + 256;
    for (uint32_t f = 0; f < framesInFlight; ++f) {
      m_instanceBuffers.push_back(makeBuffer(VkDeviceSize(maxInstances) * sizeof(VkAccelerationStructureInstanceKHR), inputUsage, true));
    }
    VkAccelerationStructureGeometryKHR tg { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR ti { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    ti.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    ti.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    ti.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    ti.geometryCount = 1;
    ti.pGeometries = &tg;
    VkAccelerationStructureBuildSizesInfoKHR ts { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    m_vkGetAccelerationStructureBuildSizesKHR(m_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &ti, &maxInstances, &ts);
    const Buffer tlasStorage = makeBuffer(ts.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false);
    const Buffer tlasScratch = makeBuffer(ts.buildScratchSize + scratchAlign, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    m_tlasScratch = up(tlasScratch.address, scratchAlign);
    VkDeviceAddress unused = 0;
    m_tlas = makeStructure(tlasStorage, 0, ts.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, unused);

    // Build every bottom-level structure once.
    VkCommandBufferAllocateInfo cai { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(m_device, &cai, &cmd), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    m_vkCmdBuildAccelerationStructuresKHR(cmd, uint32_t(count), infos.data(), rangePointers.data());
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkSubmitInfo si { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit");
    check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
    vkFreeCommandBuffers(m_device, pool, 1, &cmd);
  }

  VkPhysicalDevice m_physicalDevice;
  VkDevice m_device;
  PFN_vkCreateAccelerationStructureKHR m_vkCreateAccelerationStructureKHR = nullptr;
  PFN_vkDestroyAccelerationStructureKHR m_vkDestroyAccelerationStructureKHR = nullptr;
  PFN_vkGetAccelerationStructureBuildSizesKHR m_vkGetAccelerationStructureBuildSizesKHR = nullptr;
  PFN_vkGetAccelerationStructureDeviceAddressKHR m_vkGetAccelerationStructureDeviceAddressKHR = nullptr;
  PFN_vkCmdBuildAccelerationStructuresKHR m_vkCmdBuildAccelerationStructuresKHR = nullptr;
  std::vector<Buffer> m_buffers;
  std::vector<VkAccelerationStructureKHR> m_structures;
  std::vector<Tile> m_tiles;
  std::vector<Buffer> m_instanceBuffers;
  VkDeviceAddress m_cubeAddress = 0;
  VkDeviceAddress m_tlasScratch = 0;
  VkAccelerationStructureKHR m_tlas = VK_NULL_HANDLE;
  uint32_t m_lastInstances = 0;
};

} // namespace numos::viewer
