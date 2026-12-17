#include <render/renderer.hpp>
#include <render/commandqueue.hpp>
#include <system/eventMarker.hpp>
#include <system/eventProf.hpp>
#include <render/pipelinestate.hpp>
#include <render/shader.hpp>
#include <render/rootsignature.hpp>
#include <render/transform.hpp>
#include <render/camera.hpp>
#include <render/mesh.hpp>
#include <render/framebuffer.hpp>
#include <render/hzb.hpp>
#include <render/render_debug.hpp>
#include <render/cull_debug.hpp>
#include <world/world.hpp>
#include <render/shader_defines.hpp>

#include <system/logger.hpp>
#include <system/window.hpp>
#include <system/gui.hpp>

#include <d3dx12.h>
#include <DirectXMath.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <tuple>

//TODO
uint vsync = 0;

uint frameIndex = 0;

renderer e_globRenderer;
renderBuf e_globGPUBuffer;

namespace renderGuiSetting
{
	struct AOConstants
	{
		float s = 1.0f;
		float k = 1.0f;
		float R = 0.5f;
		int num = 10;
	};

	struct NoiseConstants
	{
		uint octaves = 2;
		float zConsts = 1.0f;
	};

	struct guiSetting
	{
		uint features = 0;
		uint debugDraw = 0;
		bool AABBDraw = false;
	};

	guiSetting guiDebug;
	AOConstants aoConstants;
	NoiseConstants noiseConstants;
	float terrainConstants = 500.0f;

	bool ssaoEnabled = true;
	bool hzbCullEnabled = true;
	bool dagNodeHzbEnabled = true;
	int traverseSeedDepth = static_cast<int>(traversal::DEFAULT_SEED_DEPTH);
	int traverseGroups = static_cast<int>(traversal::DEFAULT_GROUPS);
	int traverseNodeBatch = static_cast<int>(traversal::DEFAULT_NODE_BATCH);
	int traverseClusterBatch = static_cast<int>(traversal::DEFAULT_CLUSTER_BATCH);
	bool clusterCullEnabled = true;
	bool triCullEnabled = true;
#if ENGINE_USE_MS
	bool meshShaderPath = false;
#endif // ENGINE_USE_MS
	float dagPixelError = DAG_DEFAULT_PIXEL_ERROR;
}

namespace
{
	constexpr uint CLUSTER_SIZE_DRAW_ARGS_BYTE_OFFSET = cullslots::CLUSTER_SIZE_DRAW_ARGS_SLOT * sizeof(uint);
	constexpr uint CLUSTER_SIZE_RASTER_DISPATCH_ARGS_BYTE_OFFSET = cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT * sizeof(uint);

	static_assert(traversal::RASTER_MAX_GROUPS == D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION, "visible clusters are clamped to one dispatch dimension");

#if ENGINE_USE_MS
	static_assert(traversal::RASTER_MAX_GROUPS <= MESH_DISPATCH_MAX_GROUPS_PER_DIMENSION, "visible clusters are clamped to one DispatchMesh dimension");
	static_assert(traversal::RASTER_MAX_GROUPS <= MESH_DISPATCH_MAX_GROUPS_TOTAL, "visible clusters are clamped to the DispatchMesh total group limit");
	static_assert(sizeof(D3D12_DISPATCH_MESH_ARGUMENTS) == 3 * sizeof(uint), "DispatchMesh arguments are read from three consecutive cluster-size slots");
	static_assert(cullslots::CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT == cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT + 1, "DispatchMesh Y and Z follow the group count slot");

	std::string loadedD3D12CorePath()
	{
		const HMODULE coreModule = GetModuleHandleW(L"D3D12Core.dll");
		if (coreModule == nullptr)
		{
			return "<not loaded>";
		}

		wchar_t pathBuffer[MAX_PATH] = {};
		const DWORD pathLength = GetModuleFileNameW(coreModule, pathBuffer, MAX_PATH);
		if (pathLength == 0 || pathLength >= MAX_PATH)
		{
			return "<unknown>";
		}

		const int byteCount = WideCharToMultiByte(CP_UTF8, 0, pathBuffer, static_cast<int>(pathLength), nullptr, 0, nullptr, nullptr);
		if (byteCount <= 0)
		{
			return "<unknown>";
		}

		std::string utf8Path(static_cast<size_t>(byteCount), '\0');
		WideCharToMultiByte(CP_UTF8, 0, pathBuffer, static_cast<int>(pathLength), utf8Path.data(), byteCount, nullptr, nullptr);
		return utf8Path;
	}
#endif // ENGINE_USE_MS

	struct traversalParams
	{
		uint seedDepth = 0;
		uint groups = 0;
		uint nodeBatch = 0;
		uint clusterBatch = 0;
		uint nodeCapacity = 0;
		uint clusterCapacity = 0;
		uint deferredCapacity = 0;
		uint visibleCapacity = 0;
	};

	traversalParams resolveTraversalParams()
	{
		traversalParams params;
		params.seedDepth = static_cast<uint>((std::max)(renderGuiSetting::traverseSeedDepth, 0));
		params.groups = static_cast<uint>((std::max)(renderGuiSetting::traverseGroups, 0));
		params.nodeBatch = static_cast<uint>((std::max)(renderGuiSetting::traverseNodeBatch, 0));
		params.clusterBatch = static_cast<uint>((std::max)(renderGuiSetting::traverseClusterBatch, 0));
		params.nodeCapacity = traversal::NODE_QUEUE_CAPACITY;
		params.clusterCapacity = traversal::CLUSTER_QUEUE_CAPACITY;
		params.deferredCapacity = traversal::DEFERRED_CAPACITY;
		params.visibleCapacity = traversal::RASTER_MAX_GROUPS;
#if ENGINE_DEBUG_CULLTEST
		const culldebug::switches& activeSwitches = culldebug::getSwitches();
		if (activeSwitches.overrideTraversal)
		{
			params.seedDepth = activeSwitches.seedDepth;
			params.groups = activeSwitches.groups;
			params.nodeBatch = activeSwitches.nodeBatch;
			params.clusterBatch = activeSwitches.clusterBatch;
		}
		params.nodeCapacity = culldebug::capacityFor(activeSwitches.nodeQueueCapacity, traversal::NODE_QUEUE_CAPACITY);
		params.clusterCapacity = culldebug::capacityFor(activeSwitches.clusterQueueCapacity, traversal::CLUSTER_QUEUE_CAPACITY);
		params.deferredCapacity = culldebug::capacityFor(activeSwitches.deferredCapacity, traversal::DEFERRED_CAPACITY);
		params.visibleCapacity = culldebug::capacityFor(activeSwitches.visibleCapacity, traversal::RASTER_MAX_GROUPS);
#endif // #if ENGINE_DEBUG_CULLTEST
		params.seedDepth = (std::min)(params.seedDepth, traversal::MAX_SEED_DEPTH);
		params.groups = std::clamp(params.groups, 1u, traversal::MAX_GROUPS);
		params.nodeBatch = std::clamp(params.nodeBatch, 1u, traversal::MAX_BATCH);
		params.clusterBatch = std::clamp(params.clusterBatch, 1u, traversal::MAX_BATCH);

		TC_ASSERT(params.seedDepth <= traversal::MAX_SEED_DEPTH);
		TC_ASSERT(params.groups >= 1 && params.groups <= traversal::MAX_GROUPS);
		TC_ASSERT(params.nodeBatch >= 1 && params.nodeBatch <= traversal::MAX_BATCH);
		TC_ASSERT(params.clusterBatch >= 1 && params.clusterBatch <= traversal::MAX_BATCH);
		TC_ASSERT(params.nodeCapacity <= traversal::NODE_QUEUE_CAPACITY);
		TC_ASSERT(params.clusterCapacity <= traversal::CLUSTER_QUEUE_CAPACITY);
		TC_ASSERT(params.deferredCapacity <= traversal::DEFERRED_CAPACITY);
		TC_ASSERT(params.visibleCapacity <= traversal::RASTER_MAX_GROUPS);
		return params;
	}

	void sendTraverseConsts(const traversalParams& params, bool nodeHzbEnable)
	{
		uint consts[traversal::TRAVERSE_CONSTS_DWORDS] =
		{
			params.seedDepth,
			params.nodeBatch,
			params.clusterBatch,
			nodeHzbEnable ? 1u : 0u,
			params.nodeCapacity,
			params.clusterCapacity,
			params.deferredCapacity,
			params.visibleCapacity,
		};
		render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_TRAVERSE, traversal::TRAVERSE_CONSTS_DWORDS, consts);
	}

#if ENGINE_DEBUG_STATS
	struct traversalEndState
	{
		std::array<uint, traversal::HEADER_DWORDS> header{};
		uint p1ClusterDropped = 0;
		uint p2ClusterDropped = 0;
		uint p2NodeDropped = 0;
		uint deferListFull = 0;
		uint p1Survivors = 0;
		uint p2Survivors = 0;
		uint iterationCapHits = 0;
	};

	uint traversalHeaderWord(const traversalEndState& state, uint byteOffset)
	{
		TC_ASSERT(byteOffset < traversal::HEADER_BYTES);
		return state.header[byteOffset / sizeof(uint)];
	}

	void checkClusterQueueDrained(uint pass, uint write, uint read, uint dropped, uint capacity)
	{
		const uint stored = (std::min)(write, capacity);
		TC_CONDITION(read >= stored, std::format("[Traverse] pass{} cluster queue not drained: read={} write={} capacity={}", pass, read, write, capacity).c_str());
		TC_CONDITION(dropped == write - stored, std::format("[Traverse] pass{} cluster drop count mismatch: dropped={} write={} capacity={}", pass, dropped, write, capacity).c_str());
	}

	void checkTraversalInvariants(const traversalEndState& state, const traversalParams& params)
	{
		if (state.iterationCapHits != 0)
		{
			return;
		}

		const uint pending = traversalHeaderWord(state, traversal::HDR_NODE_PENDING);
		const uint nodeWrite = traversalHeaderWord(state, traversal::HDR_NODE_WRITE);
		const uint nodeRead = traversalHeaderWord(state, traversal::HDR_NODE_READ);
		const uint nodeStored = (std::min)(nodeWrite, params.nodeCapacity);
		TC_CONDITION(pending == 0, std::format("[Traverse] node entries still pending at end of frame: pending={}", pending).c_str());
		TC_CONDITION(nodeRead >= nodeStored, std::format("[Traverse] node queue not drained: read={} write={} capacity={}", nodeRead, nodeWrite, params.nodeCapacity).c_str());
		TC_CONDITION(state.p2NodeDropped == nodeWrite - nodeStored, std::format("[Traverse] node drop count mismatch: dropped={} write={} capacity={}", state.p2NodeDropped, nodeWrite, params.nodeCapacity).c_str());

		checkClusterQueueDrained(1, traversalHeaderWord(state, traversal::HDR_P1_CLUSTER_WRITE), traversalHeaderWord(state, traversal::HDR_P1_CLUSTER_READ), state.p1ClusterDropped, params.clusterCapacity);
		checkClusterQueueDrained(2, traversalHeaderWord(state, traversal::HDR_P2_CLUSTER_WRITE), traversalHeaderWord(state, traversal::HDR_P2_CLUSTER_READ), state.p2ClusterDropped, params.clusterCapacity);

		const uint deferred = traversalHeaderWord(state, traversal::HDR_DEFERRED_COUNT);
		TC_CONDITION(state.deferListFull == deferred - (std::min)(deferred, params.deferredCapacity), std::format("[Traverse] deferred list drop count mismatch: full={} deferred={} capacity={}", state.deferListFull, deferred, params.deferredCapacity).c_str());

		TC_CONDITION(state.p1Survivors <= params.visibleCapacity, std::format("[Traverse] pass1 survivors {} exceed the visible capacity {}", state.p1Survivors, params.visibleCapacity).c_str());
		TC_CONDITION(state.p2Survivors <= params.visibleCapacity, std::format("[Traverse] pass2 survivors {} exceed the visible capacity {}", state.p2Survivors, params.visibleCapacity).c_str());
	}
#endif // #if ENGINE_DEBUG_STATS

	float dagNodeHzbRate(uint hzbEvents, uint nodesTested)
	{
		if (nodesTested == 0)
		{
			return 0.0f;
		}
		return static_cast<float>(hzbEvents) / static_cast<float>(nodesTested);
	}

	float itemsPerIteration(uint items, uint iterations)
	{
		if (iterations == 0)
		{
			return 0.0f;
		}
		return static_cast<float>(items) / static_cast<float>(iterations);
	}

#if ENGINE_DEBUG_CULLTEST
	constexpr uint alignCullTestReadback(uint offset)
	{
		return (offset + 255u) & ~255u;
	}

	constexpr uint CULLTEST_CLUSTER_SIZE_BYTES = cullslots::CLUSTER_SIZE_SLOT_COUNT * sizeof(uint);
	constexpr uint CULLTEST_STATS_BYTES = cullslots::DEBUG_STATS_SLOT_COUNT * sizeof(uint);
	constexpr uint CULLTEST_CLUSTER_QUEUE_BYTES = traversal::CLUSTER_QUEUE_CAPACITY * sizeof(uint);
	constexpr uint CULLTEST_DEFERRED_BYTES = traversal::DEFERRED_CAPACITY * sizeof(uint);
	constexpr uint CULLTEST_CLUSTER_SIZE_OFFSET = 0;
	constexpr uint CULLTEST_STATS_OFFSET = alignCullTestReadback(CULLTEST_CLUSTER_SIZE_OFFSET + CULLTEST_CLUSTER_SIZE_BYTES);
	constexpr uint CULLTEST_INSTLIST_OFFSET = alignCullTestReadback(CULLTEST_STATS_OFFSET + CULLTEST_STATS_BYTES);
	constexpr uint CULLTEST_HEADER_OFFSET = alignCullTestReadback(CULLTEST_INSTLIST_OFFSET + instlist::INSTLIST_BYTES);
	constexpr uint CULLTEST_P1_QUEUE_OFFSET = alignCullTestReadback(CULLTEST_HEADER_OFFSET + traversal::HEADER_BYTES);
	constexpr uint CULLTEST_P2_QUEUE_OFFSET = alignCullTestReadback(CULLTEST_P1_QUEUE_OFFSET + CULLTEST_CLUSTER_QUEUE_BYTES);
	constexpr uint CULLTEST_DEFERRED_OFFSET = alignCullTestReadback(CULLTEST_P2_QUEUE_OFFSET + CULLTEST_CLUSTER_QUEUE_BYTES);
	constexpr uint CULLTEST_CAPTURE_OFFSET = alignCullTestReadback(CULLTEST_DEFERRED_OFFSET + CULLTEST_DEFERRED_BYTES);
	constexpr uint CULLTEST_READBACK_BYTES = CULLTEST_CAPTURE_OFFSET + culltestcapture::BYTES;

	static_assert(sizeof(std::array<uint, 3>) == culltestcapture::ENTRY_BYTES, "capture entries are read back as packed uint3 triples");
	static_assert(culltestcapture::POST_COUNT_OFFSET == culltestcapture::MAIN_COUNT_OFFSET + sizeof(uint), "main and post capture counts are read back as one uint2");
	static_assert(std::tuple_size_v<decltype(culldebug::frameCapture::clusterSize)> == cullslots::CLUSTER_SIZE_SLOT_COUNT, "clusterSize mirrors localClusterSizeBuffer");
	static_assert(std::tuple_size_v<decltype(culldebug::frameCapture::stats)> == cullslots::DEBUG_STATS_SLOT_COUNT, "stats mirrors debugStatsBuffer");
	static_assert(std::tuple_size_v<decltype(culldebug::frameCapture::traversalHeader)> == traversal::HEADER_DWORDS, "traversalHeader mirrors the traversal buffer header");

	void copyBufferForReadback(ID3D12GraphicsCommandList* cmdList, buffer* readback, uint readbackOffset, buffer* source, uint sourceOffset, uint byteCount)
	{
		const CD3DX12_RESOURCE_BARRIER toCopySource = CD3DX12_RESOURCE_BARRIER::Transition(
			source->getResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
		cmdList->ResourceBarrier(1, &toCopySource);

		cmdList->CopyBufferRegion(readback->getResource(), readbackOffset, source->getResource(), sourceOffset, byteCount);

		const CD3DX12_RESOURCE_BARRIER toCommon = CD3DX12_RESOURCE_BARRIER::Transition(
			source->getResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
		cmdList->ResourceBarrier(1, &toCommon);
	}

	void copyUintList(std::vector<uint>& out, const unsigned char* source, uint count)
	{
		out.resize(count);
		if (count > 0)
		{
			memcpy(out.data(), source, static_cast<size_t>(count) * sizeof(uint));
		}
	}

	void copyTripleList(std::vector<std::array<uint, 3>>& out, const unsigned char* source, uint count)
	{
		out.resize(count);
		if (count > 0)
		{
			memcpy(out.data(), source, static_cast<size_t>(count) * culltestcapture::ENTRY_BYTES);
		}
	}
#endif // #if ENGINE_DEBUG_CULLTEST

#if defined(_DEBUG)
	const char* debugLayerSeverityName(D3D12_MESSAGE_SEVERITY severity)
	{
		switch (severity)
		{
		case D3D12_MESSAGE_SEVERITY_CORRUPTION:
			return "CORRUPTION";
		case D3D12_MESSAGE_SEVERITY_ERROR:
			return "ERROR";
		case D3D12_MESSAGE_SEVERITY_WARNING:
			return "WARNING";
		case D3D12_MESSAGE_SEVERITY_INFO:
			return "INFO";
		case D3D12_MESSAGE_SEVERITY_MESSAGE:
			return "MESSAGE";
		}
		return "UNKNOWN";
	}

	void drainDebugLayerMessages(ID3D12Device* device)
	{
		TC_ASSERT(device != nullptr);
		Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;
		if (device == nullptr || FAILED(device->QueryInterface(IID_PPV_ARGS(&infoQueue))))
		{
			return;
		}

		const UINT64 messageCount = infoQueue->GetNumStoredMessages();
		for (UINT64 i = 0; i < messageCount; ++i)
		{
			SIZE_T messageBytes = 0;
			if (FAILED(infoQueue->GetMessage(i, nullptr, &messageBytes)) || messageBytes == 0)
			{
				continue;
			}

			std::vector<unsigned char> storage(messageBytes);
			D3D12_MESSAGE* message = std::bit_cast<D3D12_MESSAGE*>(storage.data());
			if (FAILED(infoQueue->GetMessage(i, message, &messageBytes)))
			{
				continue;
			}

			TC_LOG_ERROR(std::format("[D3D12] {} {} {}", debugLayerSeverityName(message->Severity), static_cast<int>(message->ID), message->pDescription).c_str());
		}
		infoQueue->ClearStoredMessages();
	}
#endif // #if defined(_DEBUG)

	float dagErrorThreshold()
	{
		const uint height = e_globWindow.height();
		const camera* mainCam = e_globWorld.getMainCam();
		if (mainCam == nullptr || height == 0 || !(renderGuiSetting::dagPixelError >= 0.0f))
		{
			return 0.0f;
		}
		return renderGuiSetting::dagPixelError * 2.0f * std::tan(mainCam->getFovYRadians() * 0.5f) / static_cast<float>(height);
	}
}

void bindglobalBuffers()
{
//	descriptor* clustersizeUAV = localClusterSizeBuffer->getDesc(buf::GBF_UAV);
//	descriptor* meshInfoBufferSRV = ubManager->meshInfoBuffer->getDesc(buf::GBF_SRV);
//	descriptor* lodInfoBufferSRV = ubManager->lodInfoBuffer->getDesc(buf::GBF_SRV);
//	descriptor* vertexIDBufferSRV = ubManager->vertexIDBuffer->getDesc(buf::GBF_SRV);
//	descriptor* vertexIDBufferUAV = ubManager->vertexIDBuffer->getDesc(buf::GBF_UAV);
//	descriptor* clusterBoundBufferSRV = ubManager->clusterBoundBuffer->getDesc(buf::GBF_SRV);
//	descriptor* viewInfoBufferSRV = viewInfoBuffer->getDesc(buf::GBF_SRV);
//#if	ENGINE_DEBUG_BUFFER
//	descriptor* outDebugBufferUAV = outDebugBuffer->getDesc(buf::GBF_UAV);
//#endif // #if ENGINE_DEBUG_BUFFER
//	descriptor* unifiedVertexBufferSRV = ubManager->unifiedVertexBuffer->getDesc(buf::GBF_SRV);
//	descriptor* camDesc = e_globWorld.getMainCam()->getDesc();
//
//	render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
}

bool initGui()
{
	//setting up gui
	descriptorheap* descriptorHeap = render::getHeap(render::DESCRIPTORHEAP_BUFFER);
	//buffer type does not matter
	const descriptor fontDesc = descriptorHeap->requestdescriptor(buf::BUFFER_IMAGE_TYPE, nullptr, nullptr);
	gui::init(e_globWindow.getWindow(), e_globRenderer.device.Get(), descriptorHeap->getHeap(), fontDesc);

	return true;
}

bool renderer::init(Microsoft::WRL::ComPtr<IDXGIFactory4> dxFactory, const Microsoft::WRL::ComPtr<IDXGIAdapter1>& adapter)
{
	factory = std::move(dxFactory);

	TC_CONDITIONB(createDevice(factory, adapter) == true, "Failed to create device");

#if ENGINE_DEBUG_RESOURCEVIEW
	if (adapter != nullptr)
	{
		const HRESULT adapterResult = adapter.As(&adapter3);
		TC_CONDITIONB(SUCCEEDED(adapterResult), "Failed to query IDXGIAdapter3");
	}
#endif // ENGINE_DEBUG_RESOURCEVIEW
	TC_INIT(shaders::loadResources());
	TC_INIT(render::initPSO());
	TC_INIT(render::allocateCmdQueue());
	TC_CONDITIONB(createSwapChain() == true, "Failed to create swapchain");
	TC_INIT(render::initDescHeap());
	e_globBufAllocator.init();
#if ENGINE_DEBUG_GPUPROF
	TC_INIT(prof::initGPUProf());
#endif // ENGINE_DEBUG_GPUPROF
	uploadBuffer = e_globBufAllocator.alloc(nullptr, COPYING_GPU_BUFFER_SIZE, 1, 0, buf::RESOURCE_UPLOAD);
	ubManager = new render::UBManager();
	TC_INIT(ubManager->init());
	TC_INIT(buf::loadResources());
	TC_INIT(createFrameResources());
	TC_INIT(msh::loadResources());

	TC_INIT(initGui());

	for (uint i = 0; i < 3; ++i)
	{
		ssaoTex[i] = e_globBufAllocator.alloc(nullptr, 0, 1, buf::GBF_SRV | buf::GBF_UAV, buf::RESOURCE_TEXTURE, DXGI_FORMAT_R32_FLOAT, e_globWindow.width(), e_globWindow.height());
	}

	commandBuffer = e_globBufAllocator.alloc(nullptr, (MAX_OBJECTS * 2 + 1) * sizeof(uint) * 5, 1, buf::GBF_UAV | buf::GBF_CBV, 0);
	objectConstBuffer = e_globBufAllocator.alloc(nullptr, consts::CONST_OBJ_SIZE * 256, 1, buf::GBF_CBV, 0);
	localClusterSizeBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * cullslots::CLUSTER_SIZE_SLOT_COUNT, 1, buf::GBF_UAV, 0);
	clusterIndirectionBuffer = e_globBufAllocator.alloc(nullptr, MAX_CLUSTERS * sizeof(uint), 1, buf::GBF_UAV | buf::GBF_SRV, 0);
	debugStatsBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * cullslots::DEBUG_STATS_SLOT_COUNT, 1, buf::GBF_UAV, 0);
	traversalBuffer = e_globBufAllocator.alloc(nullptr, traversal::BYTES, 1, buf::GBF_UAV, 0);
	materialPixelCountsBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * (MAX_OBJECTS), 1, buf::GBF_UAV, 0);
	materialMemoryOffsetBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * (MAX_OBJECTS), 1, buf::GBF_UAV, 0);
	materialPixelArgsBuffer    = e_globBufAllocator.alloc(nullptr, sizeof(uint) * 4, 1, buf::GBF_UAV, 0);
	materialBlockCursorBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * 2 * (MAX_OBJECTS), 1, buf::GBF_UAV, 0);
	materialPixelInfoBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * e_globWindow.width() * e_globWindow.height(), 1, buf::GBF_UAV, 0);
	materialGbufferArgsBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * 4 * (MAX_OBJECTS), 1, buf::GBF_UAV, 0);
	uint_8 gbufferTexViewFlags = buf::GBF_SRV | buf::GBF_UAV;
	uint   gbufferTexResFlags  = buf::RESOURCE_TEXTURE;
#if ENGINE_DEBUG_CLEARGBUFFER
	gbufferTexViewFlags |= buf::GBF_RT;
	gbufferTexResFlags  |= buf::RESOURCE_CLEAR;
#endif // #if ENGINE_DEBUG_CLEARGBUFFER
	gbufferPositionTex = e_globBufAllocator.alloc(nullptr, 0, 1, gbufferTexViewFlags, gbufferTexResFlags, DXGI_FORMAT_R32G32B32A32_FLOAT, e_globWindow.width(), e_globWindow.height(), 1, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	gbufferNormalTex   = e_globBufAllocator.alloc(nullptr, 0, 1, gbufferTexViewFlags, gbufferTexResFlags, DXGI_FORMAT_R32_UINT, e_globWindow.width(), e_globWindow.height(), 1, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
#if ENGINE_DEBUG_CLEARGBUFFER
	gbufferClearFB = new framebuffer();
	gbufferClearFB->attachResource(gbufferPositionTex->getResource(), e_globWindow.width(), e_globWindow.height(), DXGI_FORMAT_R32G32B32A32_FLOAT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	gbufferClearFB->attachResource(gbufferNormalTex->getResource(),   e_globWindow.width(), e_globWindow.height(), DXGI_FORMAT_R32_UINT,           DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
#endif // #if ENGINE_DEBUG_CLEARGBUFFER
	clusterArgsBuffer = e_globBufAllocator.alloc(nullptr, (MAX_CLUSTERS / THREADS_NUM_CLUSTERS) * sizeof(uint), 1, buf::GBF_UAV, 0);
	visibleTriBuffer = e_globBufAllocator.alloc(nullptr, MAX_CLUSTERS * THREADS_NUM_CLUSTERS * sizeof(uint), 1, buf::GBF_UAV | buf::GBF_SRV, 0);
	viewInfoBuffer = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * sizeof(float) * 10, 1, buf::GBF_SRV, buf::RESOURCE_UPLOAD, DXGI_FORMAT_R32_TYPELESS);
	materialBuffer = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * sizeof(float) * 5, 1, buf::GBF_SRV, buf::RESOURCE_UPLOAD, DXGI_FORMAT_R32_TYPELESS);
	instanceListBuffer = e_globBufAllocator.alloc(nullptr, instlist::INSTLIST_BYTES, 1, buf::GBF_UAV | buf::GBF_SRV, 0);
	sghFrameBuffer = e_globBufAllocator.alloc(nullptr, instlist::FRAME_BYTES, 1, buf::GBF_SRV, buf::RESOURCE_UPLOAD, DXGI_FORMAT_R32_TYPELESS);
	sghStaticBuffer = e_globBufAllocator.alloc(nullptr, instlist::STATIC_BYTES, 1, buf::GBF_SRV, buf::RESOURCE_UPLOAD, DXGI_FORMAT_R32_TYPELESS);
	sghStateBuffer = e_globBufAllocator.alloc(nullptr, instlist::STATE_BYTES, 1, buf::GBF_UAV, 0);

#if ENGINE_DEBUG_BUFFER
	outDebugBuffer = e_globBufAllocator.alloc(nullptr, 65536 * 1024 * sizeof(uint), 1, buf::GBF_UAV, 0);
#endif // #if ENGINE_DEBUG_BUFFER

	return true;
}

static void closeFramebuffer(framebuffer*& fb)
{
	if (fb == nullptr)
	{
		return;
	}
	fb->close();
	delete fb;
	fb = nullptr;
}

void renderer::close()
{
	for (uint q = 0; q < render::QUEUE_MAX; ++q)
	{
		commandqueue* queue = render::getCmdQueue(static_cast<render::QUEUE_INDEX>(q));
		if (queue != nullptr)
		{
			queue->flush();
		}
	}

	gui::close();
	for (uint i = 0; i < FRAME_COUNT; ++i)
	{
		closeFramebuffer(swapchainFB[i]);
	}
	closeFramebuffer(visBufferFB);
	closeFramebuffer(gbufferFB);
#if ENGINE_DEBUG_CLEARGBUFFER
	closeFramebuffer(gbufferClearFB);
#endif // #if ENGINE_DEBUG_CLEARGBUFFER
#if ENGINE_DEBUG_DEBUGCAM
	closeFramebuffer(gbufferDebugFB);
#endif // #if ENGINE_DEBUG_DEBUGCAM
#if ENGINE_DEBUG_MESH
	closeFramebuffer(debugFB);
#endif // #if ENGINE_DEBUG_MESH
	msh::cleanUp();
	delete ubManager;
	ubManager = nullptr;
	buf::cleanUp();
#if ENGINE_DEBUG_GPUPROF
	prof::closeGPUProf();
#endif // ENGINE_DEBUG_GPUPROF
	render::cleanUpDescHeap();
	render::closeCmdQueue();
	render::cleanUpPSO();
	shaders::cleanup();
#if defined(_DEBUG)
	drainDebugLayerMessages(device.Get());
#endif // #if defined(_DEBUG)
}

bool renderer::createDevice(Microsoft::WRL::ComPtr<IDXGIFactory4> dxFactory, const Microsoft::WRL::ComPtr<IDXGIAdapter1>& adapter)
{
	factory = std::move(dxFactory);

	TC_CONDITIONB(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)) == S_OK, "Failed to create device");

#if ENGINE_USE_MS
	{
		D3D12_FEATURE_DATA_SHADER_MODEL shaderModelData = { D3D_SHADER_MODEL_6_5 };
		const HRESULT shaderModelResult = device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModelData, sizeof(shaderModelData));
		TC_CONDITION(SUCCEEDED(shaderModelResult), "[MeshShader] CheckFeatureSupport(SHADER_MODEL) failed; mesh shaders unavailable");

		D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7Data = {};
		const HRESULT options7Result = device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7Data, sizeof(options7Data));
		TC_CONDITION(SUCCEEDED(options7Result), "[MeshShader] CheckFeatureSupport(OPTIONS7) failed; mesh shaders unavailable");

		const bool queriesSucceeded = SUCCEEDED(shaderModelResult) && SUCCEEDED(options7Result);
		const uint highestShaderModel = SUCCEEDED(shaderModelResult) ? static_cast<uint>(shaderModelData.HighestShaderModel) : 0u;
		meshShaderTier = SUCCEEDED(options7Result) ? static_cast<uint>(options7Data.MeshShaderTier) : 0u;
		meshShaderAvailable = queriesSucceeded
			&& highestShaderModel >= static_cast<uint>(D3D_SHADER_MODEL_6_5)
			&& meshShaderTier >= static_cast<uint>(D3D12_MESH_SHADER_TIER_1);

		TC_LOG_INFO(std::format("[MeshShader] runtime={} shaderModel=0x{:x} meshShaderTier={} available={}",
			loadedD3D12CorePath(), highestShaderModel, meshShaderTier, meshShaderAvailable ? 1 : 0).c_str());
	}
#endif // ENGINE_USE_MS

#if defined(_DEBUG)
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> pInfoQueue;
	if (SUCCEEDED(device.As(&pInfoQueue)))
	{
#if ENGINE_DEBUG_CULLTEST
		const BOOL breakOnSeverity = culldebug::hasFrameHooks() ? FALSE : TRUE;
#else
		const BOOL breakOnSeverity = TRUE;
#endif // #if ENGINE_DEBUG_CULLTEST
		pInfoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, breakOnSeverity);
		pInfoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, breakOnSeverity);
		pInfoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING, breakOnSeverity);

		D3D12_MESSAGE_SEVERITY Severities[] = {
			D3D12_MESSAGE_SEVERITY_INFO
		};

		// Suppress individual messages by their ID
		D3D12_MESSAGE_ID DenyIds[] = {
			D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,   // I'm really not sure how to avoid this message.
			D3D12_MESSAGE_ID_MAP_INVALID_NULLRANGE,                         // This warning occurs when using capture frame while graphics debugging.
			D3D12_MESSAGE_ID_UNMAP_INVALID_NULLRANGE,                       // This warning occurs when using capture frame while graphics debugging.
		};

		D3D12_INFO_QUEUE_FILTER NewFilter = {};
		NewFilter.DenyList.NumSeverities = _countof(Severities);
		NewFilter.DenyList.pSeverityList = Severities;
		NewFilter.DenyList.NumIDs = _countof(DenyIds);
		NewFilter.DenyList.pIDList = DenyIds;

		pInfoQueue->PushStorageFilter(&NewFilter);
	}
	else
	{
		return false;
	}
#endif

	return true;
}

bool renderer::checkFeatureSupport(DXGI_FEATURE feature)
{
	bool result = false;

	Microsoft::WRL::ComPtr<IDXGIFactory4> factory4;
	if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory4))))
	{
		Microsoft::WRL::ComPtr<IDXGIFactory5> factory5;
		if (SUCCEEDED(factory4.As(&factory5)))
		{
			if (FAILED(factory5->CheckFeatureSupport(feature, &result, sizeof(result))))
			{
				result = false;
			}
		}
	}

	return result;
}

bool renderer::createSwapChain()
{
	DXGI_SWAP_CHAIN_DESC1 swapChainDesc = {};
	swapChainDesc.Width = e_globWindow.width();
	swapChainDesc.Height = e_globWindow.height();
	swapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	swapChainDesc.Stereo = false;
	swapChainDesc.SampleDesc = { 1, 0 };
	swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	swapChainDesc.BufferCount = FRAME_COUNT;
	swapChainDesc.Scaling = DXGI_SCALING_STRETCH;
	swapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	swapChainDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
	const bool tearingSupport = checkFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING);
	if (!tearingSupport)
	{
		TC_LOG_WARNING("Tearing is not supported on this device!");
	}
	swapChainDesc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;// tearingSupport ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

	Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain1;
	const HRESULT result = factory->CreateSwapChainForHwnd(
		render::getCmdQueue(render::QUEUE_GRAPHIC)->getQueue(),
		e_globWindow.getWindow(),
		&swapChainDesc,
		nullptr,
		nullptr,
		&swapChain1);

	TC_CONDITIONB(result == S_OK, "Failed to create SwapChain");

	const HRESULT associationResult = factory->MakeWindowAssociation(e_globWindow.getWindow(), DXGI_MWA_NO_ALT_ENTER);
	TC_CONDITIONB(SUCCEEDED(associationResult), "Failed to make window association");
	const HRESULT swapChainResult = swapChain1.As(&swapChain);
	TC_CONDITIONB(SUCCEEDED(swapChainResult), "Failed to query IDXGISwapChain4");

	return true;
}

bool renderer::createFrameResources()
{
	const uint sWidth = e_globWindow.width();
	const uint sHeight = e_globWindow.height();

	{
		fbDepth = e_globBufAllocator.alloc(nullptr, 0, 1, buf::GBF_DEPTH_STENCIL, buf::RESOURCE_DEPTH | buf::RESOURCE_TEXTURE | buf::RESOURCE_CLEAR, DXGI_FORMAT_D32_FLOAT, sWidth, sHeight, 1);
	}

	{
		hzbMipCount = hzb::mipCount(sWidth, sHeight);

		hzbDepth = e_globBufAllocator.alloc(nullptr, 0, 1, buf::GBF_SRV | buf::GBF_UAV, buf::RESOURCE_TEXTURE, DXGI_FORMAT_R32_FLOAT, sWidth, sHeight, (UINT16)hzbMipCount);

		hzbMipBuffer.clear();
		hzbMipBuffer.reserve(hzbMipCount);
		hzbMipState.assign(hzbMipCount, D3D12_RESOURCE_STATE_COMMON);

		for (uint m = 0; m < hzbMipCount; ++m)
		{
			char hzbMipName[32];
			snprintf(hzbMipName, sizeof(hzbMipName), "hzbDepth mip %u", m);
			hzbMipBuffer.push_back(e_globBufAllocator.alloc(nullptr, 0, 1,
				buf::GBF_SRV | buf::GBF_UAV,
				buf::RESOURCE_TEXTURE | buf::RESOURCE_SHARED,
				DXGI_FORMAT_R32_FLOAT, sWidth, sHeight, (UINT16)hzbMipCount,
				DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f), hzbDepth->getResource(),
				(UINT16)m, 1, hzbMipName));
		}

		hzbReady = false;
	}

	for (int i = 0; i < FRAME_COUNT; ++i)
	{
		Microsoft::WRL::ComPtr<ID3D12Resource> resource;

		const HRESULT bufferResult = swapChain->GetBuffer(i, IID_PPV_ARGS(&resource));
		TC_CONDITION(SUCCEEDED(bufferResult), "Failed to get swapchain buffer");

		//will corresponding with createSwapChain()
		swapchainFB[i] = new framebuffer();
		swapchainFB[i]->attachResource(resource.Get(), sWidth, sHeight, DXGI_FORMAT_R8G8B8A8_UNORM, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	}

	gbufferFB = new framebuffer();
	//position
	gbufferFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32G32B32A32_FLOAT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//normal
	gbufferFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//objID
	gbufferFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//objInfo
	gbufferFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//visID
	gbufferFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	gbufferFB->attachDepth(fbDepth, 0.0f);

	visBufferFB = new framebuffer();
	//debugID (shares gbufferFB FBO[3])
	visBufferFB->attachResource(gbufferFB->getFBOResource(3), sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//visID (shares gbufferFB FBO[4])
	visBufferFB->attachResource(gbufferFB->getFBOResource(4), sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//same fbDepth object as gbufferFB -- one shared depth-state tracker
	visBufferFB->attachDepth(fbDepth, 0.0f);

#if ENGINE_DEBUG_DEBUGCAM
	//should be sync with gbufferFB
	gbufferDebugFB = new framebuffer();
	//position
	gbufferDebugFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32G32B32A32_FLOAT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//normal
	gbufferDebugFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//objID
	gbufferDebugFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//debugID
	gbufferDebugFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	//visID
	gbufferDebugFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R32_UINT, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	gbufferDebugFB->attachDepth(fbDepth, 0.0f);
#endif // #if ENGINE_DEBUG_DEBUGCAM

#if ENGINE_DEBUG_MESH
	debugFB = new framebuffer();
	debugFB->createAddFBO(sWidth, sHeight, DXGI_FORMAT_R8_UNORM, DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 0.0f));
	debugFB->attachDepth(fbDepth, 0.0f);
#endif // #if ENGINE_DEBUG_MESH

	{
		std::vector<render::cmdSigData> sigData[4];

		//sigData[0].push_back({ D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT, CBV_SCREEN, 1 });

		render::getpipelinestate(render::PSO_GBUFFERINDIRECT)->setCommandSignature(sigData[0]);
		render::getpipelinestate(render::PSO_VISBUFFER)->setCommandSignature(sigData[0]);
		render::getpipelinestate(render::PSO_RASTERIZER)->setCommandSignature(sigData[2]);

		sigData[3].push_back({ D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT, CBV_VISBUFFER_MATERIALID, 1 });

		render::getpipelinestate(render::PSO_VISBUFFERGBUFFER)->setCommandSignature(sigData[3]);
	}

#if ENGINE_USE_MS
	pipelinestate* meshPSO = render::getpipelinestate(render::PSO_VISBUFFERMESH);
	if (meshPSO != nullptr)
	{
		meshPSO->setCommandSignature({});
		if (meshPSO->getCmdSignature() != nullptr)
		{
			TC_LOG_INFO("[MeshShader] DISPATCH_MESH command signature created");
		}
	}
#endif // ENGINE_USE_MS

	return true;
}

void renderer::setVertexBuffer(Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, uint slot, buffer* buf)
{
	D3D12_VERTEX_BUFFER_VIEW view;

	view.BufferLocation = buf->getResource()->GetGPUVirtualAddress();
	view.SizeInBytes = buf->getHeader()->dataSize;
	view.StrideInBytes = buf->getHeader()->packedData.stride * sizeof(float);

	cmdList->IASetVertexBuffers(slot, 1, &view);
}

void renderer::setIndexBuffer(Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, buffer* buf)
{
	D3D12_INDEX_BUFFER_VIEW view;

	view.BufferLocation = buf->getResource()->GetGPUVirtualAddress();
	//todo?
	view.Format = DXGI_FORMAT_R32_UINT;
	view.SizeInBytes = buf->getHeader()->dataSize;

	cmdList->IASetIndexBuffer(&view);
}

void renderer::copyGPUBuffer(Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, buffer* dst, uint dstOffset, buffer* src, uint srcOffset, uint size)
{
	TC_ASSERT(dst->getHeader()->dataSize >= size);

	const D3D12_RESOURCE_STATES srcBarrier = dst->getCurResourceState();

	CD3DX12_RESOURCE_BARRIER barrier;

	//src don't need it because it is D3D12_RESOURCE_STATE_GENERIC_READ
	barrier = dst->getTransition(D3D12_RESOURCE_STATE_COPY_DEST);

	cmdList->ResourceBarrier(1, &barrier);

	cmdList->CopyBufferRegion(dst->getResource(), dstOffset, src->getResource(), srcOffset, size);

	barrier = dst->getTransition(srcBarrier);

	cmdList->ResourceBarrier(1, &barrier);
}

void renderer::uploadGPUBuffer(Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, buffer* dst, uint dstOffset, void* data, uint size)
{
	//todo : change it to srcOffset
	const uint offset = 0;

	if (!uploadBuffer->uploadBuffer(size, offset, data))
	{
		TC_LOG_ERROR("renderer::uploadGPUBuffer: staging upload rejected; GPU copy skipped");
		return;
	}

	copyGPUBuffer(cmdList, dst, dstOffset, uploadBuffer, offset, size);
}

void renderer::uploadCopyGPUBuffer(ID3D12Resource* resource, void* data, uint size)
{
	const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmdList = render::getCmdQueue(render::QUEUE_COPY)->getCmdList();

	const uint offset = 0;

	if (!uploadBuffer->uploadBuffer(size, offset, data))
	{
		TC_LOG_ERROR("renderer::uploadCopyGPUBuffer: staging upload rejected; GPU copy skipped");
		return;
	}

	const HRESULT copyResetResult = cmdList->Reset(render::getCmdQueue(render::QUEUE_COPY)->getAllocator().Get(), nullptr);
	TC_CONDITION(SUCCEEDED(copyResetResult), "Failed to reset copy command list for buffer upload");

	{
		GPU_EVENT(cmdList.Get(), "Buffer Upload");

		cmdList->CopyBufferRegion(resource, 0, uploadBuffer->getResource(), offset, size);
	}

	render::getCmdQueue(render::QUEUE_COPY)->execute({ cmdList });
	render::getCmdQueue(render::QUEUE_COPY)->flush();
}

framebuffer* renderer::getFrameBuffer() const
{
	return gbufferFB;
}

#if ENGINE_DEBUG_MESH
framebuffer* renderer::getDebugFrameBuffer() const
{
	return debugFB;
}

void renderer::debugFrameBufferRequest(uint debugMeshID, buffer* projBuffer)
{
	debugFBRequest = true;
	debugFBMeshID = debugMeshID;
	debugProjection = projBuffer;
}
#endif // #if ENGINE_DEBUG_MESH

const char* debugDrawVersion[]
{
	"None",
	"Position",
	"Normal",
	"Debug",
	"SSAO",
};

#if ENGINE_DEBUG_CULLTEST
void renderer::ensureCullTestReadback()
{
	if (cullTestReadbackAttempted)
	{
		return;
	}
	cullTestReadbackAttempted = true;
	cullTestReadback = e_globBufAllocator.alloc(nullptr, CULLTEST_READBACK_BYTES, 1, 0, buf::RESOURCE_READBACK, DXGI_FORMAT_UNKNOWN, 0, 0, 1, {}, nullptr, 0, 0, "cull test readback buffer");
	TC_CONDITION(cullTestReadback != nullptr, "[CullTest] failed to create the cull-test readback buffer");
}

void renderer::readbackCullTest()
{
	ensureCullTestReadback();
	if (cullTestReadback == nullptr || outDebugBuffer == nullptr)
	{
		return;
	}

	commandqueue* computeQueue = render::getCmdQueue(render::QUEUE_COMPUTE);
	computeQueue->bindPSO(render::PSO_RASTERIZER);
	auto computeCmdList = computeQueue->getCmdList();
	{
		GPU_EVENT(computeCmdList.Get(), "Copy CullTest Readback");

		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_CLUSTER_SIZE_OFFSET, localClusterSizeBuffer, 0, CULLTEST_CLUSTER_SIZE_BYTES);
		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_STATS_OFFSET, debugStatsBuffer, 0, CULLTEST_STATS_BYTES);
		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_INSTLIST_OFFSET, instanceListBuffer, 0, instlist::INSTLIST_BYTES);
		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_HEADER_OFFSET, traversalBuffer, 0, traversal::HEADER_BYTES);
		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_P1_QUEUE_OFFSET, traversalBuffer, traversal::P1_CLUSTER_QUEUE_OFFSET, CULLTEST_CLUSTER_QUEUE_BYTES);
		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_P2_QUEUE_OFFSET, traversalBuffer, traversal::P2_CLUSTER_QUEUE_OFFSET, CULLTEST_CLUSTER_QUEUE_BYTES);
		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_DEFERRED_OFFSET, traversalBuffer, traversal::DEFERRED_OFFSET, CULLTEST_DEFERRED_BYTES);
		copyBufferForReadback(computeCmdList.Get(), cullTestReadback, CULLTEST_CAPTURE_OFFSET, outDebugBuffer, 0, culltestcapture::BYTES);
	}

	computeQueue->execute({ computeCmdList });
	computeQueue->flush();

	unsigned char* readbackData = nullptr;
	if (!cullTestReadback->mapReadbackBuffer(&readbackData, CULLTEST_READBACK_BYTES))
	{
		TC_LOG_ERROR("[CullTest] failed to map the cull-test readback buffer");
		return;
	}

	culldebug::frameCapture capture;
	memcpy(capture.clusterSize.data(), readbackData + CULLTEST_CLUSTER_SIZE_OFFSET, CULLTEST_CLUSTER_SIZE_BYTES);
	memcpy(capture.stats.data(), readbackData + CULLTEST_STATS_OFFSET, CULLTEST_STATS_BYTES);

	uint instanceCounts[2] = {};
	memcpy(instanceCounts, readbackData + CULLTEST_INSTLIST_OFFSET + instlist::OFF_PASS1_COUNT, sizeof(instanceCounts));
	const uint pass1Count = (std::min)(instanceCounts[0], MAX_CULL_INSTANCES);
	const uint pass2Count = (std::min)(instanceCounts[1], MAX_CULL_INSTANCES);
	copyUintList(capture.pass1Instances, readbackData + CULLTEST_INSTLIST_OFFSET + instlist::HEADER_BYTES, pass1Count);
	copyUintList(capture.pass2Instances, readbackData + CULLTEST_INSTLIST_OFFSET + instlist::HEADER_BYTES + instlist::LIST_BYTES, pass2Count);

	memcpy(capture.traversalHeader.data(), readbackData + CULLTEST_HEADER_OFFSET, traversal::HEADER_BYTES);
	capture.nodeQueueCapacity = cullTestNodeQueueCapacity;
	capture.clusterQueueCapacity = cullTestClusterQueueCapacity;
	capture.deferredCapacity = cullTestDeferredCapacity;
	capture.visibleCapacity = cullTestVisibleCapacity;

	const uint pass1QueueCount = (std::min)(capture.traversalHeader[traversal::HDR_P1_CLUSTER_WRITE / sizeof(uint)], cullTestClusterQueueCapacity);
	const uint pass2QueueCount = (std::min)(capture.traversalHeader[traversal::HDR_P2_CLUSTER_WRITE / sizeof(uint)], cullTestClusterQueueCapacity);
	const uint deferredCount = (std::min)(capture.traversalHeader[traversal::HDR_DEFERRED_COUNT / sizeof(uint)], cullTestDeferredCapacity);
	copyUintList(capture.pass1ClusterQueue, readbackData + CULLTEST_P1_QUEUE_OFFSET, pass1QueueCount);
	copyUintList(capture.pass2ClusterQueue, readbackData + CULLTEST_P2_QUEUE_OFFSET, pass2QueueCount);
	copyUintList(capture.deferredNodes, readbackData + CULLTEST_DEFERRED_OFFSET, deferredCount);

	uint captureCounts[2] = {};
	memcpy(captureCounts, readbackData + CULLTEST_CAPTURE_OFFSET + culltestcapture::MAIN_COUNT_OFFSET, sizeof(captureCounts));
	const uint mainDrawnCount = (std::min)(captureCounts[0], MAX_CLUSTERS);
	const uint postDrawnCount = (std::min)(captureCounts[1], MAX_CLUSTERS);
	copyTripleList(capture.mainDrawn, readbackData + CULLTEST_CAPTURE_OFFSET + culltestcapture::MAIN_ENTRIES_OFFSET, mainDrawnCount);
	copyTripleList(capture.postDrawn, readbackData + CULLTEST_CAPTURE_OFFSET + culltestcapture::POST_ENTRIES_OFFSET, postDrawnCount);

	cullTestReadback->unmapReadbackBuffer();

#if ENGINE_USE_MS
	if (culldebug::getSwitches().captureVisBuffer)
	{
		readbackCullTestVisBuffer(capture);
	}
#endif // ENGINE_USE_MS

	culldebug::submitCapture(capture);
}

#if ENGINE_USE_MS
void renderer::readbackCullTestVisBuffer(culldebug::frameCapture& capture)
{
	const uint width = e_globWindow.width();
	const uint height = e_globWindow.height();
	if (width == 0 || height == 0)
	{
		TC_LOG_ERROR("[CullTest] vis-buffer readback skipped: window size is zero");
		return;
	}

	constexpr uint MAX_CAPTURED_SLOTS = 2 * traversal::RASTER_MAX_GROUPS;
	constexpr uint CLUSTER_ARGS_ENTRY_BYTES = 3 * sizeof(uint);
	constexpr uint VISIBLE_TRIS_ENTRY_BYTES = THREADS_NUM_CLUSTERS * sizeof(uint);
	constexpr uint PLACEMENT_ALIGNMENT = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
	constexpr auto alignPlacement = [](uint offset)
	{
		return (offset + PLACEMENT_ALIGNMENT - 1u) & ~(PLACEMENT_ALIGNMENT - 1u);
	};

	ID3D12Resource* visResource = gbufferFB->getFBOResource(4);
	ID3D12Resource* depthResource = hzbDepth->getResource();
	const D3D12_RESOURCE_DESC visDesc = visResource->GetDesc();
	const D3D12_RESOURCE_DESC depthDesc = depthResource->GetDesc();

	const uint visOffset = 0;
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT visFootprint = {};
	UINT visRowCount = 0;
	UINT64 visRowBytes = 0;
	UINT64 visTotalBytes = 0;
	device->GetCopyableFootprints(&visDesc, 0, 1, visOffset, &visFootprint, &visRowCount, &visRowBytes, &visTotalBytes);

	const uint depthOffset = alignPlacement(visOffset + static_cast<uint>(visTotalBytes));
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT depthFootprint = {};
	UINT depthRowCount = 0;
	UINT64 depthRowBytes = 0;
	UINT64 depthTotalBytes = 0;
	device->GetCopyableFootprints(&depthDesc, 0, 1, depthOffset, &depthFootprint, &depthRowCount, &depthRowBytes, &depthTotalBytes);

	const uint clusterArgsOffset = alignPlacement(depthOffset + static_cast<uint>(depthTotalBytes));
	const uint visibleTrisOffset = alignPlacement(clusterArgsOffset + MAX_CAPTURED_SLOTS * CLUSTER_ARGS_ENTRY_BYTES);
	const uint readbackBytes = visibleTrisOffset + MAX_CAPTURED_SLOTS * VISIBLE_TRIS_ENTRY_BYTES;

	TC_ASSERT(visRowCount == height && depthRowCount == height);
	TC_ASSERT(visRowBytes == static_cast<UINT64>(width) * sizeof(uint) && depthRowBytes == static_cast<UINT64>(width) * sizeof(float));

	if (!cullTestVisReadbackAttempted)
	{
		cullTestVisReadbackAttempted = true;
		cullTestVisReadback = e_globBufAllocator.alloc(nullptr, readbackBytes, 1, 0, buf::RESOURCE_READBACK, DXGI_FORMAT_UNKNOWN, 0, 0, 1, {}, nullptr, 0, 0, "cull test vis-buffer readback");
		TC_CONDITION(cullTestVisReadback != nullptr, "[CullTest] failed to create the vis-buffer readback buffer");
	}
	if (cullTestVisReadback == nullptr)
	{
		return;
	}

	const uint survivorSlots = capture.clusterSize[cullslots::CLUSTER_SIZE_SURVIVOR_SLOT];
	const uint capturedSlots = (std::min)(survivorSlots, MAX_CAPTURED_SLOTS);
	TC_CONDITION(capturedSlots == survivorSlots, "[CullTest] vis-buffer readback clamped the survivor slot count");

	commandqueue* graphicQueue = render::getCmdQueue(render::QUEUE_GRAPHIC);
	graphicQueue->bindPSO(render::PSO_VISBUFFER);
	auto copyCmdList = graphicQueue->getCmdList();
	{
		GPU_EVENT(copyCmdList.Get(), "Copy VisBuffer Readback");

		ID3D12Resource* readbackResource = cullTestVisReadback->getResource();

		const CD3DX12_RESOURCE_BARRIER visToCopySource = CD3DX12_RESOURCE_BARRIER::Transition(visResource, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
		const CD3DX12_RESOURCE_BARRIER depthToCopySource = CD3DX12_RESOURCE_BARRIER::Transition(depthResource, hzbMipState[0], D3D12_RESOURCE_STATE_COPY_SOURCE, 0);
		const CD3DX12_RESOURCE_BARRIER toCopySourceBarriers[2] = { visToCopySource, depthToCopySource };
		copyCmdList->ResourceBarrier(2, toCopySourceBarriers);

		const CD3DX12_TEXTURE_COPY_LOCATION visSource(visResource, 0);
		const CD3DX12_TEXTURE_COPY_LOCATION visDestination(readbackResource, visFootprint);
		copyCmdList->CopyTextureRegion(&visDestination, 0, 0, 0, &visSource, nullptr);

		const CD3DX12_TEXTURE_COPY_LOCATION depthSource(depthResource, 0);
		const CD3DX12_TEXTURE_COPY_LOCATION depthDestination(readbackResource, depthFootprint);
		copyCmdList->CopyTextureRegion(&depthDestination, 0, 0, 0, &depthSource, nullptr);

		const CD3DX12_RESOURCE_BARRIER visFromCopySource = CD3DX12_RESOURCE_BARRIER::Transition(visResource, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
		const CD3DX12_RESOURCE_BARRIER depthFromCopySource = CD3DX12_RESOURCE_BARRIER::Transition(depthResource, D3D12_RESOURCE_STATE_COPY_SOURCE, hzbMipState[0], 0);
		const CD3DX12_RESOURCE_BARRIER fromCopySourceBarriers[2] = { visFromCopySource, depthFromCopySource };
		copyCmdList->ResourceBarrier(2, fromCopySourceBarriers);

		if (capturedSlots > 0)
		{
			copyBufferForReadback(copyCmdList.Get(), cullTestVisReadback, clusterArgsOffset, ubManager->vertexIDBuffer, 0, capturedSlots * CLUSTER_ARGS_ENTRY_BYTES);
			copyBufferForReadback(copyCmdList.Get(), cullTestVisReadback, visibleTrisOffset, visibleTriBuffer, 0, capturedSlots * VISIBLE_TRIS_ENTRY_BYTES);
		}
	}

	graphicQueue->execute({ copyCmdList });
	graphicQueue->flush();

	unsigned char* readbackData = nullptr;
	if (!cullTestVisReadback->mapReadbackBuffer(&readbackData, readbackBytes))
	{
		TC_LOG_ERROR("[CullTest] failed to map the vis-buffer readback buffer");
		return;
	}

	culldebug::visBufferCapture& visCapture = capture.visBuffer;
	visCapture.width = width;
	visCapture.height = height;
	visCapture.meshPathRan = cullTestFrameUsedMeshPath;
	visCapture.visID.resize(static_cast<size_t>(width) * height);
	visCapture.depth.resize(static_cast<size_t>(width) * height);
	for (uint row = 0; row < height; ++row)
	{
		memcpy(&visCapture.visID[static_cast<size_t>(row) * width], readbackData + visFootprint.Offset + static_cast<size_t>(row) * visFootprint.Footprint.RowPitch, static_cast<size_t>(width) * sizeof(uint));
		memcpy(&visCapture.depth[static_cast<size_t>(row) * width], readbackData + depthFootprint.Offset + static_cast<size_t>(row) * depthFootprint.Footprint.RowPitch, static_cast<size_t>(width) * sizeof(float));
	}
	copyTripleList(visCapture.clusterArgs, readbackData + clusterArgsOffset, capturedSlots);
	copyUintList(visCapture.visibleTris, readbackData + visibleTrisOffset, capturedSlots * THREADS_NUM_CLUSTERS);

	cullTestVisReadback->unmapReadbackBuffer();
}
#endif // ENGINE_USE_MS
#endif // #if ENGINE_DEBUG_CULLTEST

#if ENGINE_USE_MS
bool renderer::isMeshShaderAvailable() const
{
	return meshShaderAvailable;
}

void renderer::setMeshShaderPathRequested(bool requested)
{
	renderGuiSetting::meshShaderPath = requested;

	if (requested && !meshShaderAvailable && !meshShaderUnavailableLogged)
	{
		TC_LOG_INFO("[MeshShader] requested but unavailable; vertex path used");
		meshShaderUnavailableLogged = true;
	}
}

bool renderer::resolveFrameMeshPath() const
{
	const pipelinestate* meshPSO = render::getpipelinestate(render::PSO_VISBUFFERMESH);
	if (!meshShaderAvailable || meshPSO == nullptr || meshPSO->getCmdSignature() == nullptr)
	{
		return false;
	}

#if ENGINE_DEBUG_DEBUGCAM
	if (e_globWorld.getMainCam()->viewportType != cam::VIEWPORT_FULL)
	{
		return false;
	}
#endif // #if ENGINE_DEBUG_DEBUGCAM

	bool requested = renderGuiSetting::meshShaderPath;
#if ENGINE_DEBUG_CULLTEST
	const culldebug::geometryPath forcedPath = culldebug::getSwitches().forcePath;
	if (forcedPath == culldebug::geometryPath::vertex)
	{
		requested = false;
	}
	else if (forcedPath == culldebug::geometryPath::mesh)
	{
		requested = true;
	}
#endif // #if ENGINE_DEBUG_CULLTEST

	return requested;
}

void renderer::recordVisBufferMeshDispatch(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList)
{
	const pipelinestate* meshPSO = render::getpipelinestate(render::PSO_VISBUFFERMESH);
	TC_ASSERT(meshPSO != nullptr);
	TC_ASSERT(meshPSO->getCmdSignature() != nullptr);
	if (meshPSO == nullptr || meshPSO->getCmdSignature() == nullptr)
	{
		return;
	}

	commandqueue* graphicQueue = render::getCmdQueue(render::QUEUE_GRAPHIC);

	graphicQueue->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
	graphicQueue->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
	graphicQueue->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
	graphicQueue->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
	graphicQueue->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
	graphicQueue->sendData(SRV_VISBUFFER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_SRV);
	graphicQueue->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
	graphicQueue->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);

	uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
	graphicQueue->sendData(CBV_SCREEN, 2, screenSize);

	uint triCullFlag = renderGuiSetting::triCullEnabled ? 1u : 0u;
	graphicQueue->sendData(CBV_RASTER_DEBUG, 1, &triCullFlag);

#if ENGINE_DEBUG_BUFFER
	graphicQueue->sendDataIfReferenced(UAV_VISBUFFER_MESH_STATS, debugStatsBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER

	cmdList->ExecuteIndirect(meshPSO->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), CLUSTER_SIZE_RASTER_DISPATCH_ARGS_BYTE_OFFSET, nullptr, 0);
}
#endif // ENGINE_USE_MS

void renderer::guiCullingToggles()
{
	ImGui::Checkbox("HZB Cluster Occlusion", &renderGuiSetting::hzbCullEnabled);
	ImGui::Checkbox("HZB DAG Node Occlusion", &renderGuiSetting::dagNodeHzbEnabled);
	ImGui::SliderInt("Traverse Seed Depth", &renderGuiSetting::traverseSeedDepth, 0, static_cast<int>(traversal::MAX_SEED_DEPTH));
	ImGui::SliderInt("Traverse Groups", &renderGuiSetting::traverseGroups, 1, static_cast<int>(traversal::MAX_GROUPS));
	ImGui::SliderInt("Traverse Node Batch", &renderGuiSetting::traverseNodeBatch, 1, static_cast<int>(traversal::MAX_BATCH));
	ImGui::SliderInt("Traverse Cluster Batch", &renderGuiSetting::traverseClusterBatch, 1, static_cast<int>(traversal::MAX_BATCH));
	ImGui::Checkbox("Cluster Culling", &renderGuiSetting::clusterCullEnabled);
	ImGui::Checkbox("Triangle Culling", &renderGuiSetting::triCullEnabled);
#if ENGINE_USE_MS
	ImGui::BeginDisabled(!meshShaderAvailable);
	ImGui::Checkbox("Mesh Shader Path", &renderGuiSetting::meshShaderPath);
	ImGui::EndDisabled();
#endif // ENGINE_USE_MS
	gui::editfloat("DAG Error (px)", 1, &renderGuiSetting::dagPixelError, 0.0f, 64.0f);
#if ENGINE_DEBUG_CULLTEST
	ImGui::Checkbox("Force flat DAG scan", &culldebug::editSwitches().forceFlatDag);
	ImGui::Checkbox("Disable DAG frustum pruning (test)", &culldebug::editSwitches().disableDagFrustum);
#endif // #if ENGINE_DEBUG_CULLTEST
}

void renderer::guiSetting()
{
	gui::comboBox("DebugDraw", debugDrawVersion, 5, renderGuiSetting::guiDebug.debugDraw);

	ImGui::Checkbox("SSAO", &renderGuiSetting::ssaoEnabled);
	ImGui::Checkbox("ShowAABB", &renderGuiSetting::guiDebug.AABBDraw);
	guiCullingToggles();

	if (renderGuiSetting::ssaoEnabled)
	{
		renderGuiSetting::guiDebug.features |= FEATURE_AO;
	}
	else
	{
		renderGuiSetting::guiDebug.features &= ~FEATURE_AO;
	}

	if (renderGuiSetting::ssaoEnabled)
	{
		if (ImGui::CollapsingHeader("SSAO"))
		{
			ImGui::DragFloat("Scale Value##SSAO", &renderGuiSetting::aoConstants.s, 0.1f, 0.0f, 1.0f);
			ImGui::DragFloat("Scale Value2##SSAO", &renderGuiSetting::aoConstants.k, 1.0f, 0.0f, 5.0f);
			ImGui::DragFloat("Radius##SSAO", &renderGuiSetting::aoConstants.R, 0.1f, 0.0f, 5.0f);
			ImGui::DragInt("Num##SSAO", &renderGuiSetting::aoConstants.num, 1.0f, 1, 100);
		}
	}
}

void renderer::guiGBufferSetting()
{
	ImGui::Text("GbufferPosTex");
	framebuffer* fbo = getFrameBuffer();
	ImGui::Image((ImTextureID)(fbo->getDescHandle(0).ptr), ImVec2(160.0f, 90.0f), ImVec2(0, 0), ImVec2(1, 1), ImVec4(1, 1, 1, 1), ImGui::GetStyleColorVec4(ImGuiCol_Border));
	ImGui::Text("GbufferNormTex");
	ImGui::Image((ImTextureID)(fbo->getDescHandle(1).ptr), ImVec2(160.0f, 90.0f), ImVec2(0, 0), ImVec2(1, 1), ImVec4(1, 1, 1, 1), ImGui::GetStyleColorVec4(ImGuiCol_Border));
	ImGui::Text("ObjectID");
	ImGui::Image((ImTextureID)(fbo->getDescHandle(2).ptr), ImVec2(160.0f, 90.0f), ImVec2(0, 0), ImVec2(1, 1), ImVec4(1, 1, 1, 1), ImGui::GetStyleColorVec4(ImGuiCol_Border));
	ImGui::Text("SSAOTex");
	//ImGui::Image((ImTextureID)(e_globRenderer.ssaoDesc[0].getHandle().ptr), ImVec2(160.0f, 90.0f), ImVec2(0, 0), ImVec2(1, 1), ImVec4(1, 1, 1, 1), ImGui::GetStyleColorVec4(ImGuiCol_Border));
	//ImGui::Image((ImTextureID)(e_globRenderer.ssaoDesc[2].getHandle().ptr), ImVec2(160.0f, 90.0f), ImVec2(0, 0), ImVec2(1, 1), ImVec4(1, 1, 1, 1), ImGui::GetStyleColorVec4(ImGuiCol_Border));
}

void renderer::guiCullingSetting()
{
	guiCullingToggles();
	ImGui::Separator();

	const cullStats& stats = getCullStats();

	uint culledInstances = 0;
	if (stats.instancesTotal > stats.instancesPass1 + stats.instancesPass2)
	{
		culledInstances = stats.instancesTotal - stats.instancesPass1 - stats.instancesPass2;
	}

	ImGui::Text("Instances: total=%u culled=%u pass1=%u pass2=%u",
		stats.instancesTotal, culledInstances, stats.instancesPass1, stats.instancesPass2);
	ImGui::Text("SGH: groups visible=%u/%u leaves visible=%u members1=%u pass2Candidates=%u groupsDeferred=%u",
		stats.groupsVisible, stats.groupsTotal, stats.leavesVisible,
		stats.sghMembersPass1, stats.sghPass2Candidates, stats.sghGroupsDeferred);

	if (ImGui::BeginTable("cullStats", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
	{
		ImGui::TableSetupColumn("Metric");
		ImGui::TableSetupColumn("Pass 1");
		ImGui::TableSetupColumn("Pass 2");
		ImGui::TableHeadersRow();

		auto row = [](const char* name, uint p1, uint p2)
		{
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0); ImGui::Text("%s", name);
			ImGui::TableSetColumnIndex(1); ImGui::Text("%u", p1);
			ImGui::TableSetColumnIndex(2); ImGui::Text("%u", p2);
		};

		row("Cluster candidates", stats.pass1.clusterCandidates, stats.pass2.clusterCandidates);
		row("Cluster frustum-culled", stats.pass1.clusterFrustumCulled, stats.pass2.clusterFrustumCulled);
		row("Cluster HZB-occluded", stats.pass1.clusterOccluded, stats.pass2.clusterOccluded);
		row("Cluster survivors", stats.pass1.clusterSurvivors, stats.pass2.clusterSurvivors);
		row("Tri candidates", stats.pass1.triCandidates, stats.pass2.triCandidates);
		row("Tri survivors", stats.pass1.triSurvivors, stats.pass2.triSurvivors);
		row("DAG BVH instances", stats.dag.pass1.bvhInstances, stats.dag.pass2.bvhInstances);
		row("DAG seed nodes", stats.dag.pass1.seedNodes, stats.dag.pass2.seedNodes);
		row("DAG nodes tested", stats.dag.pass1.nodesTested, stats.dag.pass2.nodesTested);
		row("Clusters emitted", stats.dag.pass1.clustersEmitted, stats.dag.pass2.clustersEmitted);
		row("Traverse iterations", stats.dag.pass1.iterations, stats.dag.pass2.iterations);
		row("Traverse items", stats.dag.pass1.items, stats.dag.pass2.items);
		row("Traverse empty polls", stats.dag.pass1.emptyPolls, stats.dag.pass2.emptyPolls);
		row("Groups with work", stats.dag.pass1.groupsWithWork, stats.dag.pass2.groupsWithWork);
		row("Node queue dropped", stats.dag.pass1.nodeQueueDropped, stats.dag.pass2.nodeQueueDropped);
		row("Cluster queue dropped", stats.dag.pass1.clusterQueueDropped, stats.dag.pass2.clusterQueueDropped);
		row("Visible dropped", stats.pass1.visibleDropped, stats.pass2.visibleDropped);
		row("Iteration cap hit", stats.dag.pass1.iterationCapHit, stats.dag.pass2.iterationCapHit);
		row("DAG nodes HZB deferred / culled", stats.dag.nodesHzbDeferred, stats.dag.nodesHzbCulled);
		row("DAG nodes revived (pass 2)", 0, stats.dag.nodesRevived);

		ImGui::EndTable();
	}

	ImGui::Text("Items per iteration: pass1=%.2f pass2=%.2f",
		itemsPerIteration(stats.dag.pass1.items, stats.dag.pass1.iterations),
		itemsPerIteration(stats.dag.pass2.items, stats.dag.pass2.iterations));
	ImGui::Text("DAG node HZB rate: pass1=%.3f pass2=%.3f deferListFull=%u guardRejected=%u",
		dagNodeHzbRate(stats.dag.nodesHzbDeferred, stats.dag.pass1.nodesTested),
		dagNodeHzbRate(stats.dag.nodesHzbCulled, stats.dag.pass2.nodesTested),
		stats.dag.deferListFull, stats.dag.guardRejected);

	ImGui::Separator();

	const float pass1Candidates =(float)(std::max)(1u, stats.pass1.clusterCandidates);
	const float pass2Candidates =(float)(std::max)(1u, stats.pass2.clusterCandidates);

	ImGui::ProgressBar((float)stats.pass1.clusterOccluded / pass1Candidates, ImVec2(0, 0), "Pass1 occluded %");
	ImGui::ProgressBar((float)stats.pass2.clusterOccluded / pass2Candidates, ImVec2(0, 0), "Pass2 occluded %");
	ImGui::ProgressBar((float)stats.pass1.clusterSurvivors / pass1Candidates, ImVec2(0, 0), "Pass1 survivors %");
	ImGui::ProgressBar((float)stats.pass2.clusterSurvivors / pass2Candidates, ImVec2(0, 0), "Pass2 survivors %");

	ImGui::PlotLines("Cluster survivors", getClusterSurvivorHistory(), (int)CULLSTATS_HISTORY, (int)getCullStatsHistoryOffset(), nullptr, 0.0f, FLT_MAX, ImVec2(0, 60));
	ImGui::PlotLines("Triangle survivors", getTriSurvivorHistory(), (int)CULLSTATS_HISTORY, (int)getCullStatsHistoryOffset(), nullptr, 0.0f, FLT_MAX, ImVec2(0, 60));

}

void renderer::guiHZBSetting()
{
	static int hzbViewMip = 0;
	static float hzbViewGain = 1.0f;

	int mipCount = (int)getHZBMipCount();
	if (mipCount <= 0)
	{
		mipCount = 1;
	}
	hzbViewMip = (std::max)(0, (std::min)(hzbViewMip, mipCount - 1));

	ImGui::SliderInt("Mip", &hzbViewMip, 0, mipCount - 1);
	ImGui::DragFloat("Gain", &hzbViewGain, 0.05f, 0.01f, 50.0f);

	uint mipW = 0, mipH = 0;
	getHZBMipSize((uint)hzbViewMip, mipW, mipH);
	ImGui::Text("mip %d: %u x %u", hzbViewMip, mipW, mipH);

	ImGui::Image((ImTextureID)getHZBMipHandle((uint)hzbViewMip).ptr, ImVec2(384, 216), ImVec2(0, 0), ImVec2(1, 1), ImVec4(hzbViewGain, hzbViewGain, hzbViewGain, 1), ImGui::GetStyleColorVec4(ImGuiCol_Border));

	ImGui::BeginChild("HZBMipStrip", ImVec2(0, 70), ImGuiChildFlags_Border, ImGuiWindowFlags_HorizontalScrollbar);
	for (int m = 0; m < mipCount; ++m)
	{
		ImGui::PushID(m);
		if (ImGui::ImageButton("hzbMipThumb", (ImTextureID)getHZBMipHandle((uint)m).ptr, ImVec2(96, 54), ImVec2(0, 0), ImVec2(1, 1), ImVec4(0, 0, 0, 0), ImVec4(hzbViewGain, hzbViewGain, hzbViewGain, 1)))
		{
			hzbViewMip = m;
		}
		ImGui::PopID();
		ImGui::SameLine();
	}
	ImGui::EndChild();
}

const renderer::cullStats& renderer::getCullStats() const
{
	return cullStatsData;
}

const float* renderer::getClusterSurvivorHistory() const
{
	return clusterSurvivorHistory.data();
}

const float* renderer::getTriSurvivorHistory() const
{
	return triSurvivorHistory.data();
}

uint renderer::getCullStatsHistoryOffset() const
{
	return (cullStatsHistoryHead + 1) % CULLSTATS_HISTORY;
}

uint renderer::getHZBMipCount() const
{
	return hzbMipCount;
}

D3D12_GPU_DESCRIPTOR_HANDLE renderer::getHZBMipHandle(uint mip) const
{
	const uint clampedMip = hzbMipCount > 0 ? (std::min)(mip, hzbMipCount - 1) : 0;
	return hzbMipBuffer[clampedMip]->getDesc(buf::GBF_SRV)->getHandle();
}

void renderer::getHZBMipSize(uint mip, uint& w, uint& h) const
{
	w = hzb::mipDim(e_globWindow.width(), mip);
	h = hzb::mipDim(e_globWindow.height(), mip);
}

void renderer::transitionHZBForGui(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList)
{
	std::vector<CD3DX12_RESOURCE_BARRIER> barriers;

	for (uint m = 0; m < hzbMipCount; ++m)
	{
		if (hzbMipState[m] != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
		{
			barriers.push_back(CD3DX12_RESOURCE_BARRIER::Transition(hzbDepth->getResource(), hzbMipState[m], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, m));
			hzbMipState[m] = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
		}
	}

	if (!barriers.empty())
	{
		cmdList->ResourceBarrier((UINT)barriers.size(), barriers.data());
	}
}

void renderer::preDraw([[maybe_unused]] float dt)
{
#if ENGINE_DEBUG_MESH
	if (debugFBRequest)
	{
		auto cmdList = render::getCmdQueue(render::QUEUE_GRAPHIC)->getCmdList();
		mesh* msh = msh::getMesh((msh::MESH_INDEX)debugFBMeshID);

		render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(render::PSO_WIREFRAME);

		{
			GPU_EVENT(cmdList.Get(), "DebugMeshDraw");

			debugFB->openFB(cmdList, true);

			CD3DX12_VIEWPORT viewport = CD3DX12_VIEWPORT{ 0.0f, 0.0f, (float)e_globWindow.width(), (float)e_globWindow.height() };
			CD3DX12_RECT scissorRect = CD3DX12_RECT{ 0, 0, (long)e_globWindow.width(), (long)e_globWindow.height() };

			cmdList->RSSetViewports(1, &viewport);
			cmdList->RSSetScissorRects(1, &scissorRect);

			cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
			//cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

			//msh->setBuffer(cmdList, false);

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_PROJECTION, debugProjection, buf::GBF_CBV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_DEBUG_MESHVIEW_ID, 1, &debugFBMeshID);

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LOD_INFO_BUFFER, ubManager->lodInfoBuffer, buf::GBF_SRV);

			msh->draw(cmdList);

			debugFB->closeFB(cmdList);
		}

		render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });

		render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();

		debugFBRequest = false;
	}
#endif // #if ENGINE_DEBUG_MESH

#if ENGINE_DEBUG_READBACK
	debugSubsystem.update();
#endif // ENGINE_DEBUG_READBACK
}

void renderer::setUpTerrain()
{
	buffer* terrainVert[2];
	//TODO : arbitrary size
	terrainVert[0] = e_globBufAllocator.alloc(nullptr, 513 * 513 * sizeof(float) * 4 * 3, 3, buf::GBF_SRV | buf::GBF_UAV, buf::RESOURCE_ONETIME);
	terrainVert[1] = e_globBufAllocator.alloc(nullptr, 513 * 513 * sizeof(float) * 4 * 3, 3, buf::GBF_SRV | buf::GBF_UAV, buf::RESOURCE_ONETIME);

	buffer* noise = nullptr;

	noise = e_globBufAllocator.alloc(nullptr, 513 * 513 * sizeof(float), 1, buf::GBF_UAV | buf::GBF_SRV, buf::RESOURCE_ONETIME);

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_GENNOISE);

		{
			GPU_EVENT(computeCmdList.Get(), "GenNoise");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_NOISE, noise, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_NOISECONST, 2, &renderGuiSetting::noiseConstants);

			computeCmdList->Dispatch(513, 513, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_GENTERRAIN);

		{
			GPU_EVENT(computeCmdList.Get(), "GenTerrain");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_TERRAIN_VERT, terrainVert[0], buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_TERRAIN_NORM, terrainVert[1], buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_TERRAIN_NOISE, noise, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_TERRAINCONST, 1, &renderGuiSetting::terrainConstants);

			computeCmdList->Dispatch(74, 74, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	meshData* newData = msh::setUpTerrain();

	e_globRenderer.uploadMeshToUB(terrainVert[0], terrainVert[1], newData, msh::MESH_TERRAIN, MESH_INFO_FLAGS_TERRAIN);
}

void renderer::setUp()
{
	setUpTerrain();

#if ENGINE_DEBUG_DEBUGCAM
	{
		float cubeVertices[] =
		{
			1.0f,  1.0f,  1.0f,
			1.0f, -1.0f,  1.0f,
		   -1.0f,  1.0f,  1.0f,
		   -1.0f, -1.0f,  1.0f,

			1.0f,  1.0f, -1.0f,
			1.0f, -1.0f, -1.0f,
		   -1.0f,  1.0f, -1.0f,
		   -1.0f, -1.0f, -1.0f,
		};
		AABBwireframeBuffer[0] = e_globBufAllocator.alloc(reinterpret_cast<char*>(cubeVertices), 24 * sizeof(float), 3, buf::GBF_NONE, buf::RESOURCE_NONE);
		AABBwireframeBuffer[1] = e_globBufAllocator.alloc(nullptr, MAX_OBJECTS * 6 * sizeof(float), 6, buf::GBF_NONE, buf::RESOURCE_UPLOAD);
		uint cubeIndicesLine[] = 
		{
			0, 1, 1, 3,
			3, 2, 2, 0,

			4, 5, 5, 7,
			7, 6, 6, 4,

			0, 4, 1, 5,
			2, 6, 3, 7,
		};
		AABBwireframeBuffer[2] = e_globBufAllocator.alloc(reinterpret_cast<char*>(cubeIndicesLine), 24 * sizeof(uint), 2, buf::GBF_NONE, buf::RESOURCE_NONE);
	}
#endif // #if ENGINE_DEBUG_DEBUGCAM

	{
		//create triangle vertex
        float triangleVertices[] =
        {
            0.0, 0.5, 0.0f,
            0.5, -0.5, 0.0f,
            0.0, -0.5, 0.0f,
        };

		triangleBuffer = e_globBufAllocator.alloc(reinterpret_cast<char*>(triangleVertices), 9 * sizeof(float), 3, buf::GBF_NONE, buf::RESOURCE_NONE);
	}

	{
		//create triangle vertex
		float triangleVertices[] =
		{
			-1.0,  3.0, 0.0f,
			 3.0, -1.0, 0.0f,
			-1.0, -1.0, 0.0f,
		};

		sceneTriangleBuffer = e_globBufAllocator.alloc(reinterpret_cast<char*>(triangleVertices), 9 * sizeof(float), 3, buf::GBF_NONE, buf::RESOURCE_NONE);
	}
}

void renderer::generateHZB()
{
	auto hzbCmdList = render::getCmdQueue(render::QUEUE_GRAPHIC)->getCmdList();

	render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(render::PSO_GENHZB);

	{
		GPU_EVENT(hzbCmdList.Get(), "Generate HZB");
		{
			GPU_EVENT(hzbCmdList.Get(), "HZB Copy Depth");

			CD3DX12_RESOURCE_BARRIER preCopyBarriers[2];

			preCopyBarriers[0] = fbDepth->getTransition(D3D12_RESOURCE_STATE_COPY_SOURCE);
			preCopyBarriers[1] = CD3DX12_RESOURCE_BARRIER::Transition(hzbDepth->getResource(), hzbMipState[0], D3D12_RESOURCE_STATE_COPY_DEST, 0);
			hzbMipState[0] = D3D12_RESOURCE_STATE_COPY_DEST;

			hzbCmdList->ResourceBarrier(2, preCopyBarriers);

			CD3DX12_TEXTURE_COPY_LOCATION srcLoc(fbDepth->getResource(), 0);
			CD3DX12_TEXTURE_COPY_LOCATION dstLoc(hzbDepth->getResource(), 0);

			hzbCmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

			CD3DX12_RESOURCE_BARRIER postCopyBarriers[2];

			postCopyBarriers[0] = fbDepth->getTransition(D3D12_RESOURCE_STATE_DEPTH_WRITE);
			postCopyBarriers[1] = CD3DX12_RESOURCE_BARRIER::Transition(hzbDepth->getResource(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 0);
			hzbMipState[0] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

			hzbCmdList->ResourceBarrier(2, postCopyBarriers);
		}

		const uint hzbWidth = e_globWindow.width();
		const uint hzbHeight = e_globWindow.height();
		for (uint m = 1; m < hzbMipCount; ++m)
		{
			GPU_EVENT(hzbCmdList.Get(), "genHZB Mip");

			CD3DX12_RESOURCE_BARRIER toUAV = CD3DX12_RESOURCE_BARRIER::Transition(hzbDepth->getResource(), hzbMipState[m], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, m);
			hzbMipState[m] = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
			hzbCmdList->ResourceBarrier(1, &toUAV);

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_HZB_SRC, hzbMipBuffer[m - 1], buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(UAV_HZB_DST, hzbMipBuffer[m], buf::GBF_UAV);

			const uint srcW = hzb::mipDim(hzbWidth, m - 1);
			const uint srcH = hzb::mipDim(hzbHeight, m - 1);
			const uint dstW = hzb::mipDim(hzbWidth, m);
			const uint dstH = hzb::mipDim(hzbHeight, m);

			uint texSize[4] = { srcW, srcH, dstW, dstH };
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_HZBCONST, 4, texSize);

			hzbCmdList->Dispatch((dstW + 7) / 8, (dstH + 7) / 8, 1);

			CD3DX12_RESOURCE_BARRIER toSRV = CD3DX12_RESOURCE_BARRIER::Transition(hzbDepth->getResource(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, m);
			hzbMipState[m] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
			hzbCmdList->ResourceBarrier(1, &toSRV);
		}
	}

	render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ hzbCmdList });

	render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();

	hzbReady = true;
}

void renderer::draw([[maybe_unused]] float dt)
{
	unsigned char* viewInfoDataPtr = nullptr;
	unsigned char* materialDataPtr = nullptr;
	const bool viewInfoMapped = viewInfoBuffer->mapBuffer(&viewInfoDataPtr);
	const bool materialMapped = materialBuffer->mapBuffer(&materialDataPtr);
	if (viewInfoMapped && materialMapped)
	{
		e_globWorld.uploadObjectInfo(viewInfoDataPtr, materialDataPtr);
	}
	if (viewInfoMapped)
	{
		viewInfoBuffer->unmapBuffer();
	}
	if (materialMapped)
	{
		materialBuffer->unmapBuffer();
	}

	const uint sghVersion = e_globWorld.getSghVersion();
	if (sghUploadedVersion != sghVersion)
	{
		unsigned char* sghStaticDataPtr = nullptr;
		if (sghStaticBuffer->mapBuffer(&sghStaticDataPtr))
		{
			e_globWorld.writeSghStatic(sghStaticDataPtr);
			sghStaticBuffer->unmapBuffer();
			sghUploadedVersion = sghVersion;
		}
	}

	world::sghFrameCounts sghCounts;
	unsigned char* sghFrameDataPtr = nullptr;
	if (sghUploadedVersion == sghVersion && sghFrameBuffer->mapBuffer(&sghFrameDataPtr))
	{
		sghCounts = e_globWorld.writeSghFrameLists(sghFrameDataPtr);
		sghFrameBuffer->unmapBuffer();
	}

	const uint sghGroupTotal = e_globWorld.getSghGroupTotal();
	const uint sghSlotTotal = e_globWorld.getSghSlotTotal();
	const uint instCullDispatchCount = (sghCounts.candidateBound + instlist::INST_CULL_THREADS - 1) / instlist::INST_CULL_THREADS;

	cullStatsData.groupsVisible = sghCounts.visibleGroups;
	cullStatsData.groupsTotal = sghGroupTotal;
	cullStatsData.leavesVisible = sghCounts.visibleLeaves;

#if ENGINE_DEBUG_CULLTEST
	const bool postHzbEnable = renderGuiSetting::hzbCullEnabled && !culldebug::getSwitches().disableHzb;
	const uint cullTestFlags = culldebug::shaderFlags();
#else
	const bool postHzbEnable = renderGuiSetting::hzbCullEnabled;
#endif // #if ENGINE_DEBUG_CULLTEST
	const bool hzbCullEnable = hzbReady && postHzbEnable && e_globWorld.getMainCam()->hasPrevViewProj();

#if ENGINE_DEBUG_CULLTEST
	const bool nodeHzbSwitchOn = renderGuiSetting::dagNodeHzbEnabled && !culldebug::getSwitches().disableNodeHzb;
#else
	const bool nodeHzbSwitchOn = renderGuiSetting::dagNodeHzbEnabled;
#endif // #if ENGINE_DEBUG_CULLTEST
	const bool nodeHzbPass1 = hzbCullEnable && nodeHzbSwitchOn;
	const bool nodeHzbPass2 = postHzbEnable && nodeHzbSwitchOn;
	const traversalParams traverseParams = resolveTraversalParams();
#if ENGINE_USE_MS
	const bool frameUsesMeshPath = resolveFrameMeshPath();
	const render::PSO_INDEX visBufferDrawPSO = frameUsesMeshPath ? render::PSO_VISBUFFERMESH : render::PSO_VISBUFFER;
#if ENGINE_DEBUG_CULLTEST
	cullTestFrameUsedMeshPath = frameUsesMeshPath;
#endif // #if ENGINE_DEBUG_CULLTEST
#else
	const render::PSO_INDEX visBufferDrawPSO = render::PSO_VISBUFFER;
#endif // ENGINE_USE_MS
#if ENGINE_DEBUG_CULLTEST
	cullTestNodeQueueCapacity = traverseParams.nodeCapacity;
	cullTestClusterQueueCapacity = traverseParams.clusterCapacity;
	cullTestDeferredCapacity = traverseParams.deferredCapacity;
	cullTestVisibleCapacity = traverseParams.visibleCapacity;
#endif // #if ENGINE_DEBUG_CULLTEST

	const auto sendSghCullData = [&](bool isPost, bool useHzb)
	{
		commandqueue* computeQueue = render::getCmdQueue(render::QUEUE_COMPUTE);

		computeQueue->sendData(SRV_SGHCULL_FRAME, sghFrameBuffer, buf::GBF_SRV);
		computeQueue->sendData(SRV_SGHCULL_STATIC, sghStaticBuffer, buf::GBF_SRV);
		computeQueue->sendData(UAV_SGHCULL_STATE, sghStateBuffer, buf::GBF_UAV);
		computeQueue->sendData(SRV_CULLING_HZB, hzbDepth, buf::GBF_SRV);
		computeQueue->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);

		uint hzbConsts[4] = { e_globWindow.width(), e_globWindow.height(), hzbMipCount, useHzb ? 1u : 0u };
		computeQueue->sendData(CBV_CULLING_HZBCONST, 4, hzbConsts);

		uint sghConsts[instlist::CULL_CONSTS_DWORDS] = { isPost ? 1u : 0u, sghCounts.visibleLeaves, sghCounts.visibleGroups, sghGroupTotal, sghSlotTotal };
		computeQueue->sendData(CBV_SGHCULL_CONSTS, instlist::CULL_CONSTS_DWORDS, sghConsts);
	};

	const auto recordQueueFill = [&](ID3D12GraphicsCommandList* fillCmdList, uint fillDwords)
	{
		commandqueue* computeQueue = render::getCmdQueue(render::QUEUE_COMPUTE);

		computeQueue->sendData(UAV_TRAVERSAL_BUFFER, traversalBuffer, buf::GBF_UAV);
		uint fillConsts[traversal::QUEUE_FILL_CONSTS_DWORDS] = { traversal::NODE_QUEUE_OFFSET, fillDwords, traversal::GROUP_WORK_OFFSET, traversal::MAX_GROUPS };
		computeQueue->sendData(CBV_CULLING_QUEUEFILL, traversal::QUEUE_FILL_CONSTS_DWORDS, fillConsts);

		fillCmdList->Dispatch((fillDwords + traversal::FILL_THREADS - 1) / traversal::FILL_THREADS, 1, 1);
	};

	const auto sendTraversalBindings = [&](bool nodeHzbEnable, bool clusterHzbEnable)
	{
		commandqueue* computeQueue = render::getCmdQueue(render::QUEUE_COMPUTE);

		computeQueue->sendData(UAV_TRAVERSAL_BUFFER, traversalBuffer, buf::GBF_UAV);
		computeQueue->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
		computeQueue->sendData(SRV_LOD_INFO_BUFFER, ubManager->lodInfoBuffer, buf::GBF_SRV);
		computeQueue->sendData(SRV_DAG_BVH_BUFFER, ubManager->dagBvhBuffer, buf::GBF_SRV);
		computeQueue->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
		computeQueue->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
		uint dagThresholdBits = std::bit_cast<uint>(dagErrorThreshold());
		computeQueue->sendData(CBV_CULLING_DAGLOD, 1, &dagThresholdBits);
		computeQueue->sendData(SRV_CULLING_HZB, hzbDepth, buf::GBF_SRV);
		uint hzbConsts[4] = { e_globWindow.width(), e_globWindow.height(), hzbMipCount, clusterHzbEnable ? 1u : 0u };
		computeQueue->sendData(CBV_CULLING_HZBCONST, 4, hzbConsts);
		uint clusterCullFlag = renderGuiSetting::clusterCullEnabled ? 1u : 0u;
		computeQueue->sendData(CBV_CULLING_DEBUG, 1, &clusterCullFlag);
		sendTraverseConsts(traverseParams, nodeHzbEnable);
#if ENGINE_DEBUG_CULLTEST
		uint traversalCullTestFlags = cullTestFlags;
		computeQueue->sendData(CBV_CULLING_TEST, 1, &traversalCullTestFlags);
#endif // #if ENGINE_DEBUG_CULLTEST
	};

	const auto sendTraverseSeedBindings = [&]()
	{
		commandqueue* computeQueue = render::getCmdQueue(render::QUEUE_COMPUTE);

		computeQueue->sendData(SRV_INSTANCE_LIST_BUFFER, instanceListBuffer, buf::GBF_SRV);
#if ENGINE_DEBUG_BUFFER
		computeQueue->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER
	};

	const auto sendClusterCullBindings = [&]()
	{
		commandqueue* computeQueue = render::getCmdQueue(render::QUEUE_COMPUTE);

		computeQueue->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
		computeQueue->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
		computeQueue->sendData(SRV_CLUSTER_BOUNDS_BUFFER, ubManager->clusterBoundBuffer, buf::GBF_SRV);
		computeQueue->sendData(SRV_CLUSTER_LODSELECT_BUFFER, ubManager->clusterLodSelectBuffer, buf::GBF_SRV);
		computeQueue->sendData(UAV_CLUSTERARGS_BUFFER, ubManager->vertexIDBuffer, buf::GBF_UAV);
		computeQueue->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
		computeQueue->sendData(UAV_CLUSTER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_UAV);
#if ENGINE_DEBUG_BUFFER
		computeQueue->sendDataIfReferenced(UAV_GLOBAL_DEBUG_BUFFER, outDebugBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER
	};

	const auto sendRasterArgsBindings = [&]()
	{
		commandqueue* computeQueue = render::getCmdQueue(render::QUEUE_COMPUTE);

		computeQueue->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
		sendTraverseConsts(traverseParams, false);
#if ENGINE_DEBUG_BUFFER
		computeQueue->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER
	};

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_INITCLUSTER);

		{
			GPU_EVENT(computeCmdList.Get(), "InitCluster");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_INSTCULL_LIST, instanceListBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_SGHCULL_STATE, sghStateBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_TRAVERSAL_BUFFER, traversalBuffer, buf::GBF_UAV);

#if ENGINE_DEBUG_CULLTEST
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendDataIfReferenced(UAV_GLOBAL_DEBUG_BUFFER, outDebugBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_CULLTEST

			computeCmdList->Dispatch(1, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_FILLCULLQUEUES);

		{
			GPU_EVENT(computeCmdList.Get(), "FillCullQueues");

			recordQueueFill(computeCmdList.Get(), traversal::FRAME_FILL_DWORDS);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_GROUPCULL);

		{
			GPU_EVENT(computeCmdList.Get(), "GroupCull");

			sendSghCullData(false, hzbCullEnable);

			if (sghCounts.visibleGroups > 0)
			{
				computeCmdList->Dispatch(sghCounts.visibleGroups, 1, 1);
			}
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_INSTCULL);

		{
			GPU_EVENT(computeCmdList.Get(), "InstCull");

			sendSghCullData(false, hzbCullEnable);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_INSTCULL_LIST, instanceListBuffer, buf::GBF_UAV);

			if (instCullDispatchCount > 0)
			{
				computeCmdList->Dispatch(instCullDispatchCount, 1, 1);
			}
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_TRAVERSESEED);

		{
			GPU_EVENT(computeCmdList.Get(), "TraverseSeed");

			sendTraversalBindings(nodeHzbPass1, hzbCullEnable);
			sendTraverseSeedBindings();

			computeCmdList->Dispatch(traversal::SEED_GROUPS, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_TRAVERSE);

		{
			GPU_EVENT(computeCmdList.Get(), "Traverse");

			sendTraversalBindings(nodeHzbPass1, hzbCullEnable);
			sendClusterCullBindings();

			computeCmdList->Dispatch(traverseParams.groups, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_WRITERASTERARGS);

		{
			GPU_EVENT(computeCmdList.Get(), "WriteRasterArgs");

			sendRasterArgsBindings();

			computeCmdList->Dispatch(1, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

#if ENGINE_USE_MS
	if (!frameUsesMeshPath)
#endif // ENGINE_USE_MS
	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_RASTERIZER);

		{
			GPU_EVENT(computeCmdList.Get(), "Rasterizer");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERARGS_BUFFER, ubManager->vertexIDBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISIBLE_TRI_BUFFER, visibleTriBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_SCREEN, 2, screenSize);

			uint triCullFlag = renderGuiSetting::triCullEnabled ? 1u : 0u;
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_RASTER_DEBUG, 1, &triCullFlag);

#if ENGINE_DEBUG_BUFFER
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendDataIfReferenced(UAV_GLOBAL_DEBUG_BUFFER, outDebugBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER

			computeCmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_RASTERIZER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), CLUSTER_SIZE_RASTER_DISPATCH_ARGS_BYTE_OFFSET, nullptr, 0);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

#if ENGINE_DEBUG_DEBUGCAM
	if (e_globWorld.getMainCam()->viewportType != cam::VIEWPORT_FULL)
	{
		auto cmdList = render::getCmdQueue(render::QUEUE_GRAPHIC)->getCmdList();

		render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(render::PSO_GBUFFERINDIRECT);

		gbufferDebugFB->openFB(cmdList, true);

		e_globWorld.setupCam(cmdList, false, true);

		{
			GPU_EVENT(cmdList.Get(), "Draw GBuffer (Debug Cam)");

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_GBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_GBUFFER_VISIBLE_TRIS, visibleTriBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_GBUFFER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);

			cmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_GBUFFERINDIRECT)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), CLUSTER_SIZE_DRAW_ARGS_BYTE_OFFSET, nullptr, 0);

			gbufferDebugFB->closeFB(cmdList);
		}

		render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });

		render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();
	}
#endif // #if ENGINE_DEBUG_DEBUGCAM

	auto cmdList = render::getCmdQueue(render::QUEUE_GRAPHIC)->getCmdList();

	render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(visBufferDrawPSO);

#if ENGINE_DEBUG_CLEARGBUFFER
	{
		GPU_EVENT(cmdList.Get(), "ClearGBuffer");
		gbufferClearFB->openFB(cmdList, true);
		gbufferClearFB->closeFB(cmdList);
	}
#endif // #if ENGINE_DEBUG_CLEARGBUFFER

	visBufferFB->openFB(cmdList, true);

	e_globWorld.setupCam(cmdList, true, true);

#if ENGINE_USE_MS
	if (frameUsesMeshPath)
	{
		GPU_EVENT(cmdList.Get(), "Draw GBuffer (Mesh)");

		recordVisBufferMeshDispatch(cmdList);
	}
	else
#endif // ENGINE_USE_MS
	{
		GPU_EVENT(cmdList.Get(), "Draw GBuffer");

		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_VISIBLE_TRIS, visibleTriBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);

		cmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_VISBUFFER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), CLUSTER_SIZE_DRAW_ARGS_BYTE_OFFSET, nullptr, 0);
	}

	visBufferFB->closeFB(cmdList);

	render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });

	render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();

	generateHZB();

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_GROUPCULL);

		{
			GPU_EVENT(computeCmdList.Get(), "GroupCull (Post)");

			sendSghCullData(true, postHzbEnable);

			if (sghCounts.visibleGroups > 0)
			{
				computeCmdList->Dispatch(sghCounts.visibleGroups, 1, 1);
			}
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_INSTCULL);

		{
			GPU_EVENT(computeCmdList.Get(), "InstCull (Post)");

			sendSghCullData(true, postHzbEnable);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_INSTCULL_LIST, instanceListBuffer, buf::GBF_UAV);

			if (instCullDispatchCount > 0)
			{
				computeCmdList->Dispatch(instCullDispatchCount, 1, 1);
			}
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_PREPPOSTARGS);

		{
			GPU_EVENT(computeCmdList.Get(), "PrepPostArgs");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_TRAVERSAL_BUFFER, traversalBuffer, buf::GBF_UAV);

			computeCmdList->Dispatch(1, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_FILLCULLQUEUES);

		{
			GPU_EVENT(computeCmdList.Get(), "FillCullQueues (Post)");

			recordQueueFill(computeCmdList.Get(), traversal::PASS2_FILL_DWORDS);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_TRAVERSESEEDPOST);

		{
			GPU_EVENT(computeCmdList.Get(), "TraverseSeed (Post)");

			sendTraversalBindings(nodeHzbPass2, postHzbEnable);
			sendTraverseSeedBindings();

			computeCmdList->Dispatch(traversal::SEED_GROUPS, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_TRAVERSEPOST);

		{
			GPU_EVENT(computeCmdList.Get(), "Traverse (Post)");

			sendTraversalBindings(nodeHzbPass2, postHzbEnable);
			sendClusterCullBindings();

			computeCmdList->Dispatch(traverseParams.groups, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_WRITERASTERARGS);

		{
			GPU_EVENT(computeCmdList.Get(), "WriteRasterArgs (Post)");

			sendRasterArgsBindings();

			computeCmdList->Dispatch(1, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

#if ENGINE_USE_MS
	if (!frameUsesMeshPath)
#endif // ENGINE_USE_MS
	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_RASTERIZER);

		{
			GPU_EVENT(computeCmdList.Get(), "Rasterizer (Post)");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERARGS_BUFFER, ubManager->vertexIDBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISIBLE_TRI_BUFFER, visibleTriBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_SCREEN, 2, screenSize);

			uint triCullPostFlag = renderGuiSetting::triCullEnabled ? 1u : 0u;
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_RASTER_DEBUG, 1, &triCullPostFlag);

#if ENGINE_DEBUG_BUFFER
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendDataIfReferenced(UAV_GLOBAL_DEBUG_BUFFER, outDebugBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER

			computeCmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_RASTERIZER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), CLUSTER_SIZE_RASTER_DISPATCH_ARGS_BYTE_OFFSET, nullptr, 0);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(visBufferDrawPSO);

		visBufferFB->openFB(cmdList, false);

		e_globWorld.setupCam(cmdList, true, true);

#if ENGINE_USE_MS
		if (frameUsesMeshPath)
		{
			GPU_EVENT(cmdList.Get(), "Draw GBuffer (Mesh, Post)");

			recordVisBufferMeshDispatch(cmdList);
		}
		else
#endif // ENGINE_USE_MS
		{
			GPU_EVENT(cmdList.Get(), "Draw GBuffer (Post)");

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_VISIBLE_TRIS, visibleTriBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);

			cmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_VISBUFFER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), CLUSTER_SIZE_DRAW_ARGS_BYTE_OFFSET, nullptr, 0);
		}

		visBufferFB->closeFB(cmdList);

		render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });

		render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();
	}

	generateHZB();

#if ENGINE_USE_MS
	if (frameUsesMeshPath && !meshShaderFirstFrameLogged)
	{
		TC_LOG_INFO("[MeshShader] first mesh-path frame drawn (DispatchMesh: task + mesh)");
		meshShaderFirstFrameLogged = true;
	}
#endif // ENGINE_USE_MS

#if ENGINE_DEBUG_STATS
	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		buffer* statsReadback = debugSubsystem.getDebugReadBackBuffer();
		if (statsReadback != nullptr)
		{
			render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_RASTERIZER);
			{
				GPU_EVENT(computeCmdList.Get(), "Copy DebugStats Readback");

				CD3DX12_RESOURCE_BARRIER toCopySrc = CD3DX12_RESOURCE_BARRIER::Transition(
					debugStatsBuffer->getResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
				computeCmdList->ResourceBarrier(1, &toCopySrc);

				computeCmdList->CopyBufferRegion(statsReadback->getResource(), 0, debugStatsBuffer->getResource(), 0, render::DEBUG_READBACK_STATS_BYTES);

				CD3DX12_RESOURCE_BARRIER statsToCommon = CD3DX12_RESOURCE_BARRIER::Transition(
					debugStatsBuffer->getResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
				computeCmdList->ResourceBarrier(1, &statsToCommon);

				CD3DX12_RESOURCE_BARRIER instToCopySrc = CD3DX12_RESOURCE_BARRIER::Transition(
					instanceListBuffer->getResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
				computeCmdList->ResourceBarrier(1, &instToCopySrc);

				computeCmdList->CopyBufferRegion(statsReadback->getResource(), render::DEBUG_READBACK_INSTCULL_OFFSET,
					instanceListBuffer->getResource(), 0, render::DEBUG_READBACK_INSTCULL_BYTES);

				CD3DX12_RESOURCE_BARRIER instToCommon = CD3DX12_RESOURCE_BARRIER::Transition(
					instanceListBuffer->getResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
				computeCmdList->ResourceBarrier(1, &instToCommon);

				CD3DX12_RESOURCE_BARRIER sghToCopySrc = CD3DX12_RESOURCE_BARRIER::Transition(
					sghStateBuffer->getResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
				computeCmdList->ResourceBarrier(1, &sghToCopySrc);

				computeCmdList->CopyBufferRegion(statsReadback->getResource(), render::DEBUG_READBACK_SGHCULL_OFFSET,
					sghStateBuffer->getResource(), 0, render::DEBUG_READBACK_SGHCULL_BYTES);

				CD3DX12_RESOURCE_BARRIER sghToCommon = CD3DX12_RESOURCE_BARRIER::Transition(
					sghStateBuffer->getResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
				computeCmdList->ResourceBarrier(1, &sghToCommon);

				CD3DX12_RESOURCE_BARRIER traversalToCopySrc = CD3DX12_RESOURCE_BARRIER::Transition(
					traversalBuffer->getResource(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
				computeCmdList->ResourceBarrier(1, &traversalToCopySrc);

				computeCmdList->CopyBufferRegion(statsReadback->getResource(), render::DEBUG_READBACK_TRAVERSAL_OFFSET,
					traversalBuffer->getResource(), 0, render::DEBUG_READBACK_TRAVERSAL_BYTES);

				CD3DX12_RESOURCE_BARRIER traversalToCommon = CD3DX12_RESOURCE_BARRIER::Transition(
					traversalBuffer->getResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
				computeCmdList->ResourceBarrier(1, &traversalToCommon);
			}

			render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

			render::getCmdQueue(render::QUEUE_COMPUTE)->flush();

			{
				unsigned char* statsPtr = nullptr;
				if (statsReadback->mapReadbackBuffer(&statsPtr, render::DEBUG_READBACK_TRAVERSAL_OFFSET + render::DEBUG_READBACK_TRAVERSAL_BYTES))
				{
					static_assert(render::DEBUG_READBACK_STATS_BYTES == cullslots::DEBUG_STATS_SLOT_COUNT * sizeof(uint), "stats readback mirrors debugStatsBuffer");
					static_assert(render::DEBUG_READBACK_TRAVERSAL_BYTES == traversal::HEADER_BYTES, "traversal readback mirrors the traversal header");
					static_assert(render::DEBUG_READBACK_STATS_BYTES <= render::DEBUG_READBACK_INSTCULL_OFFSET, "stats readback must not overlap the instance-cull copy");
					uint slots[render::DEBUG_READBACK_STATS_BYTES / sizeof(uint)] = {};
					memcpy(slots, statsPtr, render::DEBUG_READBACK_STATS_BYTES);

					uint instCounts[2] = {};
					memcpy(instCounts, statsPtr + render::DEBUG_READBACK_INSTCULL_OFFSET, sizeof(instCounts));

						uint sghCounters[3] = {};
						memcpy(sghCounters, statsPtr + render::DEBUG_READBACK_SGHCULL_OFFSET, sizeof(sghCounters));

					traversalEndState endState;
					memcpy(endState.header.data(), statsPtr + render::DEBUG_READBACK_TRAVERSAL_OFFSET, render::DEBUG_READBACK_TRAVERSAL_BYTES);

					statsReadback->unmapReadbackBuffer();

					constexpr uint PASS1 = cullslots::STAT_PASS1_SNAPSHOT_BASE_SLOT;
					cullStatsData.pass1.clusterCandidates = slots[PASS1 + cullslots::STAT_CLUSTER_CANDIDATE_SLOT];
					cullStatsData.pass1.clusterFrustumCulled = slots[PASS1 + cullslots::STAT_FRUSTUM_CULLED_SLOT];
					cullStatsData.pass1.clusterOccluded = slots[PASS1 + cullslots::STAT_HZB_OCCLUDED_SLOT];
					cullStatsData.pass1.clusterSurvivors = slots[PASS1 + cullslots::STAT_SURVIVOR_SLOT];
					cullStatsData.pass1.triCandidates = slots[PASS1 + cullslots::STAT_TRI_CANDIDATE_SLOT];
					cullStatsData.pass1.triSurvivors = slots[PASS1 + cullslots::STAT_TRI_SURVIVOR_SLOT];
					cullStatsData.pass1.visibleDropped = slots[PASS1 + cullslots::STAT_VISIBLE_DROPPED_SLOT];

					cullStatsData.pass2.clusterCandidates = slots[cullslots::STAT_CLUSTER_CANDIDATE_SLOT];
					cullStatsData.pass2.clusterFrustumCulled = slots[cullslots::STAT_FRUSTUM_CULLED_SLOT];
					cullStatsData.pass2.clusterOccluded = slots[cullslots::STAT_HZB_OCCLUDED_SLOT];
					cullStatsData.pass2.clusterSurvivors = slots[cullslots::STAT_SURVIVOR_SLOT];
					cullStatsData.pass2.triCandidates = slots[cullslots::STAT_TRI_CANDIDATE_SLOT];
					cullStatsData.pass2.triSurvivors = slots[cullslots::STAT_TRI_SURVIVOR_SLOT];
					cullStatsData.pass2.visibleDropped = slots[cullslots::STAT_VISIBLE_DROPPED_SLOT];

					cullStatsData.instancesTotal = e_globWorld.objectNum;
					cullStatsData.instancesPass1 = instCounts[0];
					cullStatsData.instancesPass2 = instCounts[1];
						cullStatsData.sghMembersPass1 = sghCounters[0];
						cullStatsData.sghPass2Candidates = sghCounters[1];
						cullStatsData.sghGroupsDeferred = sghCounters[2];
					cullStatsData.hzbActive = hzbCullEnable;

					dagPassStats& traverse1 = cullStatsData.dag.pass1;
					traverse1.bvhInstances = slots[dagstats::P1_BVH_INSTANCES];
					traverse1.seedNodes = slots[dagstats::P1_SEED_NODES];
					traverse1.nodesTested = slots[dagstats::P1_NODES_TESTED];
					traverse1.clustersEmitted = slots[dagstats::P1_CLUSTERS_EMITTED];
					traverse1.iterations = slots[dagstats::P1_ITERATIONS];
					traverse1.items = slots[dagstats::P1_ITEMS];
					traverse1.emptyPolls = slots[dagstats::P1_EMPTY_POLLS];
					traverse1.groupsWithWork = slots[dagstats::P1_GROUPS_WITH_WORK];
					traverse1.iterationCapHit = slots[dagstats::P1_ITERATION_CAP_HIT];
					traverse1.nodeQueueDropped = slots[dagstats::P1_NODE_QUEUE_DROPPED];
					traverse1.clusterQueueDropped = slots[dagstats::P1_CLUSTER_QUEUE_DROPPED];

					dagPassStats& traverse2 = cullStatsData.dag.pass2;
					traverse2.bvhInstances = slots[dagstats::P2_BVH_INSTANCES];
					traverse2.seedNodes = slots[dagstats::P2_SEED_NODES];
					traverse2.nodesTested = slots[dagstats::P2_NODES_TESTED];
					traverse2.clustersEmitted = slots[dagstats::P2_CLUSTERS_EMITTED];
					traverse2.iterations = slots[dagstats::P2_ITERATIONS];
					traverse2.items = slots[dagstats::P2_ITEMS];
					traverse2.emptyPolls = slots[dagstats::P2_EMPTY_POLLS];
					traverse2.groupsWithWork = slots[dagstats::P2_GROUPS_WITH_WORK];
					traverse2.iterationCapHit = slots[dagstats::P2_ITERATION_CAP_HIT];
					traverse2.nodeQueueDropped = slots[dagstats::P2_NODE_QUEUE_DROPPED];
					traverse2.clusterQueueDropped = slots[dagstats::P2_CLUSTER_QUEUE_DROPPED];

					cullStatsData.dag.nodesHzbDeferred = slots[dagstats::P1_NODES_HZB_DEFERRED];
					cullStatsData.dag.deferListFull = slots[dagstats::P1_DEFER_LIST_FULL];
					cullStatsData.dag.nodesHzbCulled = slots[dagstats::P2_NODES_HZB_CULLED];
					cullStatsData.dag.nodesRevived = slots[dagstats::P2_NODES_REVIVED];
					cullStatsData.dag.guardRejected = slots[dagstats::GUARD_REJECTED];

					endState.p1ClusterDropped = traverse1.clusterQueueDropped;
					endState.p2ClusterDropped = traverse2.clusterQueueDropped;
					endState.p2NodeDropped = traverse2.nodeQueueDropped;
					endState.deferListFull = cullStatsData.dag.deferListFull;
					endState.p1Survivors = cullStatsData.pass1.clusterSurvivors;
					endState.p2Survivors = cullStatsData.pass2.clusterSurvivors;
					endState.iterationCapHits = traverse1.iterationCapHit + traverse2.iterationCapHit;
					checkTraversalInvariants(endState, traverseParams);

					const uint nodeDropped = traverse1.nodeQueueDropped + traverse2.nodeQueueDropped;
					const uint clusterDropped = traverse1.clusterQueueDropped + traverse2.clusterQueueDropped;
					const uint visibleDropped = cullStatsData.pass1.visibleDropped + cullStatsData.pass2.visibleDropped;
					if (nodeDropped != 0 || clusterDropped != 0 || visibleDropped != 0 || cullStatsData.dag.deferListFull != 0 || cullStatsData.dag.guardRejected != 0 || endState.iterationCapHits != 0)
					{
						if (!traverseDropsActive || (clusterStatsFrameCounter % 60) == 0)
						{
							TC_LOG_WARNING(std::format("[Traverse] drops: node={} clusterP1={} clusterP2={} visibleP1={} visibleP2={} deferListFull={} guardRejected={} iterationCap={}",
								nodeDropped, traverse1.clusterQueueDropped, traverse2.clusterQueueDropped, cullStatsData.pass1.visibleDropped, cullStatsData.pass2.visibleDropped,
								cullStatsData.dag.deferListFull, cullStatsData.dag.guardRejected, endState.iterationCapHits).c_str());
						}
						traverseDropsActive = true;
					}
					else if (traverseDropsActive)
					{
						TC_LOG_INFO("[Traverse] drops cleared");
						traverseDropsActive = false;
					}

					const float survivorTotal =(float)(cullStatsData.pass1.clusterSurvivors + cullStatsData.pass2.clusterSurvivors);
					const float triSurvivorTotal =(float)(cullStatsData.pass1.triSurvivors + cullStatsData.pass2.triSurvivors);

					cullStatsHistoryHead = (cullStatsHistoryHead + 1) % CULLSTATS_HISTORY;
					clusterSurvivorHistory[cullStatsHistoryHead] = survivorTotal;
					triSurvivorHistory[cullStatsHistoryHead] = triSurvivorTotal;

					if ((clusterStatsFrameCounter % 60) == 0)
					{
						char statsLog[2048];
						snprintf(statsLog, sizeof(statsLog),
							"[ClusterStats] pass1: candidates=%u frustumCulled=%u occluded=%u survivors=%u triCandidates=%u triSurvivors=%u visibleDropped=%u | pass2: candidates=%u frustumCulled=%u occluded=%u survivors=%u triCandidates=%u triSurvivors=%u visibleDropped=%u | instances total=%u pass1=%u pass2=%u hzbEnabled=%u groups=%u leaves=%u members1=%u pass2Candidates=%u groupsDeferred=%u",
							cullStatsData.pass1.clusterCandidates, cullStatsData.pass1.clusterFrustumCulled, cullStatsData.pass1.clusterOccluded, cullStatsData.pass1.clusterSurvivors, cullStatsData.pass1.triCandidates, cullStatsData.pass1.triSurvivors, cullStatsData.pass1.visibleDropped,
							cullStatsData.pass2.clusterCandidates, cullStatsData.pass2.clusterFrustumCulled, cullStatsData.pass2.clusterOccluded, cullStatsData.pass2.clusterSurvivors, cullStatsData.pass2.triCandidates, cullStatsData.pass2.triSurvivors, cullStatsData.pass2.visibleDropped,
							cullStatsData.instancesTotal, cullStatsData.instancesPass1, cullStatsData.instancesPass2, cullStatsData.hzbActive ? 1u : 0u,
							cullStatsData.groupsVisible, cullStatsData.leavesVisible,
							cullStatsData.sghMembersPass1, cullStatsData.sghPass2Candidates, cullStatsData.sghGroupsDeferred);
						TC_LOG_INFO(statsLog);

						TC_LOG_INFO(std::format("[TraverseStats] p1: seedNodes={} tested={} emitted={} iterations={} items={} itemsPerIteration={:.2f} emptyPolls={} groupsWithWork={} nodeHzbRate={:.3f} nodeDropped={} clusterDropped={} visibleDropped={} | p2: seedNodes={} tested={} emitted={} iterations={} items={} itemsPerIteration={:.2f} emptyPolls={} groupsWithWork={} nodeHzbRate={:.3f} nodeDropped={} clusterDropped={} visibleDropped={} | hzbDeferred={} hzbCulled={} revived={} deferListFull={} guardRejected={} iterationCap={}",
							traverse1.seedNodes, traverse1.nodesTested, traverse1.clustersEmitted, traverse1.iterations, traverse1.items, itemsPerIteration(traverse1.items, traverse1.iterations),
							traverse1.emptyPolls, traverse1.groupsWithWork, dagNodeHzbRate(cullStatsData.dag.nodesHzbDeferred, traverse1.nodesTested), traverse1.nodeQueueDropped, traverse1.clusterQueueDropped, cullStatsData.pass1.visibleDropped,
							traverse2.seedNodes, traverse2.nodesTested, traverse2.clustersEmitted, traverse2.iterations, traverse2.items, itemsPerIteration(traverse2.items, traverse2.iterations),
							traverse2.emptyPolls, traverse2.groupsWithWork, dagNodeHzbRate(cullStatsData.dag.nodesHzbCulled, traverse2.nodesTested), traverse2.nodeQueueDropped, traverse2.clusterQueueDropped, cullStatsData.pass2.visibleDropped,
							cullStatsData.dag.nodesHzbDeferred, cullStatsData.dag.nodesHzbCulled, cullStatsData.dag.nodesRevived,
							cullStatsData.dag.deferListFull, cullStatsData.dag.guardRejected, endState.iterationCapHits).c_str());
					}
				}
				else
				{
					TC_LOG_ERROR("Failed to map DebugStats readback buffer");
				}
			}
		}

		++clusterStatsFrameCounter;

#if ENGINE_DEBUG_CULLTEST
		if (culldebug::getSwitches().capture)
		{
			readbackCullTest();
		}
#endif // #if ENGINE_DEBUG_CULLTEST
	}
#endif // ENGINE_DEBUG_STATS

	// ===== VisBuffer Material Pixel Counting =====
	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_VISBUFFERINITMATERIALCOUNT);

		{
			GPU_EVENT(computeCmdList.Get(), "VisBufferInitMaterialCount");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MATCOUNTS, materialPixelCountsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_ARGS, materialPixelArgsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_BLOCKCURSOR, materialBlockCursorBuffer, buf::GBF_UAV);

			computeCmdList->Dispatch(1, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_VISBUFFERMATERIALCOUNT);

		{
			GPU_EVENT(computeCmdList.Get(), "VisBufferMaterialCount");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_VISID, gbufferFB->getFBO(4), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_DEPTH, hzbMipBuffer[0], buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MATCOUNTS, materialPixelCountsBuffer, buf::GBF_UAV);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_SCREEN, 2, screenSize);

			const uint width = e_globWindow.width();
			const uint height = e_globWindow.height();
			computeCmdList->Dispatch(((width + 1) / 2 + 7) / 8, ((height + 1) / 2 + 7) / 8, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_VISBUFFERMATERIALOFFSET);

		{
			GPU_EVENT(computeCmdList.Get(), "VisBufferMaterialOffset");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MATCOUNTS, materialPixelCountsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MEMOFFSET, materialMemoryOffsetBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_ARGS, materialPixelArgsBuffer, buf::GBF_UAV);

			computeCmdList->Dispatch(4, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_VISBUFFERPIXELINFO);

		{
			GPU_EVENT(computeCmdList.Get(), "VisBufferPixelInfo");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_VISID, gbufferFB->getFBO(4), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_DEPTH, hzbMipBuffer[0], buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MATCOUNTS, materialPixelCountsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MEMOFFSET, materialMemoryOffsetBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_BLOCKCURSOR, materialBlockCursorBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_PIXELINFO, materialPixelInfoBuffer, buf::GBF_UAV);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_SCREEN, 2, screenSize);

			const uint quadW = (e_globWindow.width() + 1) / 2;
			const uint quadH = (e_globWindow.height() + 1) / 2;
			computeCmdList->Dispatch((quadW + 7) / 8, (quadH + 3) / 4, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_VISBUFFERGBUFFERARGS);

		{
			GPU_EVENT(computeCmdList.Get(), "VisBufferGbufferArgs");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MATCOUNTS, materialPixelCountsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_GBUFFERARGS, materialGbufferArgsBuffer, buf::GBF_UAV);

			computeCmdList->Dispatch(4, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_VISBUFFERGBUFFER);

		{
			GPU_EVENT(computeCmdList.Get(), "VisBufferGbuffer");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_VISID, gbufferFB->getFBO(4), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_DEPTH, hzbMipBuffer[0], buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_HEADER_BUFFER, ubManager->meshletHeaderBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_VERTEX_BUFFER, ubManager->meshletVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHLET_TRIANGLE_BUFFER, ubManager->meshletTriangleBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MATCOUNTS, materialPixelCountsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_MEMOFFSET, materialMemoryOffsetBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_PIXELINFO, materialPixelInfoBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_POSITION, gbufferPositionTex, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISBUFFER_NORMAL, gbufferNormalTex, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_SCREEN, 2, screenSize);

			computeCmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_VISBUFFERGBUFFER)->getCmdSignature(),
				MAX_OBJECTS, materialGbufferArgsBuffer->getResource(), 0, nullptr, 0);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_SSAO);

		{
			GPU_EVENT(computeCmdList.Get(), "Draw SSAO");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LIGHT_POSITION, gbufferPositionTex, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LIGHT_NORM, gbufferNormalTex, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_SSAO_DEPTH, hzbMipBuffer[0], buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_SSAO, ssaoTex[0], buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_AOCONST, 4, &renderGuiSetting::aoConstants);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_SCREEN, 2, screenSize);

			computeCmdList->Dispatch(e_globWindow.width() / 8, e_globWindow.height() / 8, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	for(uint i = 0; i < 2; ++i)
	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO((render::PSO_INDEX)((uint)render::PSO_SSAOBLURX + i));

		{
#if ENGINE_DEBUG_GPUEVENT
			prof::ScopedGPUEvent ssaoBlurEvent(computeCmdList.Get(),
				(i == 0) ? prof::eventID<"SSAO_BlurHorizontal"> : prof::eventID<"SSAO_BlurVertical">);
#endif // ENGINE_DEBUG_GPUEVENT

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LIGHT_POSITION, gbufferPositionTex, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LIGHT_NORM, gbufferNormalTex, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_SSAO, ssaoTex[i], buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_SSAOBLUR, ssaoTex[i + 1], buf::GBF_UAV);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_SCREEN, 2, screenSize);

			computeCmdList->Dispatch(e_globWindow.width() / 8, e_globWindow.height() / 8, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(render::PSO_PBR);

	{
		GPU_EVENT(cmdList.Get(), "Draw light");

		swapchainFB[frameIndex]->openFB(cmdList, true);

#if ENGINE_DEBUG_DEBUGCAM
		if (e_globWorld.getMainCam()->viewportType != cam::VIEWPORT_FULL)
		{
			GPU_EVENT(cmdList.Get(), "PBR Debug View");

			e_globWorld.setupCam(cmdList, false, false);

			setVertexBuffer(cmdList, 0, sceneTriangleBuffer);

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_POSITION, gbufferDebugFB->getFBO(0), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_NORM, gbufferDebugFB->getFBO(1), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_VISID, gbufferDebugFB->getFBO(4), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_DEBUG, gbufferDebugFB->getFBO(3), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MATERIAL_BUFFER, materialBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_AO, ssaoTex[2], buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_GUIDEBUG, 2, &renderGuiSetting::guiDebug);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_SCREEN, 2, screenSize);

			cmdList->DrawInstanced(3, 1, 0, 0);
		}
#endif // #if ENGINE_DEBUG_DEBUGCAM

		{
			GPU_EVENT(cmdList.Get(), "PBR");

			e_globWorld.setupCam(cmdList, true, false);

			setVertexBuffer(cmdList, 0, sceneTriangleBuffer);

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_POSITION, gbufferPositionTex, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_NORM, gbufferNormalTex, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_VISID, gbufferFB->getFBO(4), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_DEBUG, gbufferFB->getFBO(3), buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MATERIAL_BUFFER, materialBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LIGHT_AO, ssaoTex[2], buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_GUIDEBUG, 2, &renderGuiSetting::guiDebug);
			uint screenSize[2] = { e_globWindow.width(), e_globWindow.height() };
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(CBV_SCREEN, 2, screenSize);

			cmdList->DrawInstanced(3, 1, 0, 0);
		}

		transitionHZBForGui(cmdList);

#if ENGINE_DEBUG_RESOURCEVIEW
		render::updateTexturePreview();
#endif // ENGINE_DEBUG_RESOURCEVIEW

		{
			GPU_EVENT(cmdList.Get(), "ImGui");

			gui::render(cmdList.Get());
		}

		swapchainFB[frameIndex]->closeFB(cmdList);
	}

	render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });

	render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();

	if(renderGuiSetting::guiDebug.AABBDraw)
	{
		uint aabbCount = 0;
		unsigned char* aabbGPUAddress = nullptr;
		const bool aabbMapped = AABBwireframeBuffer[1]->mapBuffer(&aabbGPUAddress);

		aabbCount = aabbMapped ? e_globWorld.writeInstanceBounds(aabbGPUAddress) : 0u;

		if (aabbMapped)
		{
			AABBwireframeBuffer[1]->unmapBuffer();
		}

		render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(render::PSO_AABBDEBUGDRAW);

		{
			GPU_EVENT(cmdList.Get(), "Draw AABB");

			swapchainFB[frameIndex]->openFB(cmdList, false);

			e_globWorld.setupCam(cmdList, true, false);

			cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);

			setVertexBuffer(cmdList, 0, AABBwireframeBuffer[0]);
			setVertexBuffer(cmdList, 1, AABBwireframeBuffer[1]);
			setIndexBuffer(cmdList, AABBwireframeBuffer[2]);

			cmdList->DrawIndexedInstanced(24, aabbCount, 0, 0, 0);

			swapchainFB[frameIndex]->closeFB(cmdList);
		}

		render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });
	}

	TC_CONDITION(SUCCEEDED(swapChain->Present(vsync, 0)), "Failed to present the swapchain");

	//signal the queue graphics fence and wait for it.
	render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();
#if ENGINE_DEBUG_GPUPROF
	prof::endGPUProfFrame();
#endif // ENGINE_DEBUG_GPUPROF

	frameIndex = swapChain->GetCurrentBackBufferIndex();

#if defined(_DEBUG)
	drainDebugLayerMessages(device.Get());
#endif // #if defined(_DEBUG)
}

void renderer::drawWorld([[maybe_unused]] float dt)
{
}

void renderer::uploadMeshToUB(buffer* vertex, buffer* norm, meshData* meshdata, uint meshID, uint flags)
{
	ubManager->uploadMeshToUB(vertex, norm, meshdata, meshID, flags);
}

#if ENGINE_DEBUG_RESOURCEVIEW
bool renderer::getVideoMemoryInfo(DXGI_MEMORY_SEGMENT_GROUP group, UINT64& budget, UINT64& currentUsage) const
{
	if (adapter3 == nullptr)
	{
		return false;
	}

	DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
	const HRESULT hr = adapter3->QueryVideoMemoryInfo(0, group, &info);
	if (FAILED(hr))
	{
		return false;
	}

	budget = info.Budget;
	currentUsage = info.CurrentUsage;
	return true;
}
#endif // ENGINE_DEBUG_RESOURCEVIEW
