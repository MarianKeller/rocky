// RK3588 single-panel Vulkan imports for the pinned Linux WSI layer.
#pragma once

#include <PanelScanout.h>
#include <layer/private_data.hpp>

namespace rocky_panel
{
    //! Check the actual swapchain usage and explicit linear layout before allocating external images.
    inline bool canImport(layer::device_private_data& data, const VkImageCreateInfo& image)
    {
        VkPhysicalDeviceImageDrmFormatModifierInfoEXT linear{};
        linear.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT;
        linear.drmFormatModifier = DRM_FORMAT_MOD_LINEAR;
        linear.sharingMode = image.sharingMode;
        linear.queueFamilyIndexCount = image.queueFamilyIndexCount;
        linear.pQueueFamilyIndices = image.pQueueFamilyIndices;
        VkPhysicalDeviceExternalImageFormatInfo external{};
        external.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
        external.pNext = &linear;
        external.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        VkPhysicalDeviceImageFormatInfo2 query{};
        query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
        query.pNext = &external;
        query.format = image.format;
        query.type = image.imageType;
        query.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
        query.usage = image.usage;
        query.flags = image.flags;
        VkExternalImageFormatProperties support{};
        support.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
        VkImageFormatProperties2 result{};
        result.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
        result.pNext = &support;
        const auto status = data.instance_data.disp.GetPhysicalDeviceImageFormatProperties2KHR(
            data.physical_device, &query, &result);
        const auto& limits = result.imageFormatProperties;
        return status == VK_SUCCESS &&
            (support.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) &&
            image.extent.width <= limits.maxExtent.width && image.extent.height <= limits.maxExtent.height &&
            (limits.sampleCounts & image.samples);
    }

    //! Import a KMS-owned XRGB buffer into one BGRA swapchain slot. Transfer outputs only on successful binding.
    inline VkResult importImage(Scanout& panel, unsigned slot, layer::device_private_data& data, VkDevice device,
        VkImageCreateInfo info, const VkAllocationCallbacks* allocator, VkImage& image, VkDeviceMemory& memory)
    {
        if (!canImport(data, info)) return VK_ERROR_FORMAT_NOT_SUPPORTED;

        VkSubresourceLayout plane{};
        plane.rowPitch = VkDeviceSize(info.extent.width) * 4;
        VkImageDrmFormatModifierExplicitCreateInfoEXT linear{};
        linear.sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT;
        linear.pNext = info.pNext;
        linear.drmFormatModifier = DRM_FORMAT_MOD_LINEAR;
        linear.drmFormatModifierPlaneCount = 1;
        linear.pPlaneLayouts = &plane;
        VkExternalMemoryImageCreateInfo external{};
        external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
        external.pNext = &linear;
        external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        info.pNext = &external;
        info.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;

        size_t bytes = 0;
        const int fd = panel.exportBuffer(slot, bytes);
        if (fd < 0) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        auto& api = data.disp;
        VkMemoryFdPropertiesKHR properties{};
        properties.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR;
        auto status = api.GetMemoryFdPropertiesKHR(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &properties);
        VkImage candidate = VK_NULL_HANDLE;
        if (status == VK_SUCCESS)
            status = api.CreateImage(device, &info, allocator, &candidate);
        if (status != VK_SUCCESS)
        {
            close(fd);
            return status;
        }

        VkMemoryRequirements requirements{};
        api.GetImageMemoryRequirements(device, candidate, &requirements);
        const auto types = requirements.memoryTypeBits & properties.memoryTypeBits;
        if (!types || requirements.size > bytes)
        {
            api.DestroyImage(device, candidate, allocator);
            close(fd);
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        }

        VkMemoryDedicatedAllocateInfo dedicated{};
        dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
        dedicated.image = candidate;
        VkImportMemoryFdInfoKHR source{};
        source.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
        source.pNext = &dedicated;
        source.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        source.fd = fd;
        VkMemoryAllocateInfo allocation{};
        allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocation.pNext = &source;
        allocation.allocationSize = bytes;
        while (!(types & (1u << allocation.memoryTypeIndex))) ++allocation.memoryTypeIndex;
        VkDeviceMemory imported = VK_NULL_HANDLE;
        status = api.AllocateMemory(device, &allocation, allocator, &imported);
        if (status != VK_SUCCESS)
        {
            // Only a successful vkAllocateMemory consumes the DMA-BUF descriptor.
            close(fd);
            api.DestroyImage(device, candidate, allocator);
            return status;
        }
        status = api.BindImageMemory(device, candidate, imported, 0);
        if (status != VK_SUCCESS)
        {
            api.DestroyImage(device, candidate, allocator);
            api.FreeMemory(device, imported, allocator);
            return status;
        }
        image = candidate;
        memory = imported;
        std::fprintf(stderr, "KMS direct slot=%u pitch=%lu bytes=%zu type=%u\n",
            slot, static_cast<unsigned long>(plane.rowPitch), bytes, allocation.memoryTypeIndex);
        return VK_SUCCESS;
    }
}
