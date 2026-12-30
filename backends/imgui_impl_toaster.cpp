#ifndef IMGUI_DISABLE

#include "imgui_impl_toaster.h"

using namespace toaster;

#include <backends/vulkan/glsl_shader.frag.h>
#include <backends/vulkan/glsl_shader.vert.h>

#include <toast_gpu/api.hpp>
#include <toast_gpu/frame.hpp>
#include <toast_gpu/upload.hpp>

#include <toast_lib/util_defines.hpp>

#ifndef IM_MAX
#define IM_MAX(A, B)    (((A) >= (B)) ? (A) : (B))
#endif

// Forward Declarations
struct ImGui_ImplToaster_FrameRenderBuffers;
struct ImGui_ImplToaster_ToasterRenderBuffers;
bool ImGui_ImplToaster_CreateDeviceObjects();
void ImGui_ImplToaster_DestroyDeviceObjects();
void ImGui_ImplToaster_DestroyFrameRenderBuffers(ImGui_ImplToaster_FrameRenderBuffers *buffers);
void ImGui_ImplToaster_DestroyWindowRenderBuffers(ImGui_ImplToaster_ToasterRenderBuffers *buffers);

// Reusable buffers used for rendering 1 current in-flight frame, for ImGui_ImplToaster_RenderDrawData()
// [Please zero-clear before use!]
struct ImGui_ImplToaster_FrameRenderBuffers
{
	gpu::BufferHandle  vertexBuffer{nullptr};
	gpu::BufferHandle  indexBuffer{nullptr};
	uint64             indexBufferSize{0u};
	uint64             vertexBufferSize{0u};
	gpu::DeviceAddress vertexBufferAddress{gpu::nullGpuPtr};
};

struct ImGui_ImplToaster_ToasterRenderBuffers
{
	uint32                                         Index;
	uint32                                         Count;
	ImVector<ImGui_ImplToaster_FrameRenderBuffers> FrameRenderBuffers;
};

struct ImGui_ImplToaster_Texture
{
	gpu::TextureHandle texture{nullptr};
	uint32             heapSlot{UINT32_MAX};
};

// For multi-viewport support:
// Helper structure we store in the void* RendererUserData field of each ImGuiViewport to easily retrieve our backend data.
struct ImGui_ImplToaster_ViewportData
{
	ImGui_ImplToasterH_Window Window; // Used by secondary viewports only

	ImGui_ImplToaster_ToasterRenderBuffers RenderBuffers{}; // Used by all viewports
	bool                                   WindowOwned{false};
	bool                                   SwapChainNeedRebuild{false}; // Flag when viewport swapchain resized in the middle of processing a frame
};

enum class EImGuiImplToasterShaderStage : uint8 { eVertex = 0u, ePixel = 1u, eMax = 2u };

static void ImGui_ImplToaster_InitMultiViewportSupport();
static void ImGui_ImplToaster_ShutdownMultiViewportSupport();

struct ImGui_ImplToaster_Data
{
	ImGui_ImplToaster_InitInfo ToasterInitInfo;

	gpu::GPUContext *   gpuCtx{nullptr};
	gpu::FrameContext * frameCtx{nullptr};
	gpu::UploadContext *uploadCtx{nullptr};

	EArray<gpu::ShaderHandle, EImGuiImplToasterShaderStage, EImGuiImplToasterShaderStage::eMax> shaders;

	gpu::ResourceDescriptorHeapHandle resourceHeap{nullptr};
	gpu::SamplerDescriptorHeapHandle  samplerHeap{nullptr};

	uint32 maxFramesInFlight{0u};
	uint32 TexSamplerLinearHeapSlot;
	uint64 bufferMemoryAlignment{256u};

	Vector<ImGuiViewport *> pendingViewportRenderPresents;
};

static ImGui_ImplToaster_Data *ImGui_ImplToaster_GetBackendData()
{
	return ImGui::GetCurrentContext() ? (ImGui_ImplToaster_Data *) ImGui::GetIO().BackendRendererUserData : nullptr;
}

static void CreateOrResizeBuffer(gpu::BufferHandle &p_out_buffer, uint64 &p_out_size, uint64 p_new_size, gpu::EBufferUsageFlags p_usage_flags)
{
	ImGui_ImplToaster_Data *    bd = ImGui_ImplToaster_GetBackendData();
	ImGui_ImplToaster_InitInfo *v  = &bd->ToasterInitInfo;

	if (p_out_buffer)
		gpu::buffer_destroy(bd->gpuCtx, p_out_buffer);

	uint64          buffer_size_aligned = TST_ALIGN(IM_MAX(v->minAllocationSize, p_new_size), bd->bufferMemoryAlignment);
	gpu::BufferDesc buffer_desc{};
	buffer_desc.size       = buffer_size_aligned;
	buffer_desc.usage      = p_usage_flags;
	buffer_desc.memoryType = gpu::EMemoryType::eHostVisibleCoherent;
	p_out_buffer           = gpu::buffer_create(bd->gpuCtx, buffer_desc);

	p_out_size = buffer_size_aligned;
}

struct PushData
{
	uintptr vertexBufferAddress;

	math::Float2 scale;
	math::Float2 translate;

	struct TexData
	{
		uint32 texHeapSlot;
		uint32 samplerHeapSlot;
	};

	TexData texData;
};

static void ImGui_ImplToaster_SetupRenderState(ImDrawData *draw_data, gpu::CommandListHandle p_command_list, ImGui_ImplToaster_FrameRenderBuffers *rb, int fb_width,
											   int         fb_height)
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();

	gpu::cmd_bind_shaders(bd->gpuCtx, p_command_list, bd->shaders);

	gpu::cmd_set_primitive_topology(bd->gpuCtx, p_command_list, gpu::EPrimitiveTopology::eTriangleList);
	gpu::cmd_set_primitive_restart(bd->gpuCtx, p_command_list, false);

	gpu::cmd_set_rasterizer_discard_enable(bd->gpuCtx, p_command_list, false);
	gpu::cmd_set_polygon_mode(bd->gpuCtx, p_command_list, gpu::EPolygonMode::eFill);
	gpu::cmd_set_cull_mode(bd->gpuCtx, p_command_list, gpu::ECullMode::eNone);
	gpu::cmd_set_front_face(bd->gpuCtx, p_command_list, gpu::EFrontFace::eCCW);
	gpu::cmd_set_depth_bias(bd->gpuCtx, p_command_list, false);
	gpu::cmd_set_line_width(bd->gpuCtx, p_command_list, 1.0f);

	gpu::cmd_set_rasterization_samples(bd->gpuCtx, p_command_list, gpu::ESampleCount::e1);

	gpu::cmd_set_depth_state(bd->gpuCtx, p_command_list, false);
	gpu::cmd_set_stencil_state(bd->gpuCtx, p_command_list, false);

	gpu::cmd_set_colour_write_enable(bd->gpuCtx, p_command_list, {true});
	gpu::cmd_set_colour_write_mask(bd->gpuCtx, p_command_list, {gpu::EColourComponentFlagBits::eAll});
	gpu::cmd_set_colour_blend_enable(bd->gpuCtx, p_command_list, {true});

	gpu::ColourBlendEquation blend_equation{};
	blend_equation.srcColorBlendFactor = gpu::EBlendFactor::eSrcAlpha;
	blend_equation.dstColorBlendFactor = gpu::EBlendFactor::eOneMinusSrcAlpha;
	blend_equation.colorBlendOp        = gpu::EBlendOp::eAdd;
	blend_equation.srcAlphaBlendFactor = gpu::EBlendFactor::eOne;
	blend_equation.dstAlphaBlendFactor = gpu::EBlendFactor::eOneMinusSrcAlpha;
	blend_equation.alphaBlendOp        = gpu::EBlendOp::eAdd;
	gpu::cmd_set_colour_blend_equation(bd->gpuCtx, p_command_list, blend_equation);

	if (draw_data->TotalVtxCount > 0)
	{
		gpu::cmd_bind_index_buffer(bd->gpuCtx, p_command_list, rb->indexBuffer, gpu::EIndexType::eUint16);
	}

	gpu::cmd_set_viewport(bd->gpuCtx, p_command_list, math::Viewport{{static_cast<float32>(fb_width), static_cast<float32>(fb_height)}});

	PushData push_data{};

	push_data.vertexBufferAddress = rb->vertexBufferAddress;

	push_data.scale.x     = 2.0f / draw_data->DisplaySize.x;
	push_data.scale.y     = 2.0f / draw_data->DisplaySize.y;
	push_data.translate.x = -1.0f - draw_data->DisplayPos.x * push_data.scale.x;
	push_data.translate.y = -1.0f - draw_data->DisplayPos.y * push_data.scale.y;

	gpu::cmd_push_data(bd->gpuCtx, p_command_list, push_data);
}

// Render function
void ImGui_ImplToaster_RenderDrawData(ImDrawData *draw_data, gpu::CommandListHandle p_command_list)
{
	ImGui_ImplToaster_Data *    bd = ImGui_ImplToaster_GetBackendData();
	ImGui_ImplToaster_InitInfo *v  = &bd->ToasterInitInfo;

	// Avoid rendering when minimized, scale coordinates for retina displays (screen coordinates != framebuffer coordinates)
	const int32 fb_width{static_cast<int32>(draw_data->DisplaySize.x * draw_data->FramebufferScale.x)};
	const int32 fb_height{static_cast<int32>(draw_data->DisplaySize.y * draw_data->FramebufferScale.y)};
	if (fb_width <= 0 || fb_height <= 0)
		return;

	// Catch up with texture updates. Most of the times, the list will have 1 element with an OK status, aka nothing to do.
	// (This almost always points to ImGui::GetPlatformIO().Textures[] but is part of ImDrawData to allow overriding or disabling texture updates).
	if (draw_data->Textures != nullptr)
		for (ImTextureData *tex: *draw_data->Textures)
			if (tex->Status != ImTextureStatus_OK)
				ImGui_ImplToaster_UpdateTexture(tex);

	// Allocate array to store enough vertex/index buffers. Each unique viewport gets its own storage.
	const auto viewport_renderer_data{static_cast<ImGui_ImplToaster_ViewportData *>(draw_data->OwnerViewport->RendererUserData)};
	IM_ASSERT(viewport_renderer_data);
	ImGui_ImplToaster_ToasterRenderBuffers *wrb = &viewport_renderer_data->RenderBuffers;
	if (wrb->FrameRenderBuffers.Size == 0)
	{
		wrb->Index = 0;
		wrb->Count = bd->maxFramesInFlight;
		wrb->FrameRenderBuffers.resize(wrb->Count);
		memset((void *) wrb->FrameRenderBuffers.Data, 0, wrb->FrameRenderBuffers.size_in_bytes());
	}
	IM_ASSERT(wrb->Count == bd->maxFramesInFlight);
	wrb->Index                               = (wrb->Index + 1) % wrb->Count;
	ImGui_ImplToaster_FrameRenderBuffers *rb = &wrb->FrameRenderBuffers[wrb->Index];

	if (draw_data->TotalVtxCount > 0)
	{
		// Create or resize the vertex/index buffers
		uint64 vertex_size = TST_ALIGN(draw_data->TotalVtxCount * sizeof(ImDrawVert), bd->bufferMemoryAlignment);
		uint64 index_size  = TST_ALIGN(draw_data->TotalIdxCount * sizeof(ImDrawIdx), bd->bufferMemoryAlignment);

		if (!rb->vertexBuffer || rb->vertexBufferSize < vertex_size)
		{
			CreateOrResizeBuffer(rb->vertexBuffer, rb->vertexBufferSize, vertex_size, gpu::EBufferUsageFlagBits::eStorageBuffer);
			rb->vertexBufferAddress = gpu::buffer_get_address(bd->gpuCtx, rb->vertexBuffer);
		}
		if (!rb->indexBuffer || rb->indexBufferSize < index_size)
			CreateOrResizeBuffer(rb->indexBuffer, rb->indexBufferSize, index_size, gpu::EBufferUsageFlagBits::eIndexBuffer);

		// Upload vertex/index data into a single contiguous GPU buffer
		auto vtx_dst{static_cast<ImDrawVert *>(gpu::buffer_get_mapped_data(bd->gpuCtx, rb->vertexBuffer))};
		auto idx_dst{static_cast<ImDrawIdx *>(gpu::buffer_get_mapped_data(bd->gpuCtx, rb->indexBuffer))};

		for (const ImDrawList *draw_list: draw_data->CmdLists)
		{
			std::memcpy(vtx_dst, draw_list->VtxBuffer.Data, draw_list->VtxBuffer.Size * sizeof(ImDrawVert));
			std::memcpy(idx_dst, draw_list->IdxBuffer.Data, draw_list->IdxBuffer.Size * sizeof(ImDrawIdx));
			vtx_dst += draw_list->VtxBuffer.Size;
			idx_dst += draw_list->IdxBuffer.Size;
		}
	}

	// Setup desired Vulkan state
	ImGui_ImplToaster_SetupRenderState(draw_data, p_command_list, rb, fb_width, fb_height);

	// Setup render state structure (for callbacks and custom texture bindings)
	ImGuiPlatformIO &             platform_io = ImGui::GetPlatformIO();
	ImGui_ImplToaster_RenderState render_state;
	render_state.commandList         = p_command_list;
	platform_io.Renderer_RenderState = &render_state;

	// Will project scissor/clipping rectangles into framebuffer space
	const ImVec2 clip_off{draw_data->DisplayPos};         // (0,0) unless using multi-viewports
	const ImVec2 clip_scale{draw_data->FramebufferScale}; // (1,1) unless using retina display which are often (2,2)

	// Render command lists
	// (Because we merged all buffers into a single one, we maintain our own offset into them)
	uint32 last_tex_heap_slot{UINT32_MAX};
	uint32 last_sampler_heap_slot{UINT32_MAX};
	uint32 global_vtx_offset{0u};
	uint32 global_idx_offset{0u};
	for (const ImDrawList *draw_list: draw_data->CmdLists)
	{
		for (uint32 cmd_i{0u}; cmd_i < draw_list->CmdBuffer.Size; ++cmd_i)
		{
			const ImDrawCmd *pcmd{&draw_list->CmdBuffer[cmd_i]};
			if (pcmd->UserCallback)
			{
				// User callback, registered via ImDrawList::AddCallback()
				// (ImDrawCallback_ResetRenderState is a special callback value used by the user to request the renderer to reset render state.)
				if (pcmd->UserCallback == ImDrawCallback_ResetRenderState)
					ImGui_ImplToaster_SetupRenderState(draw_data, p_command_list, rb, fb_width, fb_height);
				else
					pcmd->UserCallback(draw_list, pcmd);
				last_tex_heap_slot = UINT32_MAX;
			}
			else
			{
				// Project scissor/clipping rectangles into framebuffer space
				ImVec2 clip_min((pcmd->ClipRect.x - clip_off.x) * clip_scale.x, (pcmd->ClipRect.y - clip_off.y) * clip_scale.y);
				ImVec2 clip_max((pcmd->ClipRect.z - clip_off.x) * clip_scale.x, (pcmd->ClipRect.w - clip_off.y) * clip_scale.y);

				// Clamp to viewport as vkCmdSetScissor() won't accept values that are off bounds
				if (clip_min.x < 0.0f)
					clip_min.x = 0.0f;
				if (clip_min.y < 0.0f)
					clip_min.y = 0.0f;
				if (clip_max.x > static_cast<float32>(fb_width))
					clip_max.x = static_cast<float32>(fb_width);
				if (clip_max.y > static_cast<float32>(fb_height))
					clip_max.y = static_cast<float32>(fb_height);
				if (clip_max.x <= clip_min.x || clip_max.y <= clip_min.y)
					continue;

				// Apply scissor/clipping rectangle
				math::Rect scissor{};
				scissor.offset.x = static_cast<int32>(clip_min.x);
				scissor.offset.y = static_cast<int32>(clip_min.y);
				scissor.size.x   = static_cast<uint32>(clip_max.x - clip_min.x);
				scissor.size.y   = static_cast<uint32>(clip_max.y - clip_min.y);
				gpu::cmd_set_scissor(bd->gpuCtx, p_command_list, scissor);

				// Bind DescriptorSet with font or user texture
				const uint32 tex_heap_slot{ImGui_ImplToaster_GetTextureShaderReadHeapSlot(pcmd->GetTexID())};
				const uint32 sampler_heap_slot{ImGui_ImplToaster_GetTextureSamplerHeapSlot(pcmd->GetTexID())};
				if (tex_heap_slot != last_tex_heap_slot || sampler_heap_slot != last_sampler_heap_slot)
				{
					PushData::TexData tex_data{};
					tex_data.texHeapSlot     = tex_heap_slot;
					tex_data.samplerHeapSlot = sampler_heap_slot;
					IM_ASSERT(tex_data.texHeapSlot != UINT32_MAX && tex_data.samplerHeapSlot != UINT32_MAX);
					gpu::cmd_push_data<PushData::TexData>(bd->gpuCtx, p_command_list, tex_data, offsetof(PushData, texData));
				}
				last_tex_heap_slot     = tex_heap_slot;
				last_sampler_heap_slot = sampler_heap_slot;

				// Draw
				gpu::cmd_draw_indexed(bd->gpuCtx, p_command_list, pcmd->ElemCount, 1u, pcmd->IdxOffset + global_idx_offset,
									  static_cast<int32>(pcmd->VtxOffset + global_vtx_offset), 0u);
			}
		}
		global_idx_offset += static_cast<uint32>(draw_list->IdxBuffer.Size);
		global_vtx_offset += static_cast<uint32>(draw_list->VtxBuffer.Size);
	}
	platform_io.Renderer_RenderState = nullptr;

	gpu::cmd_set_scissor(bd->gpuCtx, p_command_list, math::Rect{{static_cast<uint32>(fb_width), static_cast<uint32>(fb_height)}});
}

void ImGui_ImplToaster_UpdateViewports()
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();

	if (bd->pendingViewportRenderPresents.empty())
		return;

	const uint32 frame_index{gpu::frame_ctx_get_frame_index(bd->frameCtx)};

	Vector<gpu::CommandListHandle> command_lists(bd->pendingViewportRenderPresents.size());
	Vector<gpu::SwapchainHandle>   swapchains(bd->pendingViewportRenderPresents.size());
	for (uint32 i{0u}; i < bd->pendingViewportRenderPresents.size(); ++i)
	{
		auto                       vd{static_cast<ImGui_ImplToaster_ViewportData *>(bd->pendingViewportRenderPresents[i]->RendererUserData)};
		ImGui_ImplToasterH_Window *wd = &vd->Window;

		command_lists[i] = wd->commandLists[frame_index];
		swapchains[i]    = wd->swapchain;
	}
	{
		IG_TST_PROFILE_SCP_N("submit_and_present")
		gpu::submit_and_present(bd->frameCtx, swapchains, command_lists);
	}

	bd->pendingViewportRenderPresents.clear();
}

static void ImGui_ImplToaster_DestroyTexture(ImTextureData *tex)
{
	if (auto *backend_tex{static_cast<ImGui_ImplToaster_Texture *>(tex->BackendUserData)})
	{
		IM_ASSERT(backend_tex->heapSlot == ImGui_ImplToaster_GetTextureShaderReadHeapSlot(tex->TexID));
		ImGui_ImplToaster_Data *    bd = ImGui_ImplToaster_GetBackendData();
		ImGui_ImplToaster_InitInfo *v  = &bd->ToasterInitInfo;
		ImGui_ImplToaster_RemoveTexture(backend_tex->heapSlot);
		gpu::texture_destroy(bd->gpuCtx, backend_tex->texture);
		IM_DELETE(backend_tex);

		// Clear identifiers and mark as destroyed (in order to allow e.g. calling InvalidateDeviceObjects while running)
		tex->SetTexID(ImTextureID_Invalid);
		tex->BackendUserData = nullptr;
	}
	tex->SetStatus(ImTextureStatus_Destroyed);
}

void ImGui_ImplToaster_UpdateTexture(ImTextureData *tex)
{
	if (tex->Status == ImTextureStatus_OK)
		return;
	ImGui_ImplToaster_Data *    bd = ImGui_ImplToaster_GetBackendData();
	ImGui_ImplToaster_InitInfo *v  = &bd->ToasterInitInfo;

	if (tex->Status == ImTextureStatus_WantCreate)
	{
		IM_ASSERT(tex->TexID == ImTextureID_Invalid && tex->BackendUserData == nullptr);
		IM_ASSERT(tex->Format == ImTextureFormat_RGBA32);
		auto backend_tex = IM_NEW(ImGui_ImplToaster_Texture)();

		gpu::TextureDesc texture_desc{};
		texture_desc.extent      = {static_cast<uint32>(tex->Width), static_cast<uint32>(tex->Height), 1u};
		texture_desc.format      = gpu::EFormat::eR8G8B8A8Unorm;
		texture_desc.type        = gpu::ETextureType::e2D;
		texture_desc.layerCount  = 1u;
		texture_desc.mipCount    = 1u;
		texture_desc.sampleCount = gpu::ESampleCount::e1;
		texture_desc.usage       = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferDst;

		backend_tex->texture  = gpu::texture_create(bd->gpuCtx, texture_desc);
		backend_tex->heapSlot = ImGui_ImplToaster_AddTexture(backend_tex->texture);

		// Store identifiers
		tex->SetTexID(ImGui_ImplToaster_MakeTextureID(backend_tex->heapSlot, bd->TexSamplerLinearHeapSlot));
		tex->BackendUserData = backend_tex;
	}

	if (tex->Status == ImTextureStatus_WantCreate || tex->Status == ImTextureStatus_WantUpdates)
	{
		auto backend_tex{static_cast<ImGui_ImplToaster_Texture *>(tex->BackendUserData)};
		IM_ASSERT(backend_tex);

		// Update full texture or selected blocks. We only ever write to textures regions which have never been used before!
		// This backend choose to use tex->UpdateRect but you can use tex->Updates[] to upload individual regions.
		// We could use the smaller rect on _WantCreate but using the full rect allows us to clear the texture.
		const int32 upload_x = (tex->Status == ImTextureStatus_WantCreate) ? 0 : tex->UpdateRect.x;
		const int32 upload_y = (tex->Status == ImTextureStatus_WantCreate) ? 0 : tex->UpdateRect.y;
		const int32 upload_w = (tex->Status == ImTextureStatus_WantCreate) ? tex->Width : tex->UpdateRect.w;
		const int32 upload_h = (tex->Status == ImTextureStatus_WantCreate) ? tex->Height : tex->UpdateRect.h;

		uint64 upload_pitch{static_cast<uint64>(upload_w) * static_cast<uint64>(tex->BytesPerPixel)};

		gpu::BufferTextureCopyRegion copy_region{};
		copy_region.textureExtent                 = {static_cast<uint32>(upload_w), static_cast<uint32>(upload_h), 1u};
		copy_region.textureOffset                 = {upload_x, upload_y, 0};
		copy_region.textureSubresource.layerCount = 1u;
		copy_region.textureSubresource.baseLayer  = 0u;

		gpu::TextureUploadDesc upload_desc{};
		upload_desc.size          = upload_pitch * upload_h;
		upload_desc.uploadRegions = copy_region;

		std::vector<uint8> upload_data(upload_desc.size);
		for (int y = 0; y < upload_h; y++)
			memcpy(upload_data.data() + upload_pitch * y, tex->GetPixelsAt(upload_x, upload_y + y), upload_pitch);

		upload_desc.data = upload_data.data();

		const auto state_tracker{gpu::state_tracker_register(bd->uploadCtx, 1u)};
		gpu::upload_data_to_textures(bd->uploadCtx, backend_tex->texture, upload_desc, state_tracker);
		gpu::state_tracker_wait_for(bd->uploadCtx, state_tracker);

		tex->SetStatus(ImTextureStatus_OK);
	}

	if (tex->Status == ImTextureStatus_WantDestroy && tex->UnusedFrames >= (int) bd->maxFramesInFlight)
		ImGui_ImplToaster_DestroyTexture(tex);
}

static void ImGui_ImplToaster_CreateShaderModules()
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();

	constexpr Array c_shader_descs{
		gpu::ShaderDesc{
			.entryPointName = "main",
			.code = g_vertex_shader_bytecode,
			.codeSizeWords = sizeof(g_vertex_shader_bytecode) / sizeof(uint32),
			.nextStage = gpu::EShaderStageFlagBits::ePixel,
			.stage = gpu::EShaderStageFlagBits::eVertex,
			.noTaskShader = true
		},
		gpu::ShaderDesc{
			.entryPointName = "main",
			.code = g_fragment_shader_bytecode,
			.codeSizeWords = sizeof(g_fragment_shader_bytecode) / sizeof(uint32),
			.nextStage = gpu::EShaderStageFlagBits::eNone,
			.stage = gpu::EShaderStageFlagBits::ePixel,
			.noTaskShader = true
		}
	};

	// Vertex links to pixel shader
	gpu::shader_create_n(bd->gpuCtx, bd->shaders, c_shader_descs, true);
}

bool ImGui_ImplToaster_CreateDeviceObjects()
{
	ImGui_ImplToaster_Data *    bd = ImGui_ImplToaster_GetBackendData();
	ImGui_ImplToaster_InitInfo *v  = &bd->ToasterInitInfo;

	if (bd->TexSamplerLinearHeapSlot == UINT32_MAX)
	{
		gpu::SamplerDesc sampler_desc{};
		sampler_desc.minFilter     = gpu::EFilter::eLinear;
		sampler_desc.magFilter     = gpu::EFilter::eLinear;
		sampler_desc.mipmapMode    = gpu::ESamplerMipmapMode::eLinear;
		sampler_desc.addressModeU  = gpu::ESamplerAddressMode::eClampToEdge;
		sampler_desc.addressModeV  = gpu::ESamplerAddressMode::eClampToEdge;
		sampler_desc.addressModeW  = gpu::ESamplerAddressMode::eClampToEdge;
		sampler_desc.minLod        = -1000.0f;
		sampler_desc.maxLod        = 1000.0f;
		sampler_desc.maxAnisotropy = 1.0f;

		bd->TexSamplerLinearHeapSlot = gpu::sampler_descriptor_heap_alloc_sampler_slot(bd->gpuCtx, bd->samplerHeap);
		gpu::sampler_descriptor_heap_write_sampler(bd->gpuCtx, bd->samplerHeap, bd->TexSamplerLinearHeapSlot, sampler_desc);
	}

	ImGui_ImplToaster_CreateShaderModules();

	return true;
}

void ImGui_ImplToaster_DestroyDeviceObjects()
{
	ImGui_ImplToaster_Data *    bd = ImGui_ImplToaster_GetBackendData();
	ImGui_ImplToaster_InitInfo *v  = &bd->ToasterInitInfo;
	// ImGui_ImplToasterH_DestroyAllViewportsRenderBuffers(v->Device, v->Allocator);

	// Destroy all textures
	for (ImTextureData *tex: ImGui::GetPlatformIO().Textures)
		if (tex->RefCount == 1)
			ImGui_ImplToaster_DestroyTexture(tex);

	if (bd->TexSamplerLinearHeapSlot != UINT32_MAX)
		gpu::sampler_descriptor_heap_free_sampler_slot(bd->gpuCtx, bd->samplerHeap, bd->TexSamplerLinearHeapSlot);

	gpu::shader_destroy_n(bd->gpuCtx, bd->shaders);
}

bool ImGui_ImplToaster_Init(ImGui_ImplToaster_InitInfo &info)
{
	ImGuiIO &io = ImGui::GetIO();
	IMGUI_CHECKVERSION();
	IM_ASSERT(io.BackendRendererUserData == nullptr && "Already initialized a renderer backend!");

	// Setup backend capabilities flags
	auto *bd                   = IM_NEW(ImGui_ImplToaster_Data)();
	io.BackendRendererUserData = static_cast<void *>(bd);
	io.BackendRendererName     = "imgui_impl_toaster";
	io.BackendFlags            |= ImGuiBackendFlags_RendererHasVtxOffset; // We can honor the ImDrawCmd::VtxOffset field, allowing for large meshes.
	io.BackendFlags            |= ImGuiBackendFlags_RendererHasTextures;  // We can honor ImGuiPlatformIO::Textures[] requests during render.
	io.BackendFlags            |= ImGuiBackendFlags_RendererHasViewports; // We can create multi-viewports on the Renderer side (optional)

	bd->ToasterInitInfo = info;

	bd->gpuCtx    = info.gpuCtx;
	bd->uploadCtx = info.uploadCtx;
	bd->frameCtx  = info.frameCtx;

	bd->resourceHeap = info.resourceHeap;
	bd->samplerHeap  = info.samplerHeap;

	bd->maxFramesInFlight = gpu::frame_ctx_get_max_frames_in_flight(bd->frameCtx);

	if (!ImGui_ImplToaster_CreateDeviceObjects())
		IM_ASSERT(0 && "ImGui_ImplToaster_CreateDeviceObjects() failed!"); // <- Can't be hit yet.

	// Our render function expect RendererUserData to be storing the window render buffer we need (for the main viewport we won't use ->Window)
	ImGuiViewport *main_viewport    = ImGui::GetMainViewport();
	main_viewport->RendererUserData = IM_NEW(ImGui_ImplToaster_ViewportData)();

	ImGui_ImplToaster_InitMultiViewportSupport();

	return true;
}

void ImGui_ImplToaster_Shutdown()
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();
	IM_ASSERT(bd != nullptr && "No renderer backend to shutdown, or already shutdown?");
	ImGuiIO &        io          = ImGui::GetIO();
	ImGuiPlatformIO &platform_io = ImGui::GetPlatformIO();

	// First destroy objects in all viewports
	ImGui_ImplToaster_DestroyDeviceObjects();

	// Manually delete main viewport render data in-case we haven't initialized for viewports
	ImGuiViewport *main_viewport = ImGui::GetMainViewport();
	if (ImGui_ImplToaster_ViewportData *vd = (ImGui_ImplToaster_ViewportData *) main_viewport->RendererUserData)
		IM_DELETE(vd);
	main_viewport->RendererUserData = nullptr;

	ImGui_ImplToaster_ShutdownMultiViewportSupport();

	io.BackendRendererName     = nullptr;
	io.BackendRendererUserData = nullptr;
	io.BackendFlags            &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasViewports);
	platform_io.ClearRendererHandlers();
	IM_DELETE(bd);
}

void ImGui_ImplToaster_NewFrame()
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();
	IM_ASSERT(bd != nullptr && "Context or backend not initialized! Did you call ImGui_ImplToaster_Init()?");
	IM_UNUSED(bd);
}

uint32 ImGui_ImplToaster_AddTexture(gpu::TextureHandle p_texture)
{
	const ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();

	const uint32 heap_slot{gpu::resource_descriptor_heap_alloc_texture_slot(bd->gpuCtx, bd->resourceHeap)};
	gpu::resource_descriptor_heap_write_texture(bd->gpuCtx, bd->resourceHeap, heap_slot, p_texture, false);

	return heap_slot;
}

void ImGui_ImplToaster_RemoveTexture(uint32 p_texture_slot)
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();
	gpu::resource_descriptor_heap_free_texture_slot(bd->gpuCtx, bd->resourceHeap, p_texture_slot);
}

ImTextureID ImGui_ImplToaster_MakeTextureID(uint32 p_shader_read_heap_slot, uint32 p_sampler_heap_slot)
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();

	if (p_sampler_heap_slot == UINT32_MAX)
		p_sampler_heap_slot = bd->TexSamplerLinearHeapSlot;

	return (static_cast<ImTextureID>(p_shader_read_heap_slot) << 32ull) | static_cast<ImTextureID>(p_sampler_heap_slot);
}

uint32 ImGui_ImplToaster_GetTextureShaderReadHeapSlot(ImTextureID p_id)
{
	return static_cast<uint32>((p_id >> 32u) & 0xFFFFFFFFull);
}

uint32 ImGui_ImplToaster_GetTextureSamplerHeapSlot(ImTextureID p_id)
{
	return static_cast<uint32>(p_id & 0xFFFFFFFFull);
}

auto ImGui_ImplToaster_CreateWindow(ImGuiViewport *viewport) -> void
{
	ImGui_ImplToaster_Data *        bd = ImGui_ImplToaster_GetBackendData();
	ImGui_ImplToaster_ViewportData *vd = IM_NEW(ImGui_ImplToaster_ViewportData)();
	ImGui_ImplToasterH_Window *     wd = &vd->Window;

	wd->surface = gpu::surface_create(bd->gpuCtx, viewport->PlatformHandleRaw);

	viewport->RendererUserData = vd;

	wd->swapchain = gpu::swapchain_create(bd->gpuCtx, gpu::SwapchainDesc{
											  .surface = wd->surface,
											  .initialExtent = {static_cast<uint32>(viewport->Size.x), static_cast<uint32>(viewport->Size.y)},
											  .targetMinImageCount = 2u,
											  .maxFramerate = gpu::c_uncappedFramerate,
											  .lowLatencyEnable = false,
											  .targetPresentMode = gpu::EPresentMode::eImmediate
										  });

	wd->commandAllocators.resize(bd->maxFramesInFlight);
	wd->commandLists.resize(bd->maxFramesInFlight);
	for (uint32 i{0u}; i < bd->maxFramesInFlight; ++i)
	{
		wd->commandAllocators[i] = gpu::cmd_allocator_get_or_create(bd->gpuCtx, gpu::EQueueType::eGraphics);
		gpu::cmd_list_allocate_n(bd->gpuCtx, wd->commandAllocators[i], std::span<gpu::CommandListHandle>{&wd->commandLists[i], 1ull});
	}

	vd->WindowOwned = true;
}

auto ImGui_ImplToaster_DestroyWindow(ImGuiViewport *viewport) -> void
{
	ImGui_ImplToaster_Data *bd = ImGui_ImplToaster_GetBackendData();
	if (ImGui_ImplToaster_ViewportData *vd = (ImGui_ImplToaster_ViewportData *) viewport->RendererUserData)
	{
		ImGui_ImplToasterH_Window *wd = &vd->Window;
		if (vd->WindowOwned)
		{
			gpu::wait_queue_idle(bd->gpuCtx, gpu::EQueueType::eGraphics); // Wait for the commands lists to finish before destroying the allocators

			for (uint32 i{0u}; i < bd->maxFramesInFlight; ++i)
			{
				gpu::cmd_list_free(bd->gpuCtx, wd->commandAllocators[i], wd->commandLists[i]);
				gpu::cmd_allocator_destroy(bd->gpuCtx, wd->commandAllocators[i]);
			}

			gpu::swapchain_destroy(bd->gpuCtx, wd->swapchain);
			gpu::surface_destroy(bd->gpuCtx, wd->surface);
		}
		ImGui_ImplToaster_DestroyWindowRenderBuffers(&vd->RenderBuffers);
		IM_DELETE(vd);
	}
	viewport->RendererUserData = nullptr;
}

auto ImGui_ImplToaster_SetWindowSize(ImGuiViewport *viewport, ImVec2 size) -> void
{
	ImGui_ImplToaster_Data *bd{ImGui_ImplToaster_GetBackendData()};
	auto                    vd{static_cast<ImGui_ImplToaster_ViewportData *>(viewport->RendererUserData)};
	if (vd == nullptr)
		return;

	ImGui_ImplToasterH_Window *wd = &vd->Window;

	const math::UInt2 current_size{static_cast<uint32>(size.x), static_cast<uint32>(size.y)};
	if (current_size.x == 0u || current_size.y == 0u)
	{
		vd->SwapChainNeedRebuild = true;
		return;
	}

	if (!gpu::swapchain_resize(bd->gpuCtx, wd->swapchain, current_size))
	{
		vd->SwapChainNeedRebuild = true;
		return;
	}

	vd->SwapChainNeedRebuild = false;
}

auto ImGui_ImplToaster_RenderWindow(ImGuiViewport *viewport, void *render_arg) -> void
{
	IG_TST_PROFILE_SCP_N("ImGui_ImplToaster_RenderWindow");

	ImGui_ImplToaster_Data *bd{ImGui_ImplToaster_GetBackendData()};
	auto                    vd{static_cast<ImGui_ImplToaster_ViewportData *>(viewport->RendererUserData)};
	if (vd == nullptr)
		return;

	ImGui_ImplToasterH_Window *wd = &vd->Window;

	if (vd->SwapChainNeedRebuild)
	{
		const math::UInt2 current_size{static_cast<uint32>(viewport->Size.x), static_cast<uint32>(viewport->Size.y)};
		if (current_size.x == 0u || current_size.y == 0u)
		{
			vd->SwapChainNeedRebuild = true;
			return;
		}

		if (!gpu::swapchain_resize(bd->gpuCtx, wd->swapchain, current_size))
		{
			vd->SwapChainNeedRebuild = true;
			return;
		}

		vd->SwapChainNeedRebuild = false;
	}

	wd->currentTexture = gpu::swapchain_acquire_next_image(bd->gpuCtx, wd->swapchain);
	if (!wd->currentTexture)
	{
		vd->SwapChainNeedRebuild = true;
		return;
	}

	const uint32 frame_index{gpu::frame_ctx_get_frame_index(bd->frameCtx)};

	gpu::CommandListHandle &     cmd{wd->commandLists[frame_index]};
	gpu::CommandAllocatorHandle &cmd_allocator{wd->commandAllocators[frame_index]};

	gpu::cmd_allocator_reset(bd->gpuCtx, cmd_allocator);
	gpu::cmd_list_open(bd->gpuCtx, cmd);

	gpu::swapchain_insert_pre_render_resource_barrier(bd->gpuCtx, cmd, wd->currentTexture);

	const gpu::RenderingInfo rendering_info{
		.renderArea = gpu::swapchain_get_extent(bd->gpuCtx, wd->swapchain),
		.colourAttachments = {
			gpu::RenderingAttachmentInfo{
				.clearValue = gpu::ClearColourValue{1.0f, 0.0f, 1.0f, 1.0f},
				.renderTarget = wd->currentTexture,
				.resolveTarget = nullptr,
				.usageOp = gpu::EAttachmentUsageOP::eClearStore,
				.resolveMode = gpu::EAttachmentResolveMode::eNone
			}
		}
	};

	gpu::cmd_bind_resource_heap(bd->gpuCtx, cmd, bd->resourceHeap);
	gpu::cmd_bind_sampler_heap(bd->gpuCtx, cmd, bd->samplerHeap);

	gpu::cmd_begin_rendering(bd->gpuCtx, cmd, rendering_info);
	ImGui_ImplToaster_RenderDrawData(viewport->DrawData, cmd);
	gpu::cmd_end_rendering(bd->gpuCtx, cmd);

	bd->pendingViewportRenderPresents.push_back(viewport);
}

auto ImGui_ImplToaster_SwapBuffers(ImGuiViewport *vp, void *render_arg) -> void
{
}

void ImGui_ImplToaster_InitMultiViewportSupport()
{
	ImGuiPlatformIO &platform_io = ImGui::GetPlatformIO();
	if (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_PlatformHasViewports)
		IM_ASSERT(platform_io.Platform_CreateVkSurface != nullptr && "Platform needs to setup the CreateVkSurface handler.");
	platform_io.Renderer_CreateWindow  = ImGui_ImplToaster_CreateWindow;
	platform_io.Renderer_DestroyWindow = ImGui_ImplToaster_DestroyWindow;
	platform_io.Renderer_SetWindowSize = ImGui_ImplToaster_SetWindowSize;
	platform_io.Renderer_RenderWindow  = ImGui_ImplToaster_RenderWindow;
	platform_io.Renderer_SwapBuffers   = ImGui_ImplToaster_SwapBuffers;
}

void ImGui_ImplToaster_ShutdownMultiViewportSupport()
{
	ImGui::DestroyPlatformWindows();
}

void ImGui_ImplToaster_DestroyFrameRenderBuffers(ImGui_ImplToaster_FrameRenderBuffers *buffers)
{
	ImGui_ImplToaster_Data *bd{ImGui_ImplToaster_GetBackendData()};
	gpu::buffer_destroy(bd->gpuCtx, buffers->vertexBuffer);
	gpu::buffer_destroy(bd->gpuCtx, buffers->indexBuffer);
}

void ImGui_ImplToaster_DestroyWindowRenderBuffers(ImGui_ImplToaster_ToasterRenderBuffers *buffers)
{
	for (uint32_t n = 0; n < buffers->Count; n++)
		ImGui_ImplToaster_DestroyFrameRenderBuffers(&buffers->FrameRenderBuffers[n]);
	buffers->FrameRenderBuffers.clear();
	buffers->Index = 0;
	buffers->Count = 0;
}
#endif // #ifndef IMGUI_DISABLE
