// Wii U Native for Linux: the GamePad screen drawn off screen.
//
// On the AYN Thor the GamePad picture belongs on the bottom screen, which ArmadaOS gives to a separate gamescope (and in
// Game Mode to a separate Xwayland display) that only another process can open. So the GamePad "swapchain" is a ring of
// ordinary images here: the game's GamePad frame is drawn into one exactly as into a window, then copied into a buffer the CPU
// can read, and once the GPU is done with the copy the pixels go to WindowSystem::PublishPadFrame, which hands them to the
// bottom-screen helper through shared memory. Nothing waits for the copy unless the ring runs out of free images.
//
// SPDX-License-Identifier: MPL-2.0
#include "Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VKRMemoryManager.h"
#include "WindowSystem.h"

static constexpr uint32 kOffscreenSlots = 3;

static uint32 offscreen_memory_type(VkPhysicalDevice physicalDevice, uint32 typeBits, std::initializer_list<VkMemoryPropertyFlags> wanted)
{
	VkPhysicalDeviceMemoryProperties props{};
	vkGetPhysicalDeviceMemoryProperties(physicalDevice, &props);
	for (VkMemoryPropertyFlags flags : wanted)
		for (uint32 i = 0; i < props.memoryTypeCount; i++)
			if ((typeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags)
				return i;
	return UINT32_MAX;
}

void SwapchainInfoVk::CreateOffscreen()
{
	VkDevice device = m_logicalDevice;
	// the TV window's format: the overlay's render pass (made for the TV swapchain) is used on the GamePad picture too
	m_surfaceFormat = {VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
	if (auto& tv = VulkanRenderer::GetInstance()->GetChainInfoPtr(true); tv && tv->IsValid())
		m_surfaceFormat = tv->m_surfaceFormat;
	m_actualExtent = {(uint32)std::max(16, m_desiredExtent.x), (uint32)std::max(16, m_desiredExtent.y)};
	const uint32 w = m_actualExtent.width, h = m_actualExtent.height;

	m_offscreenSlots.resize(kOffscreenSlots);
	m_swapchainImages.resize(kOffscreenSlots);
	for (uint32 i = 0; i < kOffscreenSlots; i++)
	{
		OffscreenSlot& slot = m_offscreenSlots[i];
		VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		ici.imageType = VK_IMAGE_TYPE_2D;
		ici.format = m_surfaceFormat.format;
		ici.extent = {w, h, 1};
		ici.mipLevels = 1;
		ici.arrayLayers = 1;
		ici.samples = VK_SAMPLE_COUNT_1_BIT;
		ici.tiling = VK_IMAGE_TILING_OPTIMAL;
		ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		if (vkCreateImage(device, &ici, nullptr, &slot.image) != VK_SUCCESS)
			UnrecoverableError("GamePad screen: cannot create an image");
		VkMemoryRequirements req{};
		vkGetImageMemoryRequirements(device, slot.image, &req);
		VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		mai.allocationSize = req.size;
		mai.memoryTypeIndex = offscreen_memory_type(m_physicalDevice, req.memoryTypeBits, {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0});
		if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device, &mai, nullptr, &slot.imageMemory) != VK_SUCCESS)
			UnrecoverableError("GamePad screen: cannot allocate image memory");
		vkBindImageMemory(device, slot.image, slot.imageMemory, 0);

		VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
		bci.size = (VkDeviceSize)w * h * 4;
		bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		if (vkCreateBuffer(device, &bci, nullptr, &slot.buffer) != VK_SUCCESS)
			UnrecoverableError("GamePad screen: cannot create a readback buffer");
		vkGetBufferMemoryRequirements(device, slot.buffer, &req);
		mai.allocationSize = req.size;
		// cached memory makes the CPU's copy fast; coherent spares the invalidate
		mai.memoryTypeIndex = offscreen_memory_type(m_physicalDevice, req.memoryTypeBits,
			{VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
			 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT});
		if (mai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(device, &mai, nullptr, &slot.bufferMemory) != VK_SUCCESS)
			UnrecoverableError("GamePad screen: cannot allocate readback memory");
		vkBindBufferMemory(device, slot.buffer, slot.bufferMemory, 0);
		if (vkMapMemory(device, slot.bufferMemory, 0, VK_WHOLE_SIZE, 0, &slot.mapped) != VK_SUCCESS)
			UnrecoverableError("GamePad screen: cannot map readback memory");
		slot.pending = false;
		m_swapchainImages[i] = slot.image;
	}

	// the same render pass, views and framebuffers a window's swapchain gets (Create), so drawing does not tell them apart
	VkAttachmentDescription colorAttachment{};
	colorAttachment.format = m_surfaceFormat.format;
	colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
	colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	colorAttachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	VkAttachmentReference colorAttachmentRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription subpass{};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorAttachmentRef;
	VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	rpi.attachmentCount = 1;
	rpi.pAttachments = &colorAttachment;
	rpi.subpassCount = 1;
	rpi.pSubpasses = &subpass;
	if (vkCreateRenderPass(device, &rpi, nullptr, &m_swapchainRenderPass) != VK_SUCCESS)
		UnrecoverableError("GamePad screen: cannot create the render pass");

	m_swapchainImageViews.resize(kOffscreenSlots);
	m_swapchainFramebuffers.resize(kOffscreenSlots);
	for (uint32 i = 0; i < kOffscreenSlots; i++)
	{
		VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		vci.image = m_swapchainImages[i];
		vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
		vci.format = m_surfaceFormat.format;
		vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		if (vkCreateImageView(device, &vci, nullptr, &m_swapchainImageViews[i]) != VK_SUCCESS)
			UnrecoverableError("GamePad screen: cannot create an image view");
		VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		fci.renderPass = m_swapchainRenderPass;
		fci.attachmentCount = 1;
		fci.pAttachments = &m_swapchainImageViews[i];
		fci.width = w;
		fci.height = h;
		fci.layers = 1;
		if (vkCreateFramebuffer(device, &fci, nullptr, &m_swapchainFramebuffers[i]) != VK_SUCCESS)
			UnrecoverableError("GamePad screen: cannot create a framebuffer");
	}

	m_acquireIndex = 0;
	swapchainImageIndex = (uint32)-1;
	hasDefinedSwapchainImage = false;
	hasPresentedImage = false;
	m_queueDepth = 0;
	m_maxQueued = 0;
	cemuLog_log(LogType::Force, "GamePad screen: drawn off screen at {}x{} for the bottom screen", w, h);
}

void SwapchainInfoVk::CleanupOffscreen()
{
	VkDevice device = m_logicalDevice;
	if (!m_offscreenSlots.empty())
	{
		vkDeviceWaitIdle(device);
		WindowSystem::PublishPadFrame(nullptr, 0, 0, 0, false); // waits until the frontend is done reading the buffers
	}
	for (auto& fb : m_swapchainFramebuffers)
		vkDestroyFramebuffer(device, fb, nullptr);
	m_swapchainFramebuffers.clear();
	for (auto& view : m_swapchainImageViews)
		vkDestroyImageView(device, view, nullptr);
	m_swapchainImageViews.clear();
	if (m_swapchainRenderPass)
	{
		vkDestroyRenderPass(device, m_swapchainRenderPass, nullptr);
		m_swapchainRenderPass = nullptr;
	}
	for (auto& slot : m_offscreenSlots)
	{
		if (slot.mapped)
			vkUnmapMemory(device, slot.bufferMemory);
		if (slot.buffer)
			vkDestroyBuffer(device, slot.buffer, nullptr);
		if (slot.bufferMemory)
			vkFreeMemory(device, slot.bufferMemory, nullptr);
		if (slot.image)
			vkDestroyImage(device, slot.image, nullptr);
		if (slot.imageMemory)
			vkFreeMemory(device, slot.imageMemory, nullptr);
	}
	m_offscreenSlots.clear();
	m_swapchainImages.clear();
}

void SwapchainInfoVk::PublishFinishedOffscreenFrames(bool wait)
{
	auto* renderer = VulkanRenderer::GetInstance();
	// oldest copy first, so the helper never gets an older frame after a newer one
	for (;;)
	{
		OffscreenSlot* oldest = nullptr;
		for (auto& slot : m_offscreenSlots)
			if (slot.pending && (!oldest || slot.pendingCmdBufferId < oldest->pendingCmdBufferId))
				oldest = &slot;
		if (!oldest)
			return;
		if (!renderer->HasCommandBufferFinished(oldest->pendingCmdBufferId))
		{
			if (!wait)
				return;
			renderer->WaitCommandBufferFinished(oldest->pendingCmdBufferId);
		}
		oldest->pending = false;
		VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
		range.memory = oldest->bufferMemory;
		range.size = VK_WHOLE_SIZE;
		vkInvalidateMappedMemoryRanges(m_logicalDevice, 1, &range);
		const bool bgra = m_surfaceFormat.format == VK_FORMAT_B8G8R8A8_UNORM || m_surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB;
		WindowSystem::PublishPadFrame(oldest->mapped, m_actualExtent.width, m_actualExtent.height, m_actualExtent.width * 4, bgra);
		wait = false; // one frame freed is enough
	}
}

void VulkanRenderer::PresentOffscreenImage(SwapchainInfoVk& chainInfo)
{
	draw_endRenderPass();
	auto& slot = chainInfo.m_offscreenSlots[chainInfo.swapchainImageIndex];
	VkCommandBuffer cmd = m_state.currentCommandBuffer;
	const VkExtent2D extent = chainInfo.getExtent();

	VkImageMemoryBarrier toCopy{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	toCopy.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	toCopy.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	toCopy.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	toCopy.srcQueueFamilyIndex = toCopy.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	toCopy.image = slot.image;
	toCopy.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 0, nullptr, 0, nullptr, 1, &toCopy);

	VkBufferImageCopy region{};
	region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	region.imageExtent = {extent.width, extent.height, 1};
	vkCmdCopyImageToBuffer(cmd, slot.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.buffer, 1, &region);

	VkImageMemoryBarrier back = toCopy;
	back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	back.dstAccessMask = 0;
	back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	back.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	VkBufferMemoryBarrier toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
	toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	toHost.srcQueueFamilyIndex = toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	toHost.buffer = slot.buffer;
	toHost.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
		0, 0, nullptr, 1, &toHost, 1, &back);

	slot.pendingCmdBufferId = GetCurrentCommandBufferId();
	slot.pending = true;
	SubmitCommandBuffer();

	if (chainInfo.hasDefinedSwapchainImage)
		chainInfo.hasPresentedImage = true;
	chainInfo.hasDefinedSwapchainImage = false;
	chainInfo.swapchainImageIndex = (uint32)-1;

	chainInfo.PublishFinishedOffscreenFrames(false);
}
