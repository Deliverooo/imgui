#include <filesystem>
#include <iostream>
#include <toast_os/console.hpp>
#include <toast_os/entry_points.hpp>

#include <toast_gpu/api.hpp>
#include <toast_gpu/upload.hpp>

#include <toast_gpu/allocation.hpp>
#include <toast_gpu/frame.hpp>
#include <toast_kernel/window.hpp>
#include <toast_kernel/events/event.hpp>

using namespace toaster;

#include <backends/imgui_impl_toaster.h>
#include <backends/imgui_impl_glfw.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include <tracy/Tracy.hpp>
#define IG_PROFILE_SCP_N(__name) ZoneScopedN(__name)

TST_OS_WINMAIN()
{
	Allocator allocator{};
	allocator_create(allocator);

	os::OutputConsole output_console{};
	os::output_console_create(output_console, L"Toaster Test Output");

	struct Application;

	struct AppLayer
	{
		using InitFn     = void(*)(Application &, void *);
		using DestroyFn  = void(*)(Application &, void *);
		using OnRenderFn = void(*)(Application &, void *, gpu::CommandListHandle);
		using OnUpdateFn = void(*)(Application &, void *, float32);
		using OnEventFn  = void(*)(Application &, void *, knl::Event &);

		InitFn     initFn{nullptr};
		DestroyFn  destroyFn{nullptr};
		OnRenderFn onRenderFn{nullptr};
		OnUpdateFn onUpdateFn{nullptr};
		OnEventFn  onEventFn{nullptr};

		void *userData{nullptr}; // This could be a stack of heap pointer, as it is managed by the end-user
	};

	static constexpr uint32 c_max_frames_in_flight{3u};

	struct Application
	{
		gpu::GPUContext *                 gpuCtx{nullptr};
		gpu::FrameContext *               frameCtx{nullptr};
		gpu::AllocationContext *          allocCtx{nullptr};
		gpu::UploadContext *              uploadCtx{nullptr};
		gpu::ResourceDescriptorHeapHandle resourceHeap{nullptr};
		gpu::SamplerDescriptorHeapHandle  samplerHeap{nullptr};

		knl::Window window;

		Array<AppLayer, 1u> layers;

		uint32  frameIndex{0u};
		uint32  maxFramesInFlight{c_max_frames_in_flight};
		float32 deltaTime{0.0f};
		uint32  fps{0u};
	};

	Application app;

	{
		// Create the GPU contexts
		gpu::GPUContextDesc gpu_ctx_desc{};
		gpu_ctx_desc.enableDebugInfo = false;
		gpu_ctx_desc.usingSwapchain  = true;

		gpu_ctx_desc.maxConcurrentSwapchainWorkloads = c_max_frames_in_flight;
		app.gpuCtx                                   = gpu::gpu_ctx_create(gpu_ctx_desc);
		app.frameCtx                                 = gpu::frame_ctx_create(app.gpuCtx, gpu::FrameContextDesc{.maxFramesInFlight = c_max_frames_in_flight});
		app.allocCtx                                 = gpu::allocation_ctx_create();
		app.uploadCtx                                = gpu::upload_ctx_create(app.gpuCtx, app.allocCtx, gpu::UploadContextDesc{.maxAllocationCommandLists = 2u});

		app.resourceHeap = gpu::resource_descriptor_heap_create(app.gpuCtx, {128u, 128u});
		app.samplerHeap  = gpu::sampler_descriptor_heap_create(app.gpuCtx, {8u});

		knl::window_init_api();

		knl::WindowDesc window_desc{};
		window_desc.title          = "Toaster Test";
		window_desc.size           = {1920u, 1080u};
		window_desc.startMaximized = false;
		knl::window_create(app.window, app.gpuCtx, window_desc);

		knl::window_set_event_callback_user_data(app.window, &app);
		knl::window_set_event_callback(app.window, +[](knl::Event &p_event, void *p_user_data) -> void
		{
			for (const auto app{static_cast<Application *>(p_user_data)}; const auto &layer: app->layers)
			{
				if (p_event.isHandled())
					continue;

				if (layer.onEventFn)
					layer.onEventFn(*app, layer.userData, p_event);
			}
		});

		struct RenderTexture
		{
			gpu::TextureHandle      texture{nullptr};
			gpu::StateTrackerHandle stateTracker{nullptr};
			uint32                  shaderReadHeapSlot;
		};

		struct TestLayer
		{
		};

		TestLayer test_layer{};

		AppLayer &app_layer{app.layers[0u]};
		app_layer.userData = &test_layer;
		app_layer.initFn   = +[](Application &p_app, void *p_layer) mutable -> void
		{
			auto layer{static_cast<TestLayer *>(p_layer)};
		};
		app_layer.destroyFn = +[](Application &p_app, void *p_layer) mutable -> void
		{
		};
		app_layer.onUpdateFn = +[](Application &p_app, void *p_layer, float32 p_dt) mutable -> void
		{
		};
		app_layer.onRenderFn = +[](Application &p_app, void *p_layer, gpu::CommandListHandle p_cmd) mutable -> void
		{
			IG_PROFILE_SCP_N("app_layer.onRenderFn");

			const gpu::TextureHandle swapchain_target{p_app.window.currentTexture};

			gpu::cmd_bind_resource_heap(p_app.gpuCtx, p_cmd, p_app.resourceHeap);
			gpu::cmd_bind_sampler_heap(p_app.gpuCtx, p_cmd, p_app.samplerHeap);

			ImGui_ImplToaster_NewFrame();
			ImGui_ImplGlfw_NewFrame();
			ImGui::NewFrame();

			ImGui::ShowDemoWindow();

			ImGui::Begin("Test");

			ImGui::Text("FPS: %d", p_app.fps);

			ImGui::End();

			ImGui::Render();

			const gpu::RenderingInfo rendering_info{
				.renderArea = knl::window_get_rendering_area_size(p_app.window),
				.colourAttachments = {
					gpu::RenderingAttachmentInfo{
						.clearValue = gpu::ClearColourValue{1.0f, 0.0f, 1.0f, 1.0f},
						.renderTarget = swapchain_target,
						.resolveTarget = nullptr,
						.usageOp = gpu::EAttachmentUsageOP::eClearStore,
						.resolveMode = gpu::EAttachmentResolveMode::eNone
					}
				}
			};

			gpu::cmd_begin_rendering(p_app.gpuCtx, p_cmd, rendering_info);
			ImGui_ImplToaster_RenderDrawData(ImGui::GetDrawData(), p_cmd);
			gpu::cmd_end_rendering(p_app.gpuCtx, p_cmd);
		};

		ImGui::SetAllocatorFunctions([](uint64 p_size, void *) -> void *
									 {
										 return TST_MALLOC(p_size);
									 }, [](void *p_ptr, void *) -> void
									 {
										 TST_FREE(p_ptr);
									 });

		(void) ImGui::CreateContext();
		ImGui_ImplToaster_InitInfo imgui_toaster_init_info{
			.gpuCtx = app.gpuCtx,
			.frameCtx = app.frameCtx,
			.uploadCtx = app.uploadCtx,
			.resourceHeap = app.resourceHeap,
			.samplerHeap = app.samplerHeap,
		};
		ImGui_ImplToaster_Init(imgui_toaster_init_info);
		ImGui_ImplGlfw_InitForVulkan(app.window.window, true);

		auto &io{ImGui::GetIO()};
		io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;

		app.layers[0u].initFn(app, app.layers[0u].userData);
		Vector<gpu::CommandAllocatorHandle> command_allocators(app.maxFramesInFlight);
		Vector<gpu::CommandListHandle>      command_lists(app.maxFramesInFlight);
		for (uint32 i{0u}; i < app.maxFramesInFlight; ++i)
		{
			command_allocators[i] = gpu::cmd_allocator_get_or_create(app.gpuCtx, gpu::EQueueType::eGraphics);
			gpu::cmd_list_allocate_n(app.gpuCtx, command_allocators[i], std::span<gpu::CommandListHandle>{&command_lists[i], 1ull});
		}
		auto last_time{std::chrono::steady_clock::now()};

		knl::window_set_max_framerate(app.window, gpu::c_uncappedFramerate);

		float64 accumulator{0.0};
		uint64  frame_count{0ull};

		while (true)
		{
			{
				IG_PROFILE_SCP_N("swapchain_wait_for_framerate");

				gpu::swapchain_wait_for_framerate(app.gpuCtx, app.window.swapchain); // vkLatencySleepNV + vkWaitSemaphores
				gpu::swapchain_set_frame_marker(app.gpuCtx, app.window.swapchain, gpu::EFrameMarker::eInputSample);
			}
			if (!knl::window_process_messages(app.window)) // glfwPollEvents. returns !glfwWindowShouldClose(...);
				break;

			if (!knl::window_check_for_resize(app.window))
				continue;

			gpu::poll_uploads(app.uploadCtx);
			gpu::begin_frame(app.frameCtx, app.frameIndex);
			auto                           current_time{std::chrono::steady_clock::now()};
			std::chrono::duration<float64> elapsed{current_time - last_time};
			app.deltaTime = static_cast<float32>(elapsed.count());
			last_time     = current_time;

			accumulator += elapsed.count();
			++frame_count;

			if (accumulator >= 0.5)
			{
				app.fps     = static_cast<uint32>(static_cast<float64>(frame_count) / accumulator);
				frame_count = 0ull;
				accumulator = 0.0;
			}

			if (!knl::window_begin_frame(app.window)) // Attempts to acquire the image
			{
				TST_LOG_WARN("Failed to acquire swapchain image. Skipping frame...");
				continue;
			}

			gpu::CommandListHandle &cmd{command_lists[app.frameIndex]};
			gpu::cmd_allocator_reset(app.gpuCtx, command_allocators[app.frameIndex]);
			gpu::cmd_list_open(app.gpuCtx, cmd);

			gpu::swapchain_insert_pre_render_resource_barrier(app.gpuCtx, cmd, app.window.currentTexture);

			if (!knl::window_is_minimised(app.window))
			{
				gpu::swapchain_set_frame_marker(app.gpuCtx, app.window.swapchain, gpu::EFrameMarker::eSimulationStart);
				for (auto &layer: app.layers)
				{
					if (layer.onUpdateFn)
						layer.onUpdateFn(app, layer.userData, app.deltaTime);
				}
				gpu::swapchain_set_frame_marker(app.gpuCtx, app.window.swapchain, gpu::EFrameMarker::eSimulationEnd);
			}
			gpu::swapchain_set_frame_marker(app.gpuCtx, app.window.swapchain, gpu::EFrameMarker::eRendersubmitStart);
			if (!knl::window_is_minimised(app.window))
			{
				for (auto &layer: app.layers)
				{
					if (layer.onRenderFn)
						layer.onRenderFn(app, layer.userData, cmd);
				}
			}

			gpu::swapchain_set_frame_marker(app.gpuCtx, app.window.swapchain, gpu::EFrameMarker::eRendersubmitEnd);
			gpu::swapchain_set_frame_marker(app.gpuCtx, app.window.swapchain, gpu::EFrameMarker::ePresentStart);

			{
				IG_PROFILE_SCP_N("Submit and present main viewport");
				knl::window_submit_and_present(app.window, app.frameCtx, cmd); // also updates the input states
			}
			gpu::swapchain_set_frame_marker(app.gpuCtx, app.window.swapchain, gpu::EFrameMarker::ePresentEnd);

			{
				if (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
				{
					{
						IG_PROFILE_SCP_N("Render viewports");

						ImGui::UpdatePlatformWindows();
						ImGui::RenderPlatformWindowsDefault();
					}

					{
						IG_PROFILE_SCP_N("Submit viewports");
						ImGui_ImplToaster_UpdateViewports();
					}
				}
			}

			app.frameIndex = (app.frameIndex + 1u) % app.maxFramesInFlight;
		}

		gpu::wait_queue_idle(app.gpuCtx, gpu::EQueueType::eGraphics); // Wait for the commands lists to finish before destroying the allocators

		for (uint32 i{0u}; i < c_max_frames_in_flight; ++i)
		{
			gpu::cmd_list_free(app.gpuCtx, command_allocators[i], command_lists[i]);
			gpu::cmd_allocator_destroy(app.gpuCtx, command_allocators[i]);
		}

		for (auto &alloc: command_allocators)
			gpu::cmd_allocator_destroy(app.gpuCtx, alloc);

		gpu::wait_idle(app.gpuCtx);
		gpu::poll_uploads(app.uploadCtx);

		for (const auto &layer: app.layers)
		{
			if (layer.destroyFn)
				layer.destroyFn(app, layer.userData);
		}

		ImGui_ImplToaster_Shutdown();
		ImGui_ImplGlfw_Shutdown();
		ImGui::DestroyContext();

		knl::window_destroy(app.window);
		gpu::upload_ctx_destroy(app.uploadCtx);
		gpu::frame_ctx_destroy(app.frameCtx);
		gpu::allocation_ctx_destroy(app.allocCtx);
		gpu::gpu_ctx_destroy(app.gpuCtx);
	}

	knl::window_shutdown_api();

	os::output_console_destroy(output_console);

	allocator_destroy(allocator);

	return 0;
}
