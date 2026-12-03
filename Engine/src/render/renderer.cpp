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

//TODO
uint vsync = 0;

uint frameIndex = 0;

renderer e_globRenderer;
renderBuf e_globGPUBuffer;

//TODO : Split this
constexpr uint COPYING_GPU_BUFFER_SIZE = 262144 * 8;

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
	bool clusterCullEnabled = true;
	bool triCullEnabled = true;
	float dagPixelError = DAG_DEFAULT_PIXEL_ERROR;
}

namespace
{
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
//	descriptor* clusteroffsetUAV = localClusterOffsetBuffer->getDesc(buf::GBF_UAV);
//	descriptor* clusteroffsetSRV = localClusterOffsetBuffer->getDesc(buf::GBF_SRV);
//	descriptor* meshInfoBufferSRV = ubManager->meshInfoBuffer->getDesc(buf::GBF_SRV);
//	descriptor* lodInfoBufferSRV = ubManager->lodInfoBuffer->getDesc(buf::GBF_SRV);
//	descriptor* clusterInfoBufferSRV = ubManager->clusterInfoBuffer->getDesc(buf::GBF_SRV);
//	descriptor* vertexIDBufferSRV = ubManager->vertexIDBuffer->getDesc(buf::GBF_SRV);
//	descriptor* vertexIDBufferUAV = ubManager->vertexIDBuffer->getDesc(buf::GBF_UAV);
//	descriptor* clusterBoundBufferSRV = ubManager->clusterBoundBuffer->getDesc(buf::GBF_SRV);
//	descriptor* viewInfoBufferSRV = viewInfoBuffer->getDesc(buf::GBF_SRV);
//#if	ENGINE_DEBUG_BUFFER
//	descriptor* outDebugBufferUAV = outDebugBuffer->getDesc(buf::GBF_UAV);
//#endif // #if ENGINE_DEBUG_BUFFER
//	descriptor* unifiedVertexBufferSRV = ubManager->unifiedVertexBuffer->getDesc(buf::GBF_SRV);
//	descriptor* unifiedIndexBufferSRV = ubManager->unifiedIndexBuffer->getDesc(buf::GBF_SRV);
//	descriptor* camDesc = e_globWorld.getMainCam()->getDesc();
//
//	render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
//	render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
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
	localClusterOffsetBuffer = e_globBufAllocator.alloc(nullptr, MAX_CLUSTERS * sizeof(uint) * 3, 1, buf::GBF_UAV | buf::GBF_SRV, 0);
	localClusterSizeBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * 24, 1, buf::GBF_UAV, 0);
	clusterIndirectionBuffer = e_globBufAllocator.alloc(nullptr, MAX_CLUSTERS * sizeof(uint), 1, buf::GBF_UAV | buf::GBF_SRV, 0);
	occludedClusterBuffer = e_globBufAllocator.alloc(nullptr, MAX_CLUSTERS * sizeof(uint) * 3, 1, buf::GBF_UAV | buf::GBF_SRV, 0);
	debugStatsBuffer = e_globBufAllocator.alloc(nullptr, sizeof(uint) * 32, 1, buf::GBF_UAV, 0);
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
}

bool renderer::createDevice(Microsoft::WRL::ComPtr<IDXGIFactory4> dxFactory, const Microsoft::WRL::ComPtr<IDXGIAdapter1>& adapter)
{
	factory = std::move(dxFactory);

	TC_CONDITIONB(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)) == S_OK, "Failed to create device");

#if defined(_DEBUG)
	Microsoft::WRL::ComPtr<ID3D12InfoQueue> pInfoQueue;
	if (SUCCEEDED(device.As(&pInfoQueue)))
	{
		pInfoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, TRUE);
		pInfoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
		pInfoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_WARNING, TRUE);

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
		render::getpipelinestate(render::PSO_CULLCLUSTER)->setCommandSignature(sigData[1]);
		render::getpipelinestate(render::PSO_RASTERIZER)->setCommandSignature(sigData[2]);
		render::getpipelinestate(render::PSO_CULLCLUSTER_POST)->setCommandSignature(sigData[1]);

		sigData[3].push_back({ D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT, CBV_VISBUFFER_MATERIALID, 1 });

		render::getpipelinestate(render::PSO_VISBUFFERGBUFFER)->setCommandSignature(sigData[3]);
	}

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

void renderer::guiCullingToggles()
{
	ImGui::Checkbox("HZB Cluster Occlusion", &renderGuiSetting::hzbCullEnabled);
	ImGui::Checkbox("Cluster Culling", &renderGuiSetting::clusterCullEnabled);
	ImGui::Checkbox("Triangle Culling", &renderGuiSetting::triCullEnabled);
	gui::editfloat("DAG Error (px)", 1, &renderGuiSetting::dagPixelError, 0.0f, 64.0f);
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

		ImGui::EndTable();
	}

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
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_LOD_INFO_BUFFER, ubManager->lodInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_CLUSTER_INFO_BUFFER, ubManager->clusterInfoBuffer, buf::GBF_SRV);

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
	const uint indexSize = 512 * 512 * sizeof(uint) * 3 * 2;
	buffer* terrainVert[3];
	//TODO : arbitrary size
	terrainVert[0] = e_globBufAllocator.alloc(nullptr, 513 * 513 * sizeof(float) * 4 * 3, 3, buf::GBF_SRV | buf::GBF_UAV, buf::RESOURCE_ONETIME);
	terrainVert[1] = e_globBufAllocator.alloc(nullptr, 513 * 513 * sizeof(float) * 4 * 3, 3, buf::GBF_SRV | buf::GBF_UAV, buf::RESOURCE_ONETIME);
	terrainVert[2] = e_globBufAllocator.alloc(nullptr, indexSize, 3, buf::GBF_SRV | buf::GBF_UAV, buf::RESOURCE_ONETIME);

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

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_GENTERRAININDEX);

		{
			GPU_EVENT(computeCmdList.Get(), "GenTerrainIndex");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_TERRAIN_INDEX, terrainVert[2], buf::GBF_UAV);

			computeCmdList->Dispatch(64, 64, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	meshData* newData = msh::setUpTerrain(indexSize);

	e_globRenderer.uploadMeshToUB(terrainVert[0], terrainVert[1], terrainVert[2], newData, msh::MESH_TERRAIN, MESH_INFO_FLAGS_TERRAIN);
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
	const uint uploadObjDispatchCount = (sghCounts.candidateBound + THREADS_NUM_CLUSTERS - 1) / THREADS_NUM_CLUSTERS;

	cullStatsData.groupsVisible = sghCounts.visibleGroups;
	cullStatsData.groupsTotal = sghGroupTotal;
	cullStatsData.leavesVisible = sghCounts.visibleLeaves;

	const bool hzbCullEnable = hzbReady && renderGuiSetting::hzbCullEnabled && e_globWorld.getMainCam()->hasPrevViewProj();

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

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_INITCLUSTER);

		{
			GPU_EVENT(computeCmdList.Get(), "InitCluster");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_INSTCULL_LIST, instanceListBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_SGHCULL_STATE, sghStateBuffer, buf::GBF_UAV);

			computeCmdList->Dispatch(1, 1, 1);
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

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_UPLOADLOCALOBJ);

		{
			GPU_EVENT(computeCmdList.Get(), "UploadLocalObj");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTEROFFSET_BUFFER, localClusterOffsetBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LOD_INFO_BUFFER, ubManager->lodInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_INSTANCE_LIST_BUFFER, instanceListBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_DAG_BVH_BUFFER, ubManager->dagBvhBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			uint uploadDagThresholdBits = std::bit_cast<uint>(dagErrorThreshold());
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_DAGLOD, 1, &uploadDagThresholdBits);
#if ENGINE_DEBUG_BUFFER
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER

			if (uploadObjDispatchCount > 0)
			{
				computeCmdList->Dispatch(uploadObjDispatchCount, 1, 1);
			}
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_PREPCULLARGS);

		{
			GPU_EVENT(computeCmdList.Get(), "PrepCullArgs");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);

			computeCmdList->Dispatch(1, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_CULLCLUSTER);

		{
			GPU_EVENT(computeCmdList.Get(), "CullCluster");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LOD_INFO_BUFFER, ubManager->lodInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_INFO_BUFFER, ubManager->clusterInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_ARGS_BUFFER, localClusterOffsetBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERARGS_BUFFER, ubManager->vertexIDBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_BOUNDS_BUFFER, ubManager->clusterBoundBuffer, buf::GBF_SRV);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CULLING_HZB, hzbDepth, buf::GBF_SRV);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_OCCLUDED_CLUSTERS, occludedClusterBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_UAV);

			uint hzbConsts[4] = { e_globWindow.width(), e_globWindow.height(), hzbMipCount, hzbCullEnable ? 1u : 0u };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_HZBCONST, 4, hzbConsts);

			uint clusterCullFlag = renderGuiSetting::clusterCullEnabled ? 1u : 0u;
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_DEBUG, 1, &clusterCullFlag);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_LODSELECT_BUFFER, ubManager->clusterLodSelectBuffer, buf::GBF_SRV);
			uint dagThresholdBits = std::bit_cast<uint>(dagErrorThreshold());
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_DAGLOD, 1, &dagThresholdBits);

#if ENGINE_DEBUG_BUFFER
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendDataIfReferenced(UAV_GLOBAL_DEBUG_BUFFER, outDebugBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER

			computeCmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_CULLCLUSTER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), sizeof(uint), nullptr, 0);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_RASTERIZER);

		{
			GPU_EVENT(computeCmdList.Get(), "Rasterizer");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERARGS_BUFFER, ubManager->vertexIDBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_VISIBLE_TRI_BUFFER, visibleTriBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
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

			computeCmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_RASTERIZER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), 16 * sizeof(uint), nullptr, 0);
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
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_GBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_GBUFFER_VISIBLE_TRIS, visibleTriBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_GBUFFER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);

			cmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_GBUFFERINDIRECT)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), 5 * sizeof(uint), nullptr, 0);

			gbufferDebugFB->closeFB(cmdList);
		}

		render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });

		render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();
	}
#endif // #if ENGINE_DEBUG_DEBUGCAM

	auto cmdList = render::getCmdQueue(render::QUEUE_GRAPHIC)->getCmdList();

	render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(render::PSO_VISBUFFER);

#if ENGINE_DEBUG_CLEARGBUFFER
	{
		GPU_EVENT(cmdList.Get(), "ClearGBuffer");
		gbufferClearFB->openFB(cmdList, true);
		gbufferClearFB->closeFB(cmdList);
	}
#endif // #if ENGINE_DEBUG_CLEARGBUFFER

	visBufferFB->openFB(cmdList, true);

	e_globWorld.setupCam(cmdList, true, true);

	{
		GPU_EVENT(cmdList.Get(), "Draw GBuffer");

		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_VISIBLE_TRIS, visibleTriBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
		render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);

		cmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_VISBUFFER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), 5 * sizeof(uint), nullptr, 0);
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

			sendSghCullData(true, renderGuiSetting::hzbCullEnabled);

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

			sendSghCullData(true, renderGuiSetting::hzbCullEnabled);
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

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_UPLOADPOSTOBJ);

		{
			GPU_EVENT(computeCmdList.Get(), "UploadPostObj");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_OCCLUDED_CLUSTERS, occludedClusterBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LOD_INFO_BUFFER, ubManager->lodInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_INSTANCE_LIST_BUFFER, instanceListBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_DAG_BVH_BUFFER, ubManager->dagBvhBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);
			uint uploadPostDagThresholdBits = std::bit_cast<uint>(dagErrorThreshold());
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_DAGLOD, 1, &uploadPostDagThresholdBits);
#if ENGINE_DEBUG_BUFFER
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER

			if (uploadObjDispatchCount > 0)
			{
				computeCmdList->Dispatch(uploadObjDispatchCount, 1, 1);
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

			computeCmdList->Dispatch(1, 1, 1);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

	{
		auto computeCmdList = render::getCmdQueue(render::QUEUE_COMPUTE)->getCmdList();

		render::getCmdQueue(render::QUEUE_COMPUTE)->bindPSO(render::PSO_CULLCLUSTER_POST);

		{
			GPU_EVENT(computeCmdList.Get(), "CullClusterPost");

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_LOD_INFO_BUFFER, ubManager->lodInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_INFO_BUFFER, ubManager->clusterInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_ARGS_BUFFER, occludedClusterBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERARGS_BUFFER, ubManager->vertexIDBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTERSIZE_BUFFER, localClusterSizeBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_BOUNDS_BUFFER, ubManager->clusterBoundBuffer, buf::GBF_SRV);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_PROJECTION, e_globWorld.getMainCam()->projectionBuffer, buf::GBF_CBV);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CULLING_HZB, hzbDepth, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CULLING_DEBUG_STATS, debugStatsBuffer, buf::GBF_UAV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(UAV_CLUSTER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_UAV);

			uint hzbPostConsts[4] = { e_globWindow.width(), e_globWindow.height(), hzbMipCount, renderGuiSetting::hzbCullEnabled ? 1u : 0u };
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_HZBCONST, 4, hzbPostConsts);

			uint clusterCullPostFlag = renderGuiSetting::clusterCullEnabled ? 1u : 0u;
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_DEBUG, 1, &clusterCullPostFlag);

			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_CLUSTER_LODSELECT_BUFFER, ubManager->clusterLodSelectBuffer, buf::GBF_SRV);
			uint dagThresholdPostBits = std::bit_cast<uint>(dagErrorThreshold());
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(CBV_CULLING_DAGLOD, 1, &dagThresholdPostBits);

#if ENGINE_DEBUG_BUFFER
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendDataIfReferenced(UAV_GLOBAL_DEBUG_BUFFER, outDebugBuffer, buf::GBF_UAV);
#endif // #if ENGINE_DEBUG_BUFFER

			computeCmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_CULLCLUSTER_POST)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), 13 * sizeof(uint), nullptr, 0);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();
	}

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
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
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

			computeCmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_RASTERIZER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), 16 * sizeof(uint), nullptr, 0);
		}

		render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

		render::getCmdQueue(render::QUEUE_COMPUTE)->flush();

#if ENGINE_DEBUG_STATS
		// End-of-frame debug-stats readback: at this point [0..7] hold pass-2's
		// live counters and [8..15] hold pass-1's snapshot taken by
		// prepPostArgs_cs earlier this frame. The compute list was already
		// Close()'d by the execute() above, so it must be reopened via
		// bindPSO before recording anything else into it.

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

				CD3DX12_RESOURCE_BARRIER toUAV = CD3DX12_RESOURCE_BARRIER::Transition(
					debugStatsBuffer->getResource(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
				computeCmdList->ResourceBarrier(1, &toUAV);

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
			}

			render::getCmdQueue(render::QUEUE_COMPUTE)->execute({ computeCmdList });

			render::getCmdQueue(render::QUEUE_COMPUTE)->flush();

			{
				unsigned char* statsPtr = nullptr;
				if (statsReadback->mapReadbackBuffer(&statsPtr, render::DEBUG_READBACK_SGHCULL_OFFSET + render::DEBUG_READBACK_SGHCULL_BYTES))
				{
					uint slots[render::DEBUG_READBACK_STATS_BYTES / sizeof(uint)] = {};
					memcpy(slots, statsPtr, render::DEBUG_READBACK_STATS_BYTES);

					uint instCounts[2] = {};
					memcpy(instCounts, statsPtr + render::DEBUG_READBACK_INSTCULL_OFFSET, sizeof(instCounts));

						uint sghCounters[3] = {};
						memcpy(sghCounters, statsPtr + render::DEBUG_READBACK_SGHCULL_OFFSET, sizeof(sghCounters));

					statsReadback->unmapReadbackBuffer();

					cullStatsData.pass1.clusterCandidates = slots[8];
					cullStatsData.pass1.clusterFrustumCulled = slots[9];
					cullStatsData.pass1.clusterOccluded = slots[10];
					cullStatsData.pass1.clusterSurvivors = slots[11];
					cullStatsData.pass1.triCandidates = slots[12];
					cullStatsData.pass1.triSurvivors = slots[13];
					cullStatsData.pass1.clusterWalkSkipped = slots[14];

					cullStatsData.pass2.clusterCandidates = slots[0];
					cullStatsData.pass2.clusterFrustumCulled = slots[1];
					cullStatsData.pass2.clusterOccluded = slots[2];
					cullStatsData.pass2.clusterSurvivors = slots[3];
					cullStatsData.pass2.triCandidates = slots[4];
					cullStatsData.pass2.triSurvivors = slots[5];
					cullStatsData.pass2.clusterWalkSkipped = slots[6];

					cullStatsData.instancesTotal = e_globWorld.objectNum;
					cullStatsData.instancesPass1 = instCounts[0];
					cullStatsData.instancesPass2 = instCounts[1];
						cullStatsData.sghMembersPass1 = sghCounters[0];
						cullStatsData.sghPass2Candidates = sghCounters[1];
						cullStatsData.sghGroupsDeferred = sghCounters[2];
					cullStatsData.hzbActive = hzbCullEnable;

					const float survivorTotal =(float)(cullStatsData.pass1.clusterSurvivors + cullStatsData.pass2.clusterSurvivors);
					const float triSurvivorTotal =(float)(cullStatsData.pass1.triSurvivors + cullStatsData.pass2.triSurvivors);

					cullStatsHistoryHead = (cullStatsHistoryHead + 1) % CULLSTATS_HISTORY;
					clusterSurvivorHistory[cullStatsHistoryHead] = survivorTotal;
					triSurvivorHistory[cullStatsHistoryHead] = triSurvivorTotal;

					if ((clusterStatsFrameCounter % 60) == 0)
					{
						char statsLog[768];
						snprintf(statsLog, sizeof(statsLog),
							"[ClusterStats] pass1: candidates=%u frustumCulled=%u occluded=%u survivors=%u triCandidates=%u triSurvivors=%u walkSkipped=%u | pass2: candidates=%u frustumCulled=%u occluded=%u survivors=%u triCandidates=%u triSurvivors=%u walkSkipped=%u | instances total=%u pass1=%u pass2=%u hzbEnabled=%u groups=%u leaves=%u members1=%u pass2Candidates=%u groupsDeferred=%u",
							cullStatsData.pass1.clusterCandidates, cullStatsData.pass1.clusterFrustumCulled, cullStatsData.pass1.clusterOccluded, cullStatsData.pass1.clusterSurvivors, cullStatsData.pass1.triCandidates, cullStatsData.pass1.triSurvivors, cullStatsData.pass1.clusterWalkSkipped,
							cullStatsData.pass2.clusterCandidates, cullStatsData.pass2.clusterFrustumCulled, cullStatsData.pass2.clusterOccluded, cullStatsData.pass2.clusterSurvivors, cullStatsData.pass2.triCandidates, cullStatsData.pass2.triSurvivors, cullStatsData.pass2.clusterWalkSkipped,
							cullStatsData.instancesTotal, cullStatsData.instancesPass1, cullStatsData.instancesPass2, cullStatsData.hzbActive ? 1u : 0u,
							cullStatsData.groupsVisible, cullStatsData.leavesVisible,
							cullStatsData.sghMembersPass1, cullStatsData.sghPass2Candidates, cullStatsData.sghGroupsDeferred);
						TC_LOG_INFO(statsLog);
					}
				}
				else
				{
					TC_LOG_ERROR("Failed to map DebugStats readback buffer");
				}
			}
		}

		++clusterStatsFrameCounter;
#endif // ENGINE_DEBUG_STATS
	}

	{
		render::getCmdQueue(render::QUEUE_GRAPHIC)->bindPSO(render::PSO_VISBUFFER);

		visBufferFB->openFB(cmdList, false);

		e_globWorld.setupCam(cmdList, true, true);

		{
			GPU_EVENT(cmdList.Get(), "Draw GBuffer (Post)");

			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_CLUSTERARGS, ubManager->vertexIDBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_VISIBLE_TRIS, visibleTriBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VISBUFFER_INDIRECTION, clusterIndirectionBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_VIEWINFO_BUFFER, viewInfoBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_GRAPHIC)->sendData(SRV_MESHINFO_BUFFER, ubManager->meshInfoBuffer, buf::GBF_SRV);

			cmdList->ExecuteIndirect(render::getpipelinestate(render::PSO_VISBUFFER)->getCmdSignature(), 1, localClusterSizeBuffer->getResource(), 5 * sizeof(uint), nullptr, 0);
		}

		visBufferFB->closeFB(cmdList);

		render::getCmdQueue(render::QUEUE_GRAPHIC)->execute({ cmdList });

		render::getCmdQueue(render::QUEUE_GRAPHIC)->flush();
	}

	generateHZB();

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
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VISBUFFER_VISIBLE_TRIS, visibleTriBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_VERTEX_BUFFER, ubManager->unifiedVertexBuffer, buf::GBF_SRV);
			render::getCmdQueue(render::QUEUE_COMPUTE)->sendData(SRV_INDEX_BUFFER, ubManager->unifiedIndexBuffer, buf::GBF_SRV);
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
}

void renderer::drawWorld([[maybe_unused]] float dt)
{
}

void renderer::uploadMeshToUB(buffer* vertex, buffer* norm, buffer* index, meshData* meshdata, uint meshID, uint flags)
{
	ubManager->uploadMeshToUB(vertex, norm, index, meshdata, meshID, flags);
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
