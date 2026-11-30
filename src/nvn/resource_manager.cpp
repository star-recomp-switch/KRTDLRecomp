// NVN Resource Manager Implementation

#include "krdtl/nvn/resource_manager.h"
#include "krdtl/nvn/astc_decoder.h"
#include "krdtl/nvn/bc7_encoder.h"
#include "krdtl/shader/shader.h"
#include "krdtl/bfres/cmp_decompress.h"

#include <cstring>
#include <algorithm>
#include <iostream>
#include <set>
#include <fstream>
#include <vector>
// VMA implementation must be defined in exactly one translation unit
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>

namespace krdtl::nvn {

// ============================================================================
// ResourceManager Implementation
// ============================================================================

ResourceManager::ResourceManager(VkDevice device, VkPhysicalDevice physical_device, VkInstance instance)
    : device_(device), physical_device_(physical_device) {
    vkGetPhysicalDeviceMemoryProperties(physical_device_, &memory_properties_);

    // Initialize VMA allocator - let VMA load function pointers automatically
    VmaAllocatorCreateInfo allocator_info{};
    allocator_info.physicalDevice = physical_device_;
    allocator_info.device = device_;
    allocator_info.instance = instance;
    // Don't provide pVulkanFunctions - let VMA load them using vkGetInstanceProcAddr/DeviceProcAddr
    allocator_info.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT |
                           VMA_ALLOCATOR_CREATE_KHR_DEDICATED_ALLOCATION_BIT |
                           VMA_ALLOCATOR_CREATE_KHR_BIND_MEMORY2_BIT;

    VkResult result = vmaCreateAllocator(&allocator_info, &vma_allocator_);
    if (result != VK_SUCCESS) {
        last_error_ = "vmaCreateAllocator failed: " + std::to_string(result);
    }
}

ResourceManager::~ResourceManager() {
    // Cleanup all resources using VMA where applicable
    // Buffers
    for (auto& [handle, buffer] : buffers_) {
        if (buffer.view != VK_NULL_HANDLE) {
            vkDestroyBufferView(device_, buffer.view, nullptr);
        }
        if (buffer.buffer != VK_NULL_HANDLE) {
            // Use VMA to destroy buffer and free memory
            if (buffer.vma_allocation != VK_NULL_HANDLE) {
                vmaDestroyBuffer(vma_allocator_, buffer.buffer, buffer.vma_allocation);
            } else if (buffer.buffer != VK_NULL_HANDLE) {
                vkDestroyBuffer(device_, buffer.buffer, nullptr);
                if (buffer.memory != VK_NULL_HANDLE) {
                    vkFreeMemory(device_, buffer.memory, nullptr);
                }
            }
        }
    }
    buffers_.clear();

    // Textures
    for (auto& [handle, texture] : textures_) {
        for (auto view : texture.mip_views) {
            if (view != VK_NULL_HANDLE) vkDestroyImageView(device_, view, nullptr);
        }
        for (auto view : texture.array_views) {
            if (view != VK_NULL_HANDLE) vkDestroyImageView(device_, view, nullptr);
        }
        if (texture.default_view != VK_NULL_HANDLE) {
            vkDestroyImageView(device_, texture.default_view, nullptr);
        }
        if (texture.image != VK_NULL_HANDLE) {
            if (texture.vma_allocation != VK_NULL_HANDLE) {
                vmaDestroyImage(vma_allocator_, texture.image, texture.vma_allocation);
            } else {
                vkDestroyImage(device_, texture.image, nullptr);
                if (texture.memory != VK_NULL_HANDLE) {
                    vkFreeMemory(device_, texture.memory, nullptr);
                }
            }
        }
    }
    textures_.clear();

    // Samplers
    for (auto& [handle, sampler] : samplers_) {
        if (sampler.sampler != VK_NULL_HANDLE) {
            vkDestroySampler(device_, sampler.sampler, nullptr);
        }
    }
    samplers_.clear();

    // Shader modules
    for (auto& [handle, shader] : shader_modules_) {
        if (shader.module != VK_NULL_HANDLE) {
            vkDestroyShaderModule(device_, shader.module, nullptr);
        }
    }
    shader_modules_.clear();

    // Pipelines
    for (auto& [handle, pipeline] : pipelines_) {
        if (pipeline.pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device_, pipeline.pipeline, nullptr);
        }
        if (pipeline.layout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device_, pipeline.layout, nullptr);
        }
        for (auto layout : pipeline.descriptor_set_layouts) {
            if (layout != VK_NULL_HANDLE) {
                vkDestroyDescriptorSetLayout(device_, layout, nullptr);
            }
        }
    }
    pipelines_.clear();

    // Descriptor sets/pools
    for (auto& [handle, pool] : descriptor_pools_) {
        if (pool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(device_, pool, nullptr);
        }
    }
    descriptor_pools_.clear();

    for (auto& [handle, pool] : descriptor_sets_) {
        // Sets are freed with pool
    }
    descriptor_sets_.clear();

    // Command pools
    for (auto& [handle, pool] : command_pools_) {
        if (pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device_, pool, nullptr);
        }
    }
    command_pools_.clear();

    // Synchronization resources
    for (auto& [handle, fence] : fences_) {
        if (fence.fence != VK_NULL_HANDLE) {
            vkDestroyFence(device_, fence.fence, nullptr);
        }
    }
    fences_.clear();

    for (auto& [handle, semaphore] : semaphores_) {
        if (semaphore.semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, semaphore.semaphore, nullptr);
        }
    }
    semaphores_.clear();

    for (auto& [handle, pool] : timeline_semaphore_pools_) {
        for (auto semaphore : pool.semaphores) {
            if (semaphore != VK_NULL_HANDLE) {
                vkDestroySemaphore(device_, semaphore, nullptr);
            }
        }
    }
    timeline_semaphore_pools_.clear();

    for (auto& [handle, event] : events_) {
        if (event.event != VK_NULL_HANDLE) {
            vkDestroyEvent(device_, event.event, nullptr);
        }
    }
    events_.clear();

    // Destroy VMA allocator last
    if (vma_allocator_ != VK_NULL_HANDLE) {
        vmaDestroyAllocator(vma_allocator_);
        vma_allocator_ = VK_NULL_HANDLE;
    }

    // Destroy pipeline cache
    if (pipeline_cache_ != VK_NULL_HANDLE) {
        vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
        pipeline_cache_ = VK_NULL_HANDLE;
    }
}

bool ResourceManager::initialize() {
    // Nothing special needed for initialization
    return true;
}

// ============================================================================
// Buffer Management
// ============================================================================

uint64_t ResourceManager::create_buffer(const BufferDesc& desc) {
    uint64_t handle = allocate_handle();
    BufferResource resource;
    resource.desc = desc;

    if (!create_buffer_internal(resource)) {
        last_error_ = "Failed to create buffer";
        return 0;
    }

    buffers_[handle] = std::move(resource);
    return handle;
}

bool ResourceManager::create_buffer_internal(BufferResource& resource) {
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = resource.desc.size;
    buffer_info.usage = 0;

    // Convert usage flags
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::VertexBuffer)) {
        buffer_info.usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::IndexBuffer)) {
        buffer_info.usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::ConstantBuffer)) {
        buffer_info.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::ShaderResource)) {
        buffer_info.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::UnorderedAccess)) {
        buffer_info.usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::IndirectArgs)) {
        buffer_info.usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::CopySrc)) {
        buffer_info.usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(BufferUsage::CopyDst)) {
        buffer_info.usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }

    // Default to transfer dst if none specified
    if (buffer_info.usage == 0) {
        buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    }

    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    // Determine memory usage for VMA
    VmaMemoryUsage vma_usage = VMA_MEMORY_USAGE_AUTO;
    VmaAllocationCreateFlags vma_flags = 0;

    if (resource.desc.persistent_map) {
        vma_usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        vma_flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                     VMA_ALLOCATION_CREATE_MAPPED_BIT;
    } else {
        vma_usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }

    if (buffer_info.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        // VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT is set on allocator
        // Device address is handled automatically by VMA
    }

    VmaAllocationCreateInfo vma_alloc_info{};
    vma_alloc_info.usage = vma_usage;
    vma_alloc_info.flags = vma_flags;
    vma_alloc_info.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (resource.desc.persistent_map) {
        vma_alloc_info.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }

    // Use VMA to create buffer and allocate memory in one call
    VmaAllocationInfo vma_alloc_info_out{};
    VkResult result = vmaCreateBuffer(vma_allocator_, &buffer_info, &vma_alloc_info,
                                       &resource.buffer, &resource.vma_allocation, &vma_alloc_info_out);
    if (result != VK_SUCCESS) {
        last_error_ = "vmaCreateBuffer failed: " + std::to_string(result);
        return false;
    }

    // Store VMA allocation handle for later cleanup
    resource.memory = reinterpret_cast<VkDeviceMemory>(resource.vma_allocation);
    resource.gpu_address = 0;

    // Get GPU address if shader device address is used
    if (buffer_info.usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        VkBufferDeviceAddressInfoKHR addr_info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO_KHR};
        addr_info.buffer = resource.buffer;
        resource.gpu_address = vkGetBufferDeviceAddress(device_, &addr_info);
    }

    // Get mapped pointer if persistent
    if (resource.desc.persistent_map) {
        resource.mapped_ptr = vma_alloc_info_out.pMappedData;
    }

    // Create buffer view for constant/storage buffers if needed
    if (buffer_info.usage & (VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
        VkBufferViewCreateInfo view_info{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
        view_info.buffer = resource.buffer;
        view_info.format = VK_FORMAT_UNDEFINED;  // Raw buffer view
        view_info.offset = 0;
        view_info.range = VK_WHOLE_SIZE;
        vkCreateBufferView(device_, &view_info, nullptr, &resource.view);
    }

    return true;
}

void ResourceManager::destroy_buffer(uint64_t handle) {
    auto it = buffers_.find(handle);
    if (it == buffers_.end()) return;

    BufferResource& resource = it->second;
    if (resource.mapped_ptr) {
        unmap_buffer(handle);
    }
    if (resource.view != VK_NULL_HANDLE) {
        vkDestroyBufferView(device_, resource.view, nullptr);
    }
    if (resource.buffer != VK_NULL_HANDLE) {
        // Use VMA to destroy buffer and free memory
        if (resource.vma_allocation != VK_NULL_HANDLE) {
            vmaDestroyBuffer(vma_allocator_, resource.buffer, resource.vma_allocation);
        } else if (resource.buffer != VK_NULL_HANDLE) {
            // Fallback for non-VMA buffers
            vkDestroyBuffer(device_, resource.buffer, nullptr);
            if (resource.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device_, resource.memory, nullptr);
            }
        }
    }
    buffers_.erase(it);
}

std::optional<BufferResource*> ResourceManager::get_buffer(uint64_t handle) {
    auto it = buffers_.find(handle);
    if (it == buffers_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const BufferResource*> ResourceManager::get_buffer(uint64_t handle) const {
    auto it = buffers_.find(handle);
    if (it == buffers_.end()) return std::nullopt;
    return &it->second;
}

void* ResourceManager::map_buffer(uint64_t handle) {
    auto opt = get_buffer(handle);
    if (!opt || !*opt) return nullptr;

    BufferResource* resource = *opt;
    if (resource->mapped_ptr) return resource->mapped_ptr;

    VkResult result = vkMapMemory(device_, resource->memory, 0, VK_WHOLE_SIZE, 0, &resource->mapped_ptr);
    if (result != VK_SUCCESS) {
        last_error_ = "vkMapMemory failed: " + std::to_string(result);
        return nullptr;
    }
    return resource->mapped_ptr;
}

void ResourceManager::unmap_buffer(uint64_t handle) {
    auto opt = get_buffer(handle);
    if (!opt || !*opt) return;

    BufferResource* resource = *opt;
    if (!resource->mapped_ptr) return;

    vkUnmapMemory(device_, resource->memory);
    resource->mapped_ptr = nullptr;
}

uint64_t ResourceManager::get_buffer_gpu_address(uint64_t handle) {
    auto opt = get_buffer(handle);
    if (!opt || !*opt) return 0;
    return (*opt)->gpu_address;
}

// ============================================================================
// Texture Management
// ============================================================================

uint64_t ResourceManager::create_texture(const TextureDesc& desc) {
    uint64_t handle = allocate_handle();
    TextureResource resource;
    resource.desc = desc;

    if (!create_texture_internal(resource)) {
        last_error_ = "Failed to create texture";
        return 0;
    }

    textures_[handle] = std::move(resource);
    return handle;
}

bool ResourceManager::create_texture_internal(TextureResource& resource) {
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = (resource.desc.depth > 1) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    image_info.format = nvn_format_to_vk(resource.desc.format);
    image_info.extent.width = resource.desc.width;
    image_info.extent.height = resource.desc.height;
    image_info.extent.depth = resource.desc.depth;
    image_info.mipLevels = resource.desc.mip_levels;
    image_info.arrayLayers = resource.desc.array_layers;
    image_info.samples = static_cast<VkSampleCountFlagBits>(resource.desc.sample_count);
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    image_info.usage = 0;

    // Convert usage flags
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::ShaderResource)) {
        image_info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::RenderTarget)) {
        image_info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::DepthStencil)) {
        image_info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::UnorderedAccess)) {
        image_info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::CopySrc)) {
        image_info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::CopyDst)) {
        image_info.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::ResolveSrc)) {
        image_info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::ResolveDst)) {
        image_info.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    if (static_cast<uint32_t>(resource.desc.usage) & static_cast<uint32_t>(TextureUsage::Present)) {
        image_info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }

    // Default usage
    if (image_info.usage == 0) {
        image_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }

    // Cube map
    if (resource.desc.flags & 0x1) {  // Assuming bit 0 = cube map
        image_info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    }

    VkResult result = vkCreateImage(device_, &image_info, nullptr, &resource.image);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateImage failed: " + std::to_string(result);
        return false;
    }

    // Use VMA to allocate memory for the image
    VmaAllocationCreateInfo vma_alloc_info{};
    vma_alloc_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    vma_alloc_info.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    VmaAllocationInfo vma_alloc_info_out{};
    result = vmaCreateImage(vma_allocator_, &image_info, &vma_alloc_info,
                             &resource.image, &resource.vma_allocation, &vma_alloc_info_out);
    if (result != VK_SUCCESS) {
        last_error_ = "vmaCreateImage failed: " + std::to_string(result);
        return false;
    }

    // Store VMA allocation handle for later cleanup
    resource.memory = reinterpret_cast<VkDeviceMemory>(resource.vma_allocation);

    // Create default image view
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = resource.image;
    view_info.viewType = (resource.desc.array_layers > 1) ?
        (resource.desc.depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY) :
        (resource.desc.depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D);
    view_info.format = image_info.format;
    view_info.subresourceRange.aspectMask = get_format_aspect(view_info.format);
    view_info.subresourceRange.baseMipLevel = 0;
    view_info.subresourceRange.levelCount = resource.desc.mip_levels;
    view_info.subresourceRange.baseArrayLayer = 0;
    view_info.subresourceRange.layerCount = resource.desc.array_layers;

    result = vkCreateImageView(device_, &view_info, nullptr, &resource.default_view);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateImageView failed: " + std::to_string(result);
        vkFreeMemory(device_, resource.memory, nullptr);
        vkDestroyImage(device_, resource.image, nullptr);
        resource.memory = VK_NULL_HANDLE;
        resource.image = VK_NULL_HANDLE;
        return false;
    }

    // Create per-mip views if needed
    if (resource.desc.mip_levels > 1) {
        resource.mip_views.resize(resource.desc.mip_levels);
        for (uint32_t i = 0; i < resource.desc.mip_levels; ++i) {
            view_info.subresourceRange.baseMipLevel = i;
            view_info.subresourceRange.levelCount = 1;
            vkCreateImageView(device_, &view_info, nullptr, &resource.mip_views[i]);
        }
    }

    // Create per-array views if needed
    if (resource.desc.array_layers > 1) {
        resource.array_views.resize(resource.desc.array_layers);
        for (uint32_t i = 0; i < resource.desc.array_layers; ++i) {
            view_info.subresourceRange.baseMipLevel = 0;
            view_info.subresourceRange.levelCount = resource.desc.mip_levels;
            view_info.subresourceRange.baseArrayLayer = i;
            view_info.subresourceRange.layerCount = 1;
            vkCreateImageView(device_, &view_info, nullptr, &resource.array_views[i]);
        }
    }

    return true;
}

uint64_t ResourceManager::create_texture_from_bfres(const BfresTextureLoadInfo& info) {
    // Map BFRES format to NVN format
    TextureFormat nvn_format = static_cast<TextureFormat>(info.format);

    // Determine if this is an ASTC format that needs transcoding
    bool is_astc = false;
    bool is_srgb = false;
    uint32_t astc_block_w = 4;
    uint32_t astc_block_h = 4;

    switch (nvn_format) {
        case TextureFormat::ASTC_4x4_UNORM: astc_block_w = 4; astc_block_h = 4; is_astc = true; break;
        case TextureFormat::ASTC_5x4_UNORM: astc_block_w = 5; astc_block_h = 4; is_astc = true; break;
        case TextureFormat::ASTC_5x5_UNORM: astc_block_w = 5; astc_block_h = 5; is_astc = true; break;
        case TextureFormat::ASTC_6x5_UNORM: astc_block_w = 6; astc_block_h = 5; is_astc = true; break;
        case TextureFormat::ASTC_6x6_UNORM: astc_block_w = 6; astc_block_h = 6; is_astc = true; break;
        case TextureFormat::ASTC_8x5_UNORM: astc_block_w = 8; astc_block_h = 5; is_astc = true; break;
        case TextureFormat::ASTC_8x6_UNORM: astc_block_w = 8; astc_block_h = 6; is_astc = true; break;
        case TextureFormat::ASTC_8x8_UNORM: astc_block_w = 8; astc_block_h = 8; is_astc = true; break;
        case TextureFormat::ASTC_10x5_UNORM: astc_block_w = 10; astc_block_h = 5; is_astc = true; break;
        case TextureFormat::ASTC_10x6_UNORM: astc_block_w = 10; astc_block_h = 6; is_astc = true; break;
        case TextureFormat::ASTC_10x8_UNORM: astc_block_w = 10; astc_block_h = 8; is_astc = true; break;
        case TextureFormat::ASTC_10x10_UNORM: astc_block_w = 10; astc_block_h = 10; is_astc = true; break;
        case TextureFormat::ASTC_12x10_UNORM: astc_block_w = 12; astc_block_h = 10; is_astc = true; break;
        case TextureFormat::ASTC_12x12_UNORM: astc_block_w = 12; astc_block_h = 12; is_astc = true; break;
        case TextureFormat::ASTC_4x4_SRGB: astc_block_w = 4; astc_block_h = 4; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_5x4_SRGB: astc_block_w = 5; astc_block_h = 4; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_5x5_SRGB: astc_block_w = 5; astc_block_h = 5; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_6x5_SRGB: astc_block_w = 6; astc_block_h = 5; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_6x6_SRGB: astc_block_w = 6; astc_block_h = 6; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_8x5_SRGB: astc_block_w = 8; astc_block_h = 5; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_8x6_SRGB: astc_block_w = 8; astc_block_h = 6; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_8x8_SRGB: astc_block_w = 8; astc_block_h = 8; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_10x5_SRGB: astc_block_w = 10; astc_block_h = 5; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_10x6_SRGB: astc_block_w = 10; astc_block_h = 6; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_10x8_SRGB: astc_block_w = 10; astc_block_h = 8; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_10x10_SRGB: astc_block_w = 10; astc_block_h = 10; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_12x10_SRGB: astc_block_w = 12; astc_block_h = 10; is_astc = true; is_srgb = true; break;
        case TextureFormat::ASTC_12x12_SRGB: astc_block_w = 12; astc_block_h = 12; is_astc = true; is_srgb = true; break;
        default: break;
    }

    // Create texture description
    TextureDesc desc;
    desc.format = is_astc ? (is_srgb ? TextureFormat::BC7_SRGB : TextureFormat::BC7_UNORM) : nvn_format;
    desc.width = info.width;
    desc.height = info.height;
    desc.depth = info.depth;
    desc.array_layers = info.array_layers;
    desc.mip_levels = info.mip_levels;
    desc.sample_count = 1;
    desc.usage = static_cast<TextureUsage>(static_cast<uint32_t>(TextureUsage::ShaderResource) | static_cast<uint32_t>(TextureUsage::CopyDst));
    desc.flags = 0;

    // Create the Vulkan texture (will be BC7 format for ASTC sources)
    uint64_t handle = create_texture(desc);
    if (handle == 0) {
        return 0;
    }

    auto tex_opt = get_texture(handle);
    if (!tex_opt || !*tex_opt) {
        return 0;
    }
    TextureResource* texture = *tex_opt;

    // For ASTC textures, we need to decode and transcode to BC7
    if (is_astc) {
        // Process each mip level
        for (uint32_t mip = 0; mip < info.mip_levels; ++mip) {
            uint32_t mip_offset = (mip < info.mip_offsets.size()) ? info.mip_offsets[mip] : 0;
            uint32_t mip_size = (mip < info.mip_sizes.size()) ? info.mip_sizes[mip] : 0;

            if (mip_offset == 0 && mip_size == 0 && mip > 0) {
                // No more mip data
                break;
            }

            const uint8_t* mip_data = info.data + mip_offset;
            if (mip_size == 0) mip_size = info.data_size;

            // Calculate mip dimensions
            uint32_t mip_width = std::max<uint32_t>(1, info.width >> mip);
            uint32_t mip_height = std::max<uint32_t>(1, info.height >> mip);

            // Decode ASTC to RGBA8, then encode to BC7
            // Each ASTC block is 16 bytes, produces astc_block_w x astc_block_h pixels
            uint32_t blocks_x = (mip_width + astc_block_w - 1) / astc_block_w;
            uint32_t blocks_y = (mip_height + astc_block_h - 1) / astc_block_h;
            uint32_t total_blocks = blocks_x * blocks_y;

            // Allocate intermediate RGBA8 buffer
            std::vector<uint8_t> rgba_buffer(mip_width * mip_height * 4);

            // Decode each ASTC block
            for (uint32_t by = 0; by < blocks_y; ++by) {
                for (uint32_t bx = 0; bx < blocks_x; ++bx) {
                    uint32_t block_idx = by * blocks_x + bx;
                    if (block_idx * 16 >= mip_size) break;

                    const uint8_t* block_data = mip_data + block_idx * 16;

                    // Decode to RGBA8
                    uint32_t out_x = bx * astc_block_w;
                    uint32_t out_y = by * astc_block_h;
                    uint32_t out_stride = mip_width * 4;
                    uint8_t* out_ptr = &rgba_buffer[(out_y * mip_width + out_x) * 4];

                    bool decoded = krdtl::nvn::astc::decode_block(
                        block_data, astc_block_w, astc_block_h, out_ptr, out_stride
                    );

                    if (!decoded) {
                        last_error_ = "ASTC decode failed for block " + std::to_string(block_idx) + " at mip " + std::to_string(mip);
                        return 0;
                    }
                }
            }

            // Now encode RGBA8 to BC7
            // BC7 uses 4x4 blocks
            uint32_t bc7_blocks_x = (mip_width + 3) / 4;
            uint32_t bc7_blocks_y = (mip_height + 3) / 4;
            uint32_t bc7_total_blocks = bc7_blocks_x * bc7_blocks_y;

            std::vector<uint8_t> bc7_buffer(bc7_total_blocks * 16);

            for (uint32_t by = 0; by < bc7_blocks_y; ++by) {
                for (uint32_t bx = 0; bx < bc7_blocks_x; ++bx) {
                    uint32_t bc7_idx = by * bc7_blocks_x + bx;
                    krdtl::nvn::bc7::BC7Block block;

                    // Get 4x4 RGBA block from decoded buffer
                    uint32_t src_x = bx * 4;
                    uint32_t src_y = by * 4;

                    // Extract 4x4 block (handle edge cases)
                    uint8_t rgba_block[4][4][4];  // [y][x][rgba]
                    for (uint32_t y = 0; y < 4; ++y) {
                        for (uint32_t x = 0; x < 4; ++x) {
                            uint32_t px = src_x + x;
                            uint32_t py = src_y + y;
                            if (px < mip_width && py < mip_height) {
                                uint32_t idx = (py * mip_width + px) * 4;
                                rgba_block[y][x][0] = rgba_buffer[idx + 0];
                                rgba_block[y][x][1] = rgba_buffer[idx + 1];
                                rgba_block[y][x][2] = rgba_buffer[idx + 2];
                                rgba_block[y][x][3] = rgba_buffer[idx + 3];
                            } else {
                                // Out of bounds - use transparent black
                                rgba_block[y][x][0] = 0;
                                rgba_block[y][x][1] = 0;
                                rgba_block[y][x][2] = 0;
                                rgba_block[y][x][3] = 0;
                            }
                        }
                    }

                    // Flatten to 4x4 contiguous for encoder
                    uint8_t flat_block[16 * 4];
                    for (uint32_t y = 0; y < 4; ++y) {
                        for (uint32_t x = 0; x < 4; ++x) {
                            flat_block[(y * 4 + x) * 4 + 0] = rgba_block[y][x][0];
                            flat_block[(y * 4 + x) * 4 + 1] = rgba_block[y][x][1];
                            flat_block[(y * 4 + x) * 4 + 2] = rgba_block[y][x][2];
                            flat_block[(y * 4 + x) * 4 + 3] = rgba_block[y][x][3];
                        }
                    }

                    krdtl::nvn::bc7::encode_mode6(flat_block, 4, 4, 16, block);
                    memcpy(&bc7_buffer[bc7_idx * 16], block.data, 16);
                }
            }

            // Upload BC7 data to texture mip level
            // We need to use a staging buffer and copy command
            // For now, use the mapped pointer approach (requires persistent mapping)
            // This is a simplified version - in production we'd use staging buffers

            // Map the texture memory (requires persistent mapping or staging)
            // Since we created with VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE, we need a staging buffer
            // Let's use vmaCreateBuffer for staging

            VkBufferCreateInfo staging_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            staging_info.size = bc7_buffer.size();
            staging_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            staging_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

            VmaAllocationCreateInfo vma_staging_info{};
            vma_staging_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            vma_staging_info.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;

            VkBuffer staging_buffer;
            VmaAllocation staging_allocation;
            VmaAllocationInfo staging_alloc_info;
            VkResult result = vmaCreateBuffer(vma_allocator_, &staging_info, &vma_staging_info,
                                               &staging_buffer, &staging_allocation, &staging_alloc_info);
            if (result != VK_SUCCESS) {
                last_error_ = "Failed to create staging buffer";
                return 0;
            }

            // Copy BC7 data to staging buffer
            memcpy(staging_alloc_info.pMappedData, bc7_buffer.data(), bc7_buffer.size());

            // Submit copy command
            VkCommandPool cmd_pool = create_command_pool(0, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT);
            if (cmd_pool == VK_NULL_HANDLE) {
                vmaDestroyBuffer(vma_allocator_, staging_buffer, staging_allocation);
                return 0;
            }

            VkCommandBufferAllocateInfo alloc_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            alloc_info.commandPool = cmd_pool;
            alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            alloc_info.commandBufferCount = 1;

            VkCommandBuffer cmd_buffer;
            result = vkAllocateCommandBuffers(device_, &alloc_info, &cmd_buffer);
            if (result != VK_SUCCESS) {
                vkDestroyCommandPool(device_, cmd_pool, nullptr);
                vmaDestroyBuffer(vma_allocator_, staging_buffer, staging_allocation);
                return 0;
            }

            VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cmd_buffer, &begin_info);

            // Transition image layout for transfer
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = texture->image;
            barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            barrier.subresourceRange.baseMipLevel = mip;
            barrier.subresourceRange.levelCount = 1;
            barrier.subresourceRange.baseArrayLayer = 0;
            barrier.subresourceRange.layerCount = info.array_layers;
            barrier.srcAccessMask = 0;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

            vkCmdPipelineBarrier(cmd_buffer,
                                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT,
                                0, 0, nullptr, 0, nullptr, 1, &barrier);

            // Copy buffer to image
            VkBufferImageCopy region{};
            region.bufferOffset = 0;
            region.bufferRowLength = 0;
            region.bufferImageHeight = 0;
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.mipLevel = mip;
            region.imageSubresource.baseArrayLayer = 0;
            region.imageSubresource.layerCount = info.array_layers;
            region.imageExtent.width = mip_width;
            region.imageExtent.height = mip_height;
            region.imageExtent.depth = 1;

            vkCmdCopyBufferToImage(cmd_buffer, staging_buffer, texture->image,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

            // Transition to shader read layout
            barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

            vkCmdPipelineBarrier(cmd_buffer,
                                VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                0, 0, nullptr, 0, nullptr, 1, &barrier);

            vkEndCommandBuffer(cmd_buffer);

            // Submit and wait
            VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit_info.commandBufferCount = 1;
            submit_info.pCommandBuffers = &cmd_buffer;

            VkFence fence;
            VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            vkCreateFence(device_, &fence_info, nullptr, &fence);

            result = vkQueueSubmit(graphics_queue_, 1, &submit_info, fence);
            if (result == VK_SUCCESS) {
                vkWaitForFences(device_, 1, &fence, VK_TRUE, UINT64_MAX);
            }

            vkDestroyFence(device_, fence, nullptr);
            vkFreeCommandBuffers(device_, cmd_pool, 1, &cmd_buffer);
            vkDestroyCommandPool(device_, cmd_pool, nullptr);
            vmaDestroyBuffer(vma_allocator_, staging_buffer, staging_allocation);
        }
    } else {
        // Non-ASTC format - direct upload (simplified)
        // Would need similar staging buffer logic
        last_error_ = "Non-ASTC format upload not fully implemented";
        return 0;
    }

    return handle;
}

void ResourceManager::destroy_texture(uint64_t handle) {
    auto it = textures_.find(handle);
    if (it == textures_.end()) return;

    TextureResource& resource = it->second;
    for (auto view : resource.mip_views) {
        if (view != VK_NULL_HANDLE) vkDestroyImageView(device_, view, nullptr);
    }
    for (auto view : resource.array_views) {
        if (view != VK_NULL_HANDLE) vkDestroyImageView(device_, view, nullptr);
    }
    if (resource.default_view != VK_NULL_HANDLE) {
        vkDestroyImageView(device_, resource.default_view, nullptr);
    }
    if (resource.image != VK_NULL_HANDLE) {
        // Use VMA to destroy image and free memory
        if (resource.vma_allocation != VK_NULL_HANDLE) {
            vmaDestroyImage(vma_allocator_, resource.image, resource.vma_allocation);
        } else if (resource.image != VK_NULL_HANDLE) {
            // Fallback for non-VMA images
            vkDestroyImage(device_, resource.image, nullptr);
            if (resource.memory != VK_NULL_HANDLE) {
                vkFreeMemory(device_, resource.memory, nullptr);
            }
        }
    }
    textures_.erase(it);
}

std::optional<TextureResource*> ResourceManager::get_texture(uint64_t handle) {
    auto it = textures_.find(handle);
    if (it == textures_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const TextureResource*> ResourceManager::get_texture(uint64_t handle) const {
    auto it = textures_.find(handle);
    if (it == textures_.end()) return std::nullopt;
    return &it->second;
}

// ============================================================================
// Sampler Management
// ============================================================================

uint64_t ResourceManager::create_sampler(const SamplerDesc& desc) {
    uint64_t handle = allocate_handle();
    SamplerResource resource;
    resource.desc = desc;

    if (!create_sampler_internal(resource)) {
        last_error_ = "Failed to create sampler";
        return 0;
    }

    samplers_[handle] = std::move(resource);
    return handle;
}

bool ResourceManager::create_sampler_internal(SamplerResource& resource) {
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};

    // Convert filters
    auto convert_filter = [](SamplerDesc::Filter f) -> VkFilter {
        return (f == SamplerDesc::Filter::Nearest) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    };

    sampler_info.magFilter = convert_filter(resource.desc.mag_filter);
    sampler_info.minFilter = convert_filter(resource.desc.min_filter);
    sampler_info.mipmapMode = (resource.desc.mip_filter == SamplerDesc::Filter::Nearest) ?
        VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;

    // Convert address modes
    auto convert_address = [](SamplerDesc::AddressMode m) -> VkSamplerAddressMode {
        switch (m) {
            case SamplerDesc::AddressMode::Repeat: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
            case SamplerDesc::AddressMode::MirrorRepeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            case SamplerDesc::AddressMode::ClampToEdge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            case SamplerDesc::AddressMode::ClampToBorder: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
            case SamplerDesc::AddressMode::MirrorClampToEdge: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
        }
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };

    sampler_info.addressModeU = convert_address(resource.desc.address_u);
    sampler_info.addressModeV = convert_address(resource.desc.address_v);
    sampler_info.addressModeW = convert_address(resource.desc.address_w);

    sampler_info.mipLodBias = resource.desc.mip_lod_bias;
    sampler_info.anisotropyEnable = resource.desc.anisotropy_enable ? VK_TRUE : VK_FALSE;
    sampler_info.maxAnisotropy = resource.desc.max_anisotropy;
    sampler_info.compareEnable = resource.desc.compare_enable ? VK_TRUE : VK_FALSE;

    auto convert_compare = [](SamplerDesc::CompareOp op) -> VkCompareOp {
        switch (op) {
            case SamplerDesc::CompareOp::Never: return VK_COMPARE_OP_NEVER;
            case SamplerDesc::CompareOp::Less: return VK_COMPARE_OP_LESS;
            case SamplerDesc::CompareOp::Equal: return VK_COMPARE_OP_EQUAL;
            case SamplerDesc::CompareOp::LessOrEqual: return VK_COMPARE_OP_LESS_OR_EQUAL;
            case SamplerDesc::CompareOp::Greater: return VK_COMPARE_OP_GREATER;
            case SamplerDesc::CompareOp::NotEqual: return VK_COMPARE_OP_NOT_EQUAL;
            case SamplerDesc::CompareOp::GreaterOrEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
            case SamplerDesc::CompareOp::Always: return VK_COMPARE_OP_ALWAYS;
        }
        return VK_COMPARE_OP_NEVER;
    };
    sampler_info.compareOp = convert_compare(resource.desc.compare_op);

    sampler_info.minLod = resource.desc.min_lod;
    sampler_info.maxLod = resource.desc.max_lod;

    // Border color
    if (resource.desc.border_color[0] != 0 || resource.desc.border_color[1] != 0 ||
        resource.desc.border_color[2] != 0 || resource.desc.border_color[3] != 0) {
        sampler_info.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
    } else {
        sampler_info.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    }

    VkResult result = vkCreateSampler(device_, &sampler_info, nullptr, &resource.sampler);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateSampler failed: " + std::to_string(result);
        return false;
    }

    return true;
}

void ResourceManager::destroy_sampler(uint64_t handle) {
    auto it = samplers_.find(handle);
    if (it == samplers_.end()) return;

    if (it->second.sampler != VK_NULL_HANDLE) {
        vkDestroySampler(device_, it->second.sampler, nullptr);
    }
    samplers_.erase(it);
}

std::optional<SamplerResource*> ResourceManager::get_sampler(uint64_t handle) {
    auto it = samplers_.find(handle);
    if (it == samplers_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const SamplerResource*> ResourceManager::get_sampler(uint64_t handle) const {
    auto it = samplers_.find(handle);
    if (it == samplers_.end()) return std::nullopt;
    return &it->second;
}

// ============================================================================
// Shader Module Management
// ============================================================================

uint64_t ResourceManager::create_shader_module(const std::vector<uint32_t>& spirv_binary,
                                              const krdtl::shader::ShaderReflection& reflection) {
    uint64_t handle = allocate_handle();

    ShaderModuleResource resource;
    resource.spirv_binary = spirv_binary;
    resource.reflection = reflection;

    VkShaderModuleCreateInfo sm_ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    sm_ci.codeSize = spirv_binary.size() * sizeof(uint32_t);
    sm_ci.pCode = spirv_binary.data();

    VkResult result = vkCreateShaderModule(device_, &sm_ci, nullptr, &resource.module);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateShaderModule failed: " + std::to_string(result);
        return 0;
    }

    shader_modules_[handle] = std::move(resource);
    return handle;
}

void ResourceManager::destroy_shader_module(uint64_t handle) {
    auto it = shader_modules_.find(handle);
    if (it == shader_modules_.end()) return;

    if (it->second.module != VK_NULL_HANDLE) {
        vkDestroyShaderModule(device_, it->second.module, nullptr);
    }
    shader_modules_.erase(it);
}

std::optional<ShaderModuleResource*> ResourceManager::get_shader_module(uint64_t handle) {
    auto it = shader_modules_.find(handle);
    if (it == shader_modules_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const ShaderModuleResource*> ResourceManager::get_shader_module(uint64_t handle) const {
    auto it = shader_modules_.find(handle);
    if (it == shader_modules_.end()) return std::nullopt;
    return &it->second;
}

// ============================================================================
// Pipeline Management
// ============================================================================

// Helper: Convert shader resource type to Vulkan descriptor type
static VkDescriptorType resource_type_to_vk_descriptor_type(
    const krdtl::shader::ShaderResource::Type type) {
    switch (type) {
        case krdtl::shader::ShaderResource::Type::UniformBuffer:
            return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        case krdtl::shader::ShaderResource::Type::StorageBuffer:
            return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        case krdtl::shader::ShaderResource::Type::SampledImage:
            return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        case krdtl::shader::ShaderResource::Type::StorageImage:
            return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        case krdtl::shader::ShaderResource::Type::Sampler:
            return VK_DESCRIPTOR_TYPE_SAMPLER;
        case krdtl::shader::ShaderResource::Type::PushConstant:
            return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; // Not used for descriptor sets
        case krdtl::shader::ShaderResource::Type::InputAttachment:
            return VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        default:
            return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    }
}

// Helper: Convert shader stage to Vulkan shader stage flag bits
static VkShaderStageFlagBits shader_stage_to_vk_stage(
    const krdtl::shader::NvnShaderStage stage) {
    switch (stage) {
        case krdtl::shader::NvnShaderStage::Vertex:
            return VK_SHADER_STAGE_VERTEX_BIT;
        case krdtl::shader::NvnShaderStage::TessControl:
            return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
        case krdtl::shader::NvnShaderStage::TessEval:
            return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
        case krdtl::shader::NvnShaderStage::Geometry:
            return VK_SHADER_STAGE_GEOMETRY_BIT;
        case krdtl::shader::NvnShaderStage::Fragment:
            return VK_SHADER_STAGE_FRAGMENT_BIT;
        case krdtl::shader::NvnShaderStage::Compute:
            return VK_SHADER_STAGE_COMPUTE_BIT;
        default:
            return VK_SHADER_STAGE_ALL;
    }
}

VkDescriptorSetLayout ResourceManager::create_descriptor_set_layout(
    const krdtl::shader::ShaderReflection& reflection,
    uint32_t set) {

    std::vector<VkDescriptorSetLayoutBinding> bindings;

    for (const auto& resource : reflection.resources) {
        if (resource.set != set) continue;

        VkDescriptorSetLayoutBinding binding{};
        binding.binding = resource.binding;
        binding.descriptorType = resource_type_to_vk_descriptor_type(resource.type);
        binding.descriptorCount = resource.array_size > 0 ? resource.array_size : 1;
        binding.stageFlags = shader_stage_to_vk_stage(reflection.stage);

        // For combined image samplers, the stage is fragment for graphics
        if (resource.type == krdtl::shader::ShaderResource::Type::SampledImage ||
            resource.type == krdtl::shader::ShaderResource::Type::StorageImage) {
            binding.stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
        }

        bindings.push_back(binding);
    }

    // Add push constant "binding" if present (handled separately in pipeline layout)
    // Push constants don't go in descriptor set layouts

    VkDescriptorSetLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout_info.bindingCount = static_cast<uint32_t>(bindings.size());
    layout_info.pBindings = bindings.data();

    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkResult result = vkCreateDescriptorSetLayout(device_, &layout_info, nullptr, &layout);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateDescriptorSetLayout failed: " + std::to_string(result);
        return VK_NULL_HANDLE;
    }

    return layout;
}

std::vector<VkDescriptorSetLayout> ResourceManager::create_descriptor_set_layouts(
    const std::vector<krdtl::shader::ShaderReflection>& reflections) {

    // Collect all unique set indices
    std::set<uint32_t> set_indices;
    for (const auto& refl : reflections) {
        for (const auto& resource : refl.resources) {
            set_indices.insert(resource.set);
        }
    }

    std::vector<VkDescriptorSetLayout> layouts;
    layouts.reserve(set_indices.size());

    for (uint32_t set : set_indices) {
        // Merge resources from all stages for this set
        std::vector<VkDescriptorSetLayoutBinding> bindings;

        for (const auto& refl : reflections) {
            for (const auto& resource : refl.resources) {
                if (resource.set != set) continue;

                VkDescriptorSetLayoutBinding binding{};
                binding.binding = resource.binding;
                binding.descriptorType = resource_type_to_vk_descriptor_type(resource.type);
                binding.descriptorCount = resource.array_size > 0 ? resource.array_size : 1;
                binding.stageFlags = shader_stage_to_vk_stage(refl.stage);

                if (resource.type == krdtl::shader::ShaderResource::Type::SampledImage ||
                    resource.type == krdtl::shader::ShaderResource::Type::StorageImage) {
                    binding.stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
                }

                // Check if binding already exists
                auto it = std::find_if(bindings.begin(), bindings.end(),
                    [&](const VkDescriptorSetLayoutBinding& b) { return b.binding == binding.binding; });

                if (it == bindings.end()) {
                    bindings.push_back(binding);
                } else {
                    // Merge stage flags
                    it->stageFlags |= binding.stageFlags;
                }
            }
        }

        if (bindings.empty()) continue;

        VkDescriptorSetLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        layout_info.bindingCount = static_cast<uint32_t>(bindings.size());
        layout_info.pBindings = bindings.data();

        VkDescriptorSetLayout layout = VK_NULL_HANDLE;
        VkResult result = vkCreateDescriptorSetLayout(device_, &layout_info, nullptr, &layout);
        if (result != VK_SUCCESS) {
            last_error_ = "vkCreateDescriptorSetLayout failed: " + std::to_string(result);
            // Clean up already created layouts
            for (auto l : layouts) {
                vkDestroyDescriptorSetLayout(device_, l, nullptr);
            }
            return {};
        }

        layouts.push_back(layout);
    }

    return layouts;
}

VkPipelineLayout ResourceManager::create_pipeline_layout(
    const std::vector<VkDescriptorSetLayout>& set_layouts,
    const std::vector<PipelineDesc::PushConstantRange>& push_constant_ranges) {

    std::vector<VkPushConstantRange> vk_push_constants;
    vk_push_constants.reserve(push_constant_ranges.size());

    for (const auto& pc : push_constant_ranges) {
        VkPushConstantRange range{};
        range.stageFlags = pc.stage_flags;
        range.offset = pc.offset;
        range.size = pc.size;
        vk_push_constants.push_back(range);
    }

    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = static_cast<uint32_t>(set_layouts.size());
    layout_info.pSetLayouts = set_layouts.data();
    layout_info.pushConstantRangeCount = static_cast<uint32_t>(vk_push_constants.size());
    layout_info.pPushConstantRanges = vk_push_constants.data();

    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkResult result = vkCreatePipelineLayout(device_, &layout_info, nullptr, &layout);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreatePipelineLayout failed: " + std::to_string(result);
        return VK_NULL_HANDLE;
    }

    return layout;
}

uint64_t ResourceManager::create_graphics_pipeline(const PipelineDesc& desc) {
    // Create descriptor set layouts from shader reflections
    auto set_layouts = create_descriptor_set_layouts(desc.shader_reflections);
    if (set_layouts.empty() && !desc.shader_reflections.empty()) {
        // Might have failed
        if (last_error_.empty()) {
            last_error_ = "Failed to create descriptor set layouts";
        }
        return 0;
    }

    // Create pipeline layout with push constants
    VkPipelineLayout pipeline_layout = create_pipeline_layout(set_layouts, desc.push_constant_ranges);
    if (pipeline_layout == VK_NULL_HANDLE) {
        // Clean up descriptor set layouts
        for (auto layout : set_layouts) {
            if (layout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        }
        return 0;
    }

    // Create shader stages
    std::vector<VkPipelineShaderStageCreateInfo> shader_stages;
    shader_stages.reserve(desc.shader_handles.size());

    for (size_t i = 0; i < desc.shader_handles.size() && i < desc.shader_reflections.size(); ++i) {
        auto shader_opt = get_shader_module(desc.shader_handles[i]);
        if (!shader_opt || !*shader_opt) continue;

        VkPipelineShaderStageCreateInfo stage_info{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage_info.module = (*shader_opt)->module;
        stage_info.pName = "main";
        stage_info.stage = shader_stage_to_vk_stage(desc.shader_reflections[i].stage);

        shader_stages.push_back(stage_info);
    }

    if (shader_stages.empty()) {
        last_error_ = "No valid shader stages for pipeline";
        vkDestroyPipelineLayout(device_, pipeline_layout, nullptr);
        for (auto layout : set_layouts) vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        return 0;
    }

    // Vertex input state
    std::vector<VkVertexInputBindingDescription> binding_descs;
    std::vector<VkVertexInputAttributeDescription> attribute_descs;

    for (const auto& binding : desc.vertex_bindings) {
        VkVertexInputBindingDescription vk_binding{};
        vk_binding.binding = binding.binding;
        vk_binding.stride = binding.stride;
        vk_binding.inputRate = binding.input_rate;
        binding_descs.push_back(vk_binding);
    }

    for (const auto& attr : desc.vertex_attributes) {
        VkVertexInputAttributeDescription vk_attr{};
        vk_attr.location = attr.location;
        vk_attr.binding = attr.binding;
        vk_attr.format = attr.format;
        vk_attr.offset = attr.offset;
        attribute_descs.push_back(vk_attr);
    }

    VkPipelineVertexInputStateCreateInfo vertex_input_info{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertex_input_info.vertexBindingDescriptionCount = static_cast<uint32_t>(binding_descs.size());
    vertex_input_info.pVertexBindingDescriptions = binding_descs.data();
    vertex_input_info.vertexAttributeDescriptionCount = static_cast<uint32_t>(attribute_descs.size());
    vertex_input_info.pVertexAttributeDescriptions = attribute_descs.data();

    // Input assembly
    VkPipelineInputAssemblyStateCreateInfo input_assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    input_assembly.topology = desc.topology;
    input_assembly.primitiveRestartEnable = desc.primitive_restart_enable ? VK_TRUE : VK_FALSE;

    // Viewport state (dynamic)
    VkPipelineViewportStateCreateInfo viewport_state{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport_state.viewportCount = desc.viewport_count;
    viewport_state.scissorCount = desc.scissor_count;

    // Rasterization
    VkPipelineRasterizationStateCreateInfo rasterizer{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = desc.polygon_mode;
    rasterizer.cullMode = desc.cull_mode;
    rasterizer.frontFace = desc.front_face;
    rasterizer.depthBiasEnable = VK_FALSE;
    rasterizer.lineWidth = desc.line_width;

    // Multisample
    VkPipelineMultisampleStateCreateInfo multisampling{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisampling.sampleShadingEnable = desc.sample_shading_enable ? VK_TRUE : VK_FALSE;
    multisampling.rasterizationSamples = desc.rasterization_samples;

    // Depth/Stencil
    VkPipelineDepthStencilStateCreateInfo depth_stencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth_stencil.depthTestEnable = desc.depth_test_enable ? VK_TRUE : VK_FALSE;
    depth_stencil.depthWriteEnable = desc.depth_write_enable ? VK_TRUE : VK_FALSE;
    depth_stencil.depthCompareOp = desc.depth_compare_op;
    depth_stencil.depthBoundsTestEnable = desc.depth_bounds_test_enable ? VK_TRUE : VK_FALSE;
    depth_stencil.stencilTestEnable = desc.stencil_test_enable ? VK_TRUE : VK_FALSE;

    // Color blend
    std::vector<VkPipelineColorBlendAttachmentState> color_blend_attachments;
    color_blend_attachments.reserve(desc.color_blend_attachments.size());

    for (const auto& cb : desc.color_blend_attachments) {
        VkPipelineColorBlendAttachmentState attachment{};
        attachment.blendEnable = cb.blend_enable ? VK_TRUE : VK_FALSE;
        attachment.srcColorBlendFactor = cb.src_color_blend_factor;
        attachment.dstColorBlendFactor = cb.dst_color_blend_factor;
        attachment.colorBlendOp = cb.color_blend_op;
        attachment.srcAlphaBlendFactor = cb.src_alpha_blend_factor;
        attachment.dstAlphaBlendFactor = cb.dst_alpha_blend_factor;
        attachment.alphaBlendOp = cb.alpha_blend_op;
        attachment.colorWriteMask = cb.color_write_mask;
        color_blend_attachments.push_back(attachment);
    }

    VkPipelineColorBlendStateCreateInfo color_blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    color_blend.logicOpEnable = VK_FALSE;
    color_blend.attachmentCount = static_cast<uint32_t>(color_blend_attachments.size());
    color_blend.pAttachments = color_blend_attachments.data();

    // Dynamic state
    VkPipelineDynamicStateCreateInfo dynamic_state{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic_state.dynamicStateCount = static_cast<uint32_t>(desc.dynamic_states.size());
    dynamic_state.pDynamicStates = desc.dynamic_states.data();

    // Create graphics pipeline
    VkGraphicsPipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline_info.stageCount = static_cast<uint32_t>(shader_stages.size());
    pipeline_info.pStages = shader_stages.data();
    pipeline_info.pVertexInputState = &vertex_input_info;
    pipeline_info.pInputAssemblyState = &input_assembly;
    pipeline_info.pViewportState = &viewport_state;
    pipeline_info.pRasterizationState = &rasterizer;
    pipeline_info.pMultisampleState = &multisampling;
    pipeline_info.pDepthStencilState = &depth_stencil;
    pipeline_info.pColorBlendState = &color_blend;
    pipeline_info.pDynamicState = &dynamic_state;
    pipeline_info.layout = pipeline_layout;
    pipeline_info.renderPass = VK_NULL_HANDLE; // Will be set at draw time
    pipeline_info.subpass = 0;
    pipeline_info.basePipelineHandle = VK_NULL_HANDLE;
    pipeline_info.basePipelineIndex = -1;

    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult result = vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &pipeline_info, nullptr, &pipeline);

    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateGraphicsPipelines failed: " + std::to_string(result);
        vkDestroyPipelineLayout(device_, pipeline_layout, nullptr);
        for (auto layout : set_layouts) vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        return 0;
    }

    // Store pipeline and clean up descriptor set layouts
    uint64_t handle = allocate_handle();
    PipelineResource resource;
    resource.pipeline = pipeline;
    resource.layout = pipeline_layout;
    resource.descriptor_set_layouts = std::move(set_layouts);
    pipelines_[handle] = std::move(resource);

    return handle;
}

uint64_t ResourceManager::create_compute_pipeline(const ComputePipelineDesc& desc) {
    // Create descriptor set layouts from shader reflection
    std::vector<krdtl::shader::ShaderReflection> reflections = { desc.shader_reflection };
    auto set_layouts = create_descriptor_set_layouts(reflections);

    // Create pipeline layout with push constants
    VkPipelineLayout pipeline_layout = create_pipeline_layout(set_layouts, desc.push_constant_ranges);
    if (pipeline_layout == VK_NULL_HANDLE) {
        for (auto layout : set_layouts) vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        return 0;
    }

    // Get shader module
    auto shader_opt = get_shader_module(desc.shader_handle);
    if (!shader_opt || !*shader_opt) {
        last_error_ = "Shader module not found for compute pipeline";
        vkDestroyPipelineLayout(device_, pipeline_layout, nullptr);
        for (auto layout : set_layouts) vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        return 0;
    }

    // Create shader stage
    VkPipelineShaderStageCreateInfo stage_info{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage_info.module = (*shader_opt)->module;
    stage_info.pName = "main";
    stage_info.stage = VK_SHADER_STAGE_COMPUTE_BIT;

    // Create compute pipeline
    VkComputePipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline_info.stage = stage_info;
    pipeline_info.layout = pipeline_layout;

    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult result = vkCreateComputePipelines(device_, pipeline_cache_, 1, &pipeline_info, nullptr, &pipeline);

    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateComputePipelines failed: " + std::to_string(result);
        vkDestroyPipelineLayout(device_, pipeline_layout, nullptr);
        for (auto layout : set_layouts) vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        return 0;
    }

    // Store pipeline
    uint64_t handle = allocate_handle();
    PipelineResource resource;
    resource.pipeline = pipeline;
    resource.layout = pipeline_layout;
    resource.descriptor_set_layouts = std::move(set_layouts);
    pipelines_[handle] = std::move(resource);

    return handle;
}

void ResourceManager::destroy_pipeline(uint64_t handle) {
    auto it = pipelines_.find(handle);
    if (it == pipelines_.end()) return;

    PipelineResource& resource = it->second;
    if (resource.pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, resource.pipeline, nullptr);
    }
    if (resource.layout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, resource.layout, nullptr);
    }
    for (auto layout : resource.descriptor_set_layouts) {
        if (layout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        }
    }
    pipelines_.erase(it);
}

std::optional<PipelineResource*> ResourceManager::get_pipeline(uint64_t handle) {
    auto it = pipelines_.find(handle);
    if (it == pipelines_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const PipelineResource*> ResourceManager::get_pipeline(uint64_t handle) const {
    auto it = pipelines_.find(handle);
    if (it == pipelines_.end()) return std::nullopt;
    return &it->second;
}

// ============================================================================
// Descriptor Set Management (stub - to be implemented)
// ============================================================================

uint64_t ResourceManager::create_descriptor_pool(const std::vector<VkDescriptorPoolSize>& pool_sizes, uint32_t max_sets) {
    uint64_t handle = allocate_handle();
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
    pool_info.pPoolSizes = pool_sizes.data();
    pool_info.maxSets = max_sets;

    VkDescriptorPool pool;
    VkResult result = vkCreateDescriptorPool(device_, &pool_info, nullptr, &pool);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateDescriptorPool failed: " + std::to_string(result);
        return 0;
    }

    descriptor_pools_[handle] = pool;
    return handle;
}

// Compute layout hash for pooling
static uint64_t compute_layout_hash(const std::vector<VkDescriptorSetLayout>& layouts) {
    uint64_t hash = 0;
    for (VkDescriptorSetLayout layout : layouts) {
        hash = hash * 31 + reinterpret_cast<uint64_t>(layout);
    }
    return hash;
}

uint64_t ResourceManager::allocate_descriptor_set(uint64_t pool_handle, const std::vector<VkDescriptorSetLayout>& layouts) {
    auto pool_it = descriptor_pools_.find(pool_handle);
    if (pool_it == descriptor_pools_.end()) return 0;

    uint64_t layout_hash = compute_layout_hash(layouts);

    // Try to find a free descriptor set with matching layout in the pool
    for (auto& [handle, resource] : descriptor_sets_) {
        if (resource.pool == pool_it->second && resource.layout_hash == layout_hash && !resource.in_use) {
            resource.in_use = true;
            return handle;
        }
    }

    // No free set available, allocate new one
    auto pool_it2 = descriptor_pools_.find(pool_handle);
    if (pool_it2 == descriptor_pools_.end()) return 0;

    uint64_t handle = allocate_handle();
    DescriptorSetResource resource;

    VkDescriptorSetAllocateInfo alloc_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    alloc_info.descriptorPool = pool_it2->second;
    alloc_info.descriptorSetCount = static_cast<uint32_t>(layouts.size());
    alloc_info.pSetLayouts = layouts.data();

    std::vector<VkDescriptorSet> sets(layouts.size());
    VkResult result = vkAllocateDescriptorSets(device_, &alloc_info, sets.data());
    if (result != VK_SUCCESS) {
        last_error_ = "vkAllocateDescriptorSets failed: " + std::to_string(result);
        return 0;
    }

    resource.set = sets[0];
    resource.pool = pool_it2->second;
    resource.layout_hash = compute_layout_hash(layouts);
    resource.in_use = true;
    descriptor_sets_[handle] = std::move(resource);
    return handle;
}

void ResourceManager::free_descriptor_set(uint64_t pool_handle, uint64_t set_handle) {
    auto set_it = descriptor_sets_.find(set_handle);
    if (set_it == descriptor_sets_.end()) return;

    auto pool_it = descriptor_pools_.find(pool_handle);
    if (pool_it == descriptor_pools_.end()) return;

    // Instead of freeing, return to pool for reuse
    auto& resource = set_it->second;
    if (resource.pool == pool_it->second) {
        resource.in_use = false;
        return;
    }

    // If pool doesn't match, actually free it
    vkFreeDescriptorSets(device_, pool_it->second, 1, &set_it->second.set);
    descriptor_sets_.erase(set_it);
}

std::optional<DescriptorSetResource*> ResourceManager::get_descriptor_set(uint64_t handle) {
    auto it = descriptor_sets_.find(handle);
    if (it == descriptor_sets_.end()) return std::nullopt;
    return &it->second;
}

// Return a descriptor set to the pool for reuse
void ResourceManager::return_descriptor_set(uint64_t set_handle) {
    auto it = descriptor_sets_.find(set_handle);
    if (it == descriptor_sets_.end()) return;
    it->second.in_use = false;
}

void ResourceManager::update_descriptor_sets(uint64_t set_handle,
                                             const std::vector<VkWriteDescriptorSet>& writes,
                                             const std::vector<VkCopyDescriptorSet>& copies) {
    auto it = descriptor_sets_.find(set_handle);
    if (it == descriptor_sets_.end()) return;

    // Patch descriptor set in writes
    std::vector<VkWriteDescriptorSet> patched_writes = writes;
    for (auto& write : patched_writes) {
        write.dstSet = it->second.set;
    }

    vkUpdateDescriptorSets(device_,
                           static_cast<uint32_t>(patched_writes.size()),
                           patched_writes.data(),
                           static_cast<uint32_t>(copies.size()),
                           copies.data());
}

// ============================================================================
// Command Pool/Buffer Management
// ============================================================================

VkCommandPool ResourceManager::create_command_pool(uint32_t queue_family, VkCommandPoolCreateFlags flags) {
    uint64_t handle = allocate_handle();

    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.queueFamilyIndex = queue_family;
    pool_info.flags = flags;

    VkCommandPool pool;
    VkResult result = vkCreateCommandPool(device_, &pool_info, nullptr, &pool);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateCommandPool failed: " + std::to_string(result);
        return VK_NULL_HANDLE;
    }

    command_pools_[handle] = pool;
    return pool;
}

std::vector<VkCommandBuffer> ResourceManager::allocate_command_buffers(VkCommandPool pool, uint32_t count, VkCommandBufferLevel level) {
    VkCommandBufferAllocateInfo alloc_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc_info.commandPool = pool;
    alloc_info.level = level;
    alloc_info.commandBufferCount = count;

    std::vector<VkCommandBuffer> buffers(count);
    VkResult result = vkAllocateCommandBuffers(device_, &alloc_info, buffers.data());
    if (result != VK_SUCCESS) {
        last_error_ = "vkAllocateCommandBuffers failed: " + std::to_string(result);
        return {};
    }
    return buffers;
}

void ResourceManager::free_command_buffers(VkCommandPool pool, const std::vector<VkCommandBuffer>& buffers) {
    if (!buffers.empty()) {
        vkFreeCommandBuffers(device_, pool, static_cast<uint32_t>(buffers.size()), buffers.data());
    }
}

void ResourceManager::reset_command_pool(VkCommandPool pool) {
    vkResetCommandPool(device_, pool, 0);
}

// ============================================================================
// Memory Utilities
// ============================================================================

uint32_t ResourceManager::find_memory_type(uint32_t type_filter, VkMemoryPropertyFlags properties) const {
    for (uint32_t i = 0; i < memory_properties_.memoryTypeCount; ++i) {
        if ((type_filter & (1 << i)) &&
            (memory_properties_.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

VkFormat ResourceManager::nvn_format_to_vk(TextureFormat format) const {
    // Simplified format mapping - would need complete mapping
    switch (format) {
        case TextureFormat::R8_UNORM: return VK_FORMAT_R8_UNORM;
        case TextureFormat::R8_SNORM: return VK_FORMAT_R8_SNORM;
        case TextureFormat::R8_UINT: return VK_FORMAT_R8_UINT;
        case TextureFormat::R8_SINT: return VK_FORMAT_R8_SINT;
        case TextureFormat::R16_UNORM: return VK_FORMAT_R16_UNORM;
        case TextureFormat::R16_SNORM: return VK_FORMAT_R16_SNORM;
        case TextureFormat::R16_UINT: return VK_FORMAT_R16_UINT;
        case TextureFormat::R16_SINT: return VK_FORMAT_R16_SINT;
        case TextureFormat::R16_SFLOAT: return VK_FORMAT_R16_SFLOAT;
        case TextureFormat::RG8_UNORM: return VK_FORMAT_R8G8_UNORM;
        case TextureFormat::RG8_SNORM: return VK_FORMAT_R8G8_SNORM;
        case TextureFormat::RG8_UINT: return VK_FORMAT_R8G8_UINT;
        case TextureFormat::RG8_SINT: return VK_FORMAT_R8G8_SINT;
        case TextureFormat::R32_UINT: return VK_FORMAT_R32_UINT;
        case TextureFormat::R32_SINT: return VK_FORMAT_R32_SINT;
        case TextureFormat::R32_SFLOAT: return VK_FORMAT_R32_SFLOAT;
        case TextureFormat::RG16_UNORM: return VK_FORMAT_R16G16_UNORM;
        case TextureFormat::RG16_SNORM: return VK_FORMAT_R16G16_SNORM;
        case TextureFormat::RG16_UINT: return VK_FORMAT_R16G16_UINT;
        case TextureFormat::RG16_SINT: return VK_FORMAT_R16G16_SINT;
        case TextureFormat::RG16_SFLOAT: return VK_FORMAT_R16G16_SFLOAT;
        case TextureFormat::RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::RGBA8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
        case TextureFormat::RGBA8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
        case TextureFormat::RGBA8_SINT: return VK_FORMAT_R8G8B8A8_SINT;
        case TextureFormat::RGBA8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
        case TextureFormat::BGRA8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
        case TextureFormat::BGRA8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
        case TextureFormat::RGB10A2_UNORM: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        case TextureFormat::RG11B10_UFLOAT: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
        case TextureFormat::RGB9E5_UFLOAT: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
        case TextureFormat::RG32_UINT: return VK_FORMAT_R32G32_UINT;
        case TextureFormat::RG32_SINT: return VK_FORMAT_R32G32_SINT;
        case TextureFormat::RG32_SFLOAT: return VK_FORMAT_R32G32_SFLOAT;
        case TextureFormat::RGBA16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
        case TextureFormat::RGBA16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
        case TextureFormat::RGBA16_UINT: return VK_FORMAT_R16G16B16A16_UINT;
        case TextureFormat::RGBA16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
        case TextureFormat::RGBA16_SFLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case TextureFormat::RGBA32_UINT: return VK_FORMAT_R32G32B32A32_UINT;
        case TextureFormat::RGBA32_SINT: return VK_FORMAT_R32G32B32A32_SINT;
        case TextureFormat::RGBA32_SFLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;
        case TextureFormat::D16_UNORM: return VK_FORMAT_D16_UNORM;
        case TextureFormat::D24_UNORM_S8_UINT: return VK_FORMAT_D24_UNORM_S8_UINT;
        case TextureFormat::D32_SFLOAT: return VK_FORMAT_D32_SFLOAT;
        case TextureFormat::D32_SFLOAT_S8_UINT: return VK_FORMAT_D32_SFLOAT_S8_UINT;
        case TextureFormat::BC1_RGB_UNORM: return VK_FORMAT_BC1_RGB_UNORM_BLOCK;
        case TextureFormat::BC1_RGB_SRGB: return VK_FORMAT_BC1_RGB_SRGB_BLOCK;
        case TextureFormat::BC1_RGBA_UNORM: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
        case TextureFormat::BC1_RGBA_SRGB: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
        case TextureFormat::BC2_UNORM: return VK_FORMAT_BC2_UNORM_BLOCK;
        case TextureFormat::BC2_SRGB: return VK_FORMAT_BC2_SRGB_BLOCK;
        case TextureFormat::BC3_UNORM: return VK_FORMAT_BC3_UNORM_BLOCK;
        case TextureFormat::BC3_SRGB: return VK_FORMAT_BC3_SRGB_BLOCK;
        case TextureFormat::BC4_UNORM: return VK_FORMAT_BC4_UNORM_BLOCK;
        case TextureFormat::BC4_SNORM: return VK_FORMAT_BC4_SNORM_BLOCK;
        case TextureFormat::BC5_UNORM: return VK_FORMAT_BC5_UNORM_BLOCK;
        case TextureFormat::BC5_SNORM: return VK_FORMAT_BC5_SNORM_BLOCK;
        case TextureFormat::BC6H_UFLOAT: return VK_FORMAT_BC6H_UFLOAT_BLOCK;
        case TextureFormat::BC6H_SFLOAT: return VK_FORMAT_BC6H_SFLOAT_BLOCK;
        case TextureFormat::BC7_UNORM: return VK_FORMAT_BC7_UNORM_BLOCK;
        case TextureFormat::BC7_SRGB: return VK_FORMAT_BC7_SRGB_BLOCK;
        // ASTC formats - decoded to BC7 at upload time via ASTC decoder
        case TextureFormat::ASTC_4x4_UNORM:
        case TextureFormat::ASTC_5x4_UNORM:
        case TextureFormat::ASTC_5x5_UNORM:
        case TextureFormat::ASTC_6x5_UNORM:
        case TextureFormat::ASTC_6x6_UNORM:
        case TextureFormat::ASTC_8x5_UNORM:
        case TextureFormat::ASTC_8x6_UNORM:
        case TextureFormat::ASTC_8x8_UNORM:
        case TextureFormat::ASTC_10x5_UNORM:
        case TextureFormat::ASTC_10x6_UNORM:
        case TextureFormat::ASTC_10x8_UNORM:
        case TextureFormat::ASTC_10x10_UNORM:
        case TextureFormat::ASTC_12x10_UNORM:
        case TextureFormat::ASTC_12x12_UNORM:
            return VK_FORMAT_BC7_UNORM_BLOCK;
        case TextureFormat::ASTC_4x4_SRGB:
        case TextureFormat::ASTC_5x4_SRGB:
        case TextureFormat::ASTC_5x5_SRGB:
        case TextureFormat::ASTC_6x5_SRGB:
        case TextureFormat::ASTC_6x6_SRGB:
        case TextureFormat::ASTC_8x5_SRGB:
        case TextureFormat::ASTC_8x6_SRGB:
        case TextureFormat::ASTC_8x8_SRGB:
        case TextureFormat::ASTC_10x5_SRGB:
        case TextureFormat::ASTC_10x6_SRGB:
        case TextureFormat::ASTC_10x8_SRGB:
        case TextureFormat::ASTC_10x10_SRGB:
        case TextureFormat::ASTC_12x10_SRGB:
        case TextureFormat::ASTC_12x12_SRGB:
            return VK_FORMAT_BC7_SRGB_BLOCK;
        default: return VK_FORMAT_UNDEFINED;
    }
}

VkImageAspectFlags ResourceManager::get_format_aspect(VkFormat format) const {
    // Determine aspect from format
    switch (format) {
        case VK_FORMAT_D16_UNORM:
        case VK_FORMAT_D24_UNORM_S8_UINT:
        case VK_FORMAT_D32_SFLOAT:
        case VK_FORMAT_D32_SFLOAT_S8_UINT:
            return VK_IMAGE_ASPECT_DEPTH_BIT;
        case VK_FORMAT_S8_UINT:
            return VK_IMAGE_ASPECT_STENCIL_BIT;
        default:
            return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

// ============================================================================
// Synchronization Implementation
// ============================================================================

// Fence Management
uint64_t ResourceManager::create_fence(bool signaled) {
    uint64_t handle = allocate_handle();
    FenceResource resource;

    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (signaled) {
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        resource.signaled = true;
    }

    VkResult result = vkCreateFence(device_, &fence_info, nullptr, &resource.fence);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateFence failed: " + std::to_string(result);
        return 0;
    }

    fences_[handle] = std::move(resource);
    return handle;
}

void ResourceManager::destroy_fence(uint64_t handle) {
    auto it = fences_.find(handle);
    if (it == fences_.end()) return;

    if (it->second.fence != VK_NULL_HANDLE) {
        vkDestroyFence(device_, it->second.fence, nullptr);
    }
    fences_.erase(it);
}

std::optional<FenceResource*> ResourceManager::get_fence(uint64_t handle) {
    auto it = fences_.find(handle);
    if (it == fences_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const FenceResource*> ResourceManager::get_fence(uint64_t handle) const {
    auto it = fences_.find(handle);
    if (it == fences_.end()) return std::nullopt;
    return &it->second;
}

VkResult ResourceManager::wait_fence(uint64_t handle, uint64_t timeout_ns) {
    auto opt = get_fence(handle);
    if (!opt || !*opt) return VK_ERROR_UNKNOWN;

    VkFence fence = (*opt)->fence;
    return vkWaitForFences(device_, 1, &fence, VK_TRUE, timeout_ns);
}

VkResult ResourceManager::reset_fence(uint64_t handle) {
    auto opt = get_fence(handle);
    if (!opt || !*opt) return VK_ERROR_UNKNOWN;

    VkFence fence = (*opt)->fence;
    VkResult result = vkResetFences(device_, 1, &fence);
    if (result == VK_SUCCESS) {
        (*opt)->signaled = false;
    }
    return result;
}

VkResult ResourceManager::wait_fences(const std::vector<uint64_t>& handles, bool wait_all, uint64_t timeout_ns) {
    if (handles.empty()) return VK_SUCCESS;

    std::vector<VkFence> fences;
    fences.reserve(handles.size());

    for (uint64_t handle : handles) {
        auto opt = get_fence(handle);
        if (!opt || !*opt) return VK_ERROR_UNKNOWN;
        fences.push_back((*opt)->fence);
    }

    return vkWaitForFences(device_, static_cast<uint32_t>(fences.size()), fences.data(),
                           wait_all ? VK_TRUE : VK_FALSE, timeout_ns);
}

// Semaphore Management
uint64_t ResourceManager::create_semaphore(bool is_timeline, uint64_t initial_value) {
    uint64_t handle = allocate_handle();
    SemaphoreResource resource;
    resource.is_timeline = is_timeline;
    resource.current_value = initial_value;

    if (is_timeline) {
        VkSemaphoreTypeCreateInfo type_info{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        type_info.initialValue = initial_value;

        VkSemaphoreCreateInfo sem_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        sem_info.pNext = &type_info;

        VkResult result = vkCreateSemaphore(device_, &sem_info, nullptr, &resource.semaphore);
        if (result != VK_SUCCESS) {
            last_error_ = "vkCreateSemaphore (timeline) failed: " + std::to_string(result);
            return 0;
        }
    } else {
        VkSemaphoreCreateInfo sem_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkResult result = vkCreateSemaphore(device_, &sem_info, nullptr, &resource.semaphore);
        if (result != VK_SUCCESS) {
            last_error_ = "vkCreateSemaphore (binary) failed: " + std::to_string(result);
            return 0;
        }
    }

    semaphores_[handle] = std::move(resource);
    return handle;
}

void ResourceManager::destroy_semaphore(uint64_t handle) {
    auto it = semaphores_.find(handle);
    if (it == semaphores_.end()) return;

    if (it->second.semaphore != VK_NULL_HANDLE) {
        vkDestroySemaphore(device_, it->second.semaphore, nullptr);
    }
    semaphores_.erase(it);
}

std::optional<SemaphoreResource*> ResourceManager::get_semaphore(uint64_t handle) {
    auto it = semaphores_.find(handle);
    if (it == semaphores_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const SemaphoreResource*> ResourceManager::get_semaphore(uint64_t handle) const {
    auto it = semaphores_.find(handle);
    if (it == semaphores_.end()) return std::nullopt;
    return &it->second;
}

VkResult ResourceManager::signal_semaphore(uint64_t handle, uint64_t value) {
    auto opt = get_semaphore(handle);
    if (!opt || !*opt) return VK_ERROR_UNKNOWN;

    SemaphoreResource* resource = *opt;
    if (!resource->is_timeline) {
        // Binary semaphore - just signal
        VkSemaphoreSignalInfo signal_info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        signal_info.semaphore = resource->semaphore;
        signal_info.value = 0;
        return vkSignalSemaphore(device_, &signal_info);
    }

    // Timeline semaphore - signal with value
    VkSemaphoreSignalInfo signal_info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
    signal_info.semaphore = resource->semaphore;
    signal_info.value = value;
    VkResult result = vkSignalSemaphore(device_, &signal_info);
    if (result == VK_SUCCESS) {
        resource->current_value = value;
    }
    return result;
}

VkResult ResourceManager::wait_semaphore(uint64_t handle, uint64_t value, uint64_t timeout_ns) {
    auto opt = get_semaphore(handle);
    if (!opt || !*opt) return VK_ERROR_UNKNOWN;

    SemaphoreResource* resource = *opt;
    if (!resource->is_timeline) {
        // Binary semaphore - wait with zero value
        VkSemaphoreWaitInfo wait_info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wait_info.semaphoreCount = 1;
        wait_info.pSemaphores = &resource->semaphore;
        wait_info.pValues = nullptr;
        return vkWaitSemaphores(device_, &wait_info, timeout_ns);
    }

    // Timeline semaphore
    VkSemaphoreWaitInfo wait_info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wait_info.semaphoreCount = 1;
    wait_info.pSemaphores = &resource->semaphore;
    wait_info.pValues = &value;
    VkResult result = vkWaitSemaphores(device_, &wait_info, timeout_ns);
    if (result == VK_SUCCESS) {
        resource->current_value = value;
    }
    return result;
}

// Timeline Semaphore Pool
uint64_t ResourceManager::create_timeline_semaphore_pool(uint32_t count) {
    uint64_t handle = allocate_handle();
    TimelineSemaphorePool pool;
    pool.semaphores.reserve(count);
    pool.values.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        VkSemaphoreTypeCreateInfo type_info{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        type_info.initialValue = 0;

        VkSemaphoreCreateInfo sem_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        sem_info.pNext = &type_info;

        VkSemaphore semaphore;
        VkResult result = vkCreateSemaphore(device_, &sem_info, nullptr, &semaphore);
        if (result != VK_SUCCESS) {
            // Clean up already created
            for (auto s : pool.semaphores) {
                vkDestroySemaphore(device_, s, nullptr);
            }
            last_error_ = "vkCreateSemaphore (timeline pool) failed: " + std::to_string(result);
            return 0;
        }
        pool.semaphores.push_back(semaphore);
        pool.values.push_back(0);
    }

    timeline_semaphore_pools_[handle] = std::move(pool);
    return handle;
}

void ResourceManager::destroy_timeline_semaphore_pool(uint64_t handle) {
    auto it = timeline_semaphore_pools_.find(handle);
    if (it == timeline_semaphore_pools_.end()) return;

    for (auto semaphore : it->second.semaphores) {
        if (semaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(device_, semaphore, nullptr);
        }
    }
    timeline_semaphore_pools_.erase(it);
}

uint64_t ResourceManager::acquire_timeline_semaphore(uint64_t pool_handle, uint64_t initial_value) {
    auto it = timeline_semaphore_pools_.find(pool_handle);
    if (it == timeline_semaphore_pools_.end()) return 0;

    TimelineSemaphorePool& pool = it->second;
    if (pool.next_index >= pool.semaphores.size()) {
        last_error_ = "Timeline semaphore pool exhausted";
        return 0;
    }

    uint64_t semaphore_handle = allocate_handle();
    SemaphoreResource resource;
    resource.semaphore = pool.semaphores[pool.next_index];
    resource.is_timeline = true;
    resource.current_value = initial_value;
    pool.values[pool.next_index] = initial_value;
    pool.next_index++;

    // Signal to initial value if needed
    if (initial_value > 0) {
        VkSemaphoreSignalInfo signal_info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        signal_info.semaphore = resource.semaphore;
        signal_info.value = initial_value;
        vkSignalSemaphore(device_, &signal_info);
    }

    semaphores_[semaphore_handle] = std::move(resource);
    return semaphore_handle;
}

void ResourceManager::release_timeline_semaphore(uint64_t pool_handle, uint64_t semaphore_handle) {
    auto pool_it = timeline_semaphore_pools_.find(pool_handle);
    if (pool_it == timeline_semaphore_pools_.end()) return;

    // Note: The semaphore is still managed by the main semaphores_ map
    // It will be destroyed when the pool is destroyed or when destroy_semaphore is called
    // For now, just remove from pool tracking
    semaphores_.erase(semaphore_handle);
    // Note: The actual semaphore remains in pool.semaphores for cleanup
}

// Event Management
uint64_t ResourceManager::create_event() {
    uint64_t handle = allocate_handle();
    EventResource resource;

    VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkResult result = vkCreateEvent(device_, &event_info, nullptr, &resource.event);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateEvent failed: " + std::to_string(result);
        return 0;
    }

    events_[handle] = std::move(resource);
    return handle;
}

void ResourceManager::destroy_event(uint64_t handle) {
    auto it = events_.find(handle);
    if (it == events_.end()) return;

    if (it->second.event != VK_NULL_HANDLE) {
        vkDestroyEvent(device_, it->second.event, nullptr);
    }
    events_.erase(it);
}

std::optional<EventResource*> ResourceManager::get_event(uint64_t handle) {
    auto it = events_.find(handle);
    if (it == events_.end()) return std::nullopt;
    return &it->second;
}

std::optional<const EventResource*> ResourceManager::get_event(uint64_t handle) const {
    auto it = events_.find(handle);
    if (it == events_.end()) return std::nullopt;
    return &it->second;
}

VkResult ResourceManager::set_event(uint64_t handle) {
    auto opt = get_event(handle);
    if (!opt || !*opt) return VK_ERROR_UNKNOWN;
    return vkSetEvent(device_, (*opt)->event);
}

VkResult ResourceManager::reset_event(uint64_t handle) {
    auto opt = get_event(handle);
    if (!opt || !*opt) return VK_ERROR_UNKNOWN;
    return vkResetEvent(device_, (*opt)->event);
}

VkResult ResourceManager::wait_event(VkCommandBuffer cmd_buffer, uint64_t handle, VkPipelineStageFlags stage_mask) {
    auto opt = get_event(handle);
    if (!opt || !*opt) return VK_ERROR_UNKNOWN;
    // vkCmdWaitEvents signature (Vulkan 1.3+):
    // commandBuffer, eventCount, pEvents, srcStageMask, dstStageMask,
    // memoryBarrierCount, pMemoryBarriers, bufferMemoryBarrierCount, pBufferMemoryBarriers,
    // imageMemoryBarrierCount, pImageMemoryBarriers
    // srcStageMask and dstStageMask are single VkPipelineStageFlags values (not arrays)
    vkCmdWaitEvents(cmd_buffer, 1, &(*opt)->event, stage_mask, stage_mask, 0, nullptr, 0, nullptr, 0, nullptr);
    return VK_SUCCESS;
}

// Synchronization - Query Pool Management
uint64_t ResourceManager::create_query_pool(VkQueryType type, uint32_t count, VkQueryPipelineStatisticFlags pipeline_statistics) {
    uint64_t handle = allocate_handle();

    VkQueryPoolCreateInfo create_info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    create_info.queryType = type;
    create_info.queryCount = count;
    create_info.pipelineStatistics = pipeline_statistics;

    VkQueryPool query_pool = VK_NULL_HANDLE;
    VkResult result = vkCreateQueryPool(device_, &create_info, nullptr, &query_pool);
    if (result != VK_SUCCESS) {
        last_error_ = "vkCreateQueryPool failed: " + std::to_string(result);
        return 0;
    }

    query_pools_[handle] = query_pool;
    return handle;
}

void ResourceManager::destroy_query_pool(uint64_t handle) {
    auto it = query_pools_.find(handle);
    if (it == query_pools_.end()) return;

    if (it->second != VK_NULL_HANDLE) {
        vkDestroyQueryPool(device_, it->second, nullptr);
    }
    query_pools_.erase(it);
}

std::optional<VkQueryPool> ResourceManager::get_query_pool(uint64_t handle) const {
    auto it = query_pools_.find(handle);
    if (it == query_pools_.end()) return std::nullopt;
    return it->second;
}

// Submit with synchronization
VkResult ResourceManager::submit_command_buffer(VkCommandBuffer cmd_buffer,
                                                const std::vector<uint64_t>& wait_semaphores,
                                                const std::vector<uint64_t>& wait_values,
                                                const std::vector<VkPipelineStageFlags>& wait_stages,
                                                const std::vector<uint64_t>& signal_semaphores,
                                                const std::vector<uint64_t>& signal_values,
                                                uint64_t fence_handle) {
    // Convert wait semaphores
    std::vector<VkSemaphore> wait_semaphore_handles;
    std::vector<uint64_t> wait_semaphore_values;
    wait_semaphore_handles.reserve(wait_semaphores.size());
    wait_semaphore_values.reserve(wait_semaphores.size());

    for (size_t i = 0; i < wait_semaphores.size(); ++i) {
        auto opt = get_semaphore(wait_semaphores[i]);
        if (!opt || !*opt) return VK_ERROR_UNKNOWN;
        wait_semaphore_handles.push_back((*opt)->semaphore);
        wait_semaphore_values.push_back(wait_values.size() > i ? wait_values[i] : 0);
    }

    // Convert signal semaphores
    std::vector<VkSemaphore> signal_semaphore_handles;
    std::vector<uint64_t> signal_semaphore_values;
    signal_semaphore_handles.reserve(signal_semaphores.size());
    signal_semaphore_values.reserve(signal_semaphores.size());

    for (size_t i = 0; i < signal_semaphores.size(); ++i) {
        auto opt = get_semaphore(signal_semaphores[i]);
        if (!opt || !*opt) return VK_ERROR_UNKNOWN;
        signal_semaphore_handles.push_back((*opt)->semaphore);
        signal_semaphore_values.push_back(signal_values.size() > i ? signal_values[i] : 0);
    }

    // Build submit info
    VkSubmitInfo submit_info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit_info.waitSemaphoreCount = static_cast<uint32_t>(wait_semaphore_handles.size());
    submit_info.pWaitSemaphores = wait_semaphore_handles.data();
    submit_info.pWaitDstStageMask = wait_stages.data();
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &cmd_buffer;
    submit_info.signalSemaphoreCount = static_cast<uint32_t>(signal_semaphore_handles.size());
    submit_info.pSignalSemaphores = signal_semaphore_handles.data();

    // Timeline semaphore submit info
    VkTimelineSemaphoreSubmitInfo timeline_info{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    bool has_timeline = false;
    for (auto& s : semaphores_) {
        if (s.second.is_timeline) {
            has_timeline = true;
            break;
        }
    }

    if (has_timeline || !wait_semaphore_values.empty() || !signal_semaphore_values.empty()) {
        timeline_info.waitSemaphoreValueCount = static_cast<uint32_t>(wait_semaphore_values.size());
        timeline_info.pWaitSemaphoreValues = wait_semaphore_values.data();
        timeline_info.signalSemaphoreValueCount = static_cast<uint32_t>(signal_semaphore_values.size());
        timeline_info.pSignalSemaphoreValues = signal_semaphore_values.data();
        submit_info.pNext = &timeline_info;
    }

    // Fence
    VkFence fence = VK_NULL_HANDLE;
    if (fence_handle != 0) {
        auto opt = get_fence(fence_handle);
        if (opt && *opt) {
            fence = (*opt)->fence;
        }
    }

    // Submit using the stored queue
    VkQueue queue = graphics_queue_;
    if (queue == VK_NULL_HANDLE) {
        last_error_ = "No graphics queue available for submission";
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    return vkQueueSubmit(queue, 1, &submit_info, fence);
}

// ============================================================================
// BFRES Integration
// ============================================================================

ResourceManager::BfresFileLoadResult ResourceManager::load_textures_from_bfres_file(const std::string& filepath) {
    BfresFileLoadResult result;

    // Parse BFRES file (handles .cmp decompression automatically)
    krdtl::bfres::BfresFile bfres(filepath);
    if (!bfres.parse()) {
        result.error = "Failed to parse BFRES: " + bfres.get_error();
        return result;
    }

    // Load all BNTX textures
    const auto& bntx_textures = bfres.get_bntx_textures();
    result.texture_handles.reserve(bntx_textures.size());
    result.texture_names.reserve(bntx_textures.size());

    for (size_t i = 0; i < bntx_textures.size(); ++i) {
        const auto& tex = bntx_textures[i];
        auto tex_data_opt = bfres.get_bntx_texture_data(i);
        if (!tex_data_opt) {
            result.error = "Failed to extract texture data for index " + std::to_string(i);
            return result;
        }

        const auto& tex_data = *tex_data_opt;

        // Create BfresTextureLoadInfo from parsed data
        BfresTextureLoadInfo info;
        info.name = tex.name;
        info.width = tex.width;
        info.height = tex.height;
        info.depth = tex.depth;
        info.mip_levels = tex.mip_levels;
        info.array_layers = tex.array_layers;
        info.format = static_cast<uint32_t>(tex.format);
        info.data = tex_data.data();
        info.data_size = static_cast<uint32_t>(tex_data.size());
        info.mip_offsets = tex.mip_offsets;
        info.mip_sizes = tex.mip_sizes;

        uint64_t handle = create_texture_from_bfres(info);
        if (handle == 0) {
            result.error = "Failed to create texture from BFRES: " + get_last_error();
            return result;
        }

        result.texture_handles.push_back(handle);
        result.texture_names.push_back(tex.name);
    }

    result.success = true;
    return result;
}

uint64_t ResourceManager::load_bfres_texture_by_index(const krdtl::bfres::BfresFile& bfres, size_t index) {
    const auto& bntx_textures = bfres.get_bntx_textures();
    if (index >= bntx_textures.size()) {
        last_error_ = "Texture index out of range";
        return 0;
    }

    const auto& tex = bntx_textures[index];
    auto tex_data_opt = bfres.get_bntx_texture_data(index);
    if (!tex_data_opt) {
        last_error_ = "Failed to extract texture data";
        return 0;
    }

    const auto& tex_data = *tex_data_opt;

    BfresTextureLoadInfo info;
    info.name = tex.name;
    info.width = tex.width;
    info.height = tex.height;
    info.depth = tex.depth;
    info.mip_levels = tex.mip_levels;
    info.array_layers = tex.array_layers;
    info.format = static_cast<uint32_t>(tex.format);
    info.data = tex_data.data();
    info.data_size = static_cast<uint32_t>(tex_data.size());
    info.mip_offsets = tex.mip_offsets;
    info.mip_sizes = tex.mip_sizes;

    return create_texture_from_bfres(info);
}

uint64_t ResourceManager::load_bfres_texture_by_name(const krdtl::bfres::BfresFile& bfres, const std::string& name) {
    const auto& bntx_textures = bfres.get_bntx_textures();
    for (size_t i = 0; i < bntx_textures.size(); ++i) {
        if (bntx_textures[i].name == name) {
            return load_bfres_texture_by_index(bfres, i);
        }
    }

    last_error_ = "Texture not found: " + name;
    return 0;
}




// ============================================================================
// Pipeline Layout Compatibility
// ============================================================================

ResourceManager::PipelineLayoutCompatibility ResourceManager::check_pipeline_layout_compatibility(
    uint64_t pipeline_handle_a, uint64_t pipeline_handle_b) const {

    PipelineLayoutCompatibility result;

    auto opt_a = get_pipeline(pipeline_handle_a);
    auto opt_b = get_pipeline(pipeline_handle_b);

    if (!opt_a || !opt_b) {
        result.reason = "One or both pipelines not found";
        return result;
    }

    const PipelineResource* pipeline_a = *opt_a;
    const PipelineResource* pipeline_b = *opt_b;

    // Check if layouts are identical (same descriptor set layouts and push constant ranges)
    if (pipeline_a->descriptor_set_layouts.size() != pipeline_b->descriptor_set_layouts.size()) {
        result.reason = "Descriptor set layout count mismatch";
        return result;
    }

    // Compare descriptor set layouts
    for (size_t i = 0; i < pipeline_a->descriptor_set_layouts.size(); ++i) {
        if (pipeline_a->descriptor_set_layouts[i] != pipeline_b->descriptor_set_layouts[i]) {
            result.reason = "Descriptor set layout mismatch at index " + std::to_string(i);
            return result;
        }
    }

    // Check pipeline layouts (same layout means compatible push constants)
    if (pipeline_a->layout != pipeline_b->layout) {
        result.reason = "Pipeline layout handles differ";
        return result;
    }

    result.compatible = true;
    result.reason = "Pipeline layouts are compatible";
    return result;
}

// ============================================================================
// Shader Specialization Constants
// ============================================================================

uint64_t ResourceManager::create_graphics_pipeline_with_specialization(
    const PipelineDesc& desc,
    const std::vector<SpecializationConstant>& specialization_constants) {

    // Create descriptor set layouts from shader reflections
    auto set_layouts = create_descriptor_set_layouts(desc.shader_reflections);
    if (set_layouts.empty() && !desc.shader_reflections.empty()) {
        if (last_error_.empty()) {
            last_error_ = "Failed to create descriptor set layouts";
        }
        return 0;
    }

    // Create pipeline layout with push constants
    VkPipelineLayout pipeline_layout = create_pipeline_layout(set_layouts, desc.push_constant_ranges);
    if (pipeline_layout == VK_NULL_HANDLE) {
        for (auto layout : set_layouts) {
            if (layout != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(device_, layout, nullptr);
        }
        return 0;
    }

    // Create shader stages with specialization info
    std::vector<VkPipelineShaderStageCreateInfo> shader_stages;
    shader_stages.reserve(desc.shader_handles.size());

    // Prepare specialization info for each stage
    std::vector<VkSpecializationInfo> specialization_infos;
    std::vector<VkSpecializationMapEntry> specialization_map_entries;
    std::vector<uint8_t> specialization_data;

    for (size_t i = 0; i < desc.shader_handles.size() && i < desc.shader_reflections.size(); ++i) {
        auto shader_opt = get_shader_module(desc.shader_handles[i]);
        if (!shader_opt || !*shader_opt) continue;

        VkPipelineShaderStageCreateInfo stage_info{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        stage_info.module = (*shader_opt)->module;
        stage_info.pName = "main";
        stage_info.stage = shader_stage_to_vk_stage(desc.shader_reflections[i].stage);

        // Build specialization info for this stage
        if (!specialization_constants.empty()) {
            VkSpecializationInfo spec_info{};
            uint32_t offset = 0;
            std::vector<VkSpecializationMapEntry> specialization_map_entries;
            std::vector<uint8_t> specialization_data;

            for (const auto& spec : specialization_constants) {
                VkSpecializationMapEntry entry{};
                entry.constantID = spec.constant_id;
                entry.offset = spec.offset;
                entry.size = spec.size;
                specialization_map_entries.push_back(entry);

                specialization_data.insert(specialization_data.end(),
                    spec.data.begin(), spec.data.end());
            }

            spec_info.mapEntryCount = static_cast<uint32_t>(specialization_map_entries.size());
            spec_info.pMapEntries = specialization_map_entries.data();
            spec_info.dataSize = specialization_data.size();
            spec_info.pData = specialization_data.data();

            stage_info.pSpecializationInfo = &spec_info;
        }

        shader_stages.push_back(stage_info);
    }

    if (shader_stages.empty()) {
        last_error_ = "No valid shader stages for pipeline";
        return 0;
    }

    // Create graphics pipeline with specialization constants
    // This is similar to create_graphics_pipeline but with specialization info
    // ... (reuse create_graphics_pipeline logic with specialization info)

    last_error_ = "Graphics pipeline with specialization constants not fully implemented yet";
    return 0;
}

uint64_t ResourceManager::create_compute_pipeline_with_specialization(
    const ComputePipelineDesc& desc,
    const std::vector<SpecializationConstant>& specialization_constants) {

    // Similar implementation for compute pipelines
    last_error_ = "Compute pipeline with specialization constants not fully implemented yet";
    return 0;
}

} // namespace krdtl::nvn
