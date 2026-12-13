#pragma once

#ifndef IMGUI_DISABLE
#include "imgui.h"

#include <toast_gpu/fwd.hpp>
#include <toast_lib/vector.hpp>

#ifdef IG_TST_PROFILE_ENABLE

#include <tracy/Tracy.hpp>

#define IG_TST_PROFILE_SCP_N(__name) ZoneScopedN(__name)

#else

#define IG_TST_PROFILE_SCP_N(__name)

#endif

namespace toaster::gpu
{
	struct GPUContext;
	struct UploadContext;
}

struct ImGui_ImplToaster_InitInfo
{
	toaster::gpu::GPUContext *   gpuCtx{nullptr};
	toaster::gpu::FrameContext * frameCtx{nullptr};
	toaster::gpu::UploadContext *uploadCtx{nullptr};

	toaster::gpu::ResourceDescriptorHeapHandle resourceHeap{nullptr};
	toaster::gpu::SamplerDescriptorHeapHandle  samplerHeap{nullptr};

	toaster::gpu::ShaderHandle customShaderVert{nullptr};
	toaster::gpu::ShaderHandle customShaderFrat{nullptr};

	uint64 minAllocationSize{1024u * 1024u}; // 1 MiB
};

IMGUI_IMPL_API bool ImGui_ImplToaster_Init(ImGui_ImplToaster_InitInfo &info);
IMGUI_IMPL_API void ImGui_ImplToaster_Shutdown();
IMGUI_IMPL_API void ImGui_ImplToaster_NewFrame();
IMGUI_IMPL_API void ImGui_ImplToaster_RenderDrawData(ImDrawData *draw_data, toaster::gpu::CommandListHandle p_command_list);
IMGUI_IMPL_API void ImGui_ImplToaster_UpdateViewports();

IMGUI_IMPL_API void ImGui_ImplToaster_UpdateTexture(ImTextureData *tex);

IMGUI_IMPL_API uint32 ImGui_ImplToaster_AddTexture(toaster::gpu::TextureHandle p_texture);
IMGUI_IMPL_API void   ImGui_ImplToaster_RemoveTexture(uint32 p_texture_slot);

// If p_sampler_heap_slot is UINT32_MAX, it will default back to a linear sampler
IMGUI_IMPL_API ImTextureID ImGui_ImplToaster_MakeTextureID(uint32 p_shader_read_heap_slot, uint32 p_sampler_heap_slot);
IMGUI_IMPL_API uint32      ImGui_ImplToaster_GetTextureShaderReadHeapSlot(ImTextureID p_id);
IMGUI_IMPL_API uint32      ImGui_ImplToaster_GetTextureSamplerHeapSlot(ImTextureID p_id);

struct ImGui_ImplToaster_RenderState
{
	toaster::gpu::CommandListHandle commandList{nullptr};
};

// Helper structure to hold the data needed by one rendering context into one OS window
// (Used by example's main.cpp. Used by multi-viewport features. Probably NOT used by your own engine/app.)
struct ImGui_ImplToasterH_Window
{
	toaster::gpu::SurfaceHandle   surface{nullptr};
	toaster::gpu::SwapchainHandle swapchain{nullptr};

	toaster::gpu::TextureHandle currentTexture;

	toaster::Vector<toaster::gpu::CommandAllocatorHandle> commandAllocators;
	toaster::Vector<toaster::gpu::CommandListHandle>      commandLists;
};

#endif
