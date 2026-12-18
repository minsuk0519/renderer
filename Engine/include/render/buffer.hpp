#pragma once

#include <system\defines.hpp>
#include <system\config.hpp>
#include <system/logger.hpp>

#include <wrl.h>
#include <d3d12.h>
#include <d3dx12.h>
#include <DirectXMath.h>

#include <array>
#include <deque>
#include <string>
#include <source_location>
#include <vector>

struct buffer;

struct meshData;
struct descriptor;

namespace buf
{
	enum BUFFER_TYPE
	{
		BUFFER_VERTEX_TYPE,
		BUFFER_CONSTANT_TYPE,
		BUFFER_UAV_TYPE,
		BUFFER_IMAGE_TYPE,
		BUFFER_RT_TYPE,
		BUFFER_INDEX_TYPE,
		BUFFER_DEPTH_TYPE,
	};

	bool loadResources();
	void cleanUp();

	struct meshInfoCluster
	{
		uint indexCount = 0;
		float sphereCenter[3] = {};
		float sphereRadius = 0.0f;
		float aabbCenter[3] = {};
		float aabbHalfExtent[3] = {};
	};

	struct meshInfoLod
	{
		uint clusterCount = 0;
		uint totalIndicesCount = 0;
	};

	struct meshDagGroup
	{
		uint level = 0;
		uint clusterOffset = 0;
		uint clusterCount = 0;
		float sphereCenter[3] = {};
		float sphereRadius = 0.0f;
		float error = 0.0f;
	};

	struct meshDagLeaf
	{
		uint group = 0;
		uint lod0Cluster = 0;
	};

	struct meshDagCluster
	{
		uint group = 0;
		uint childGroup = 0;
		uint indexOffset = 0;
		uint indexCount = 0;
		float sphereCenter[3] = {};
		float sphereRadius = 0.0f;
		float aabbCenter[3] = {};
		float aabbHalfExtent[3] = {};
	};

	struct meshDagBvhNode
	{
		uint group = 0xFFFFFFFFu;
		uint childOffset = 0;
		uint childCount = 0;
		float sphereCenter[3] = {};
		float sphereRadius = 0.0f;
		float error = 0.0f;
	};

	struct meshDag
	{
		uint levelCount = 0;
		std::vector<meshDagGroup> groups;
		std::vector<meshDagLeaf> leaves;
		std::vector<meshDagCluster> clusters;
		std::vector<uint> indices;
		std::vector<meshDagBvhNode> bvhNodes;
	};

	enum MESH_DAG_STATUS : uint_8
	{
		MESH_DAG_NONE,
		MESH_DAG_LOADED,
		MESH_DAG_BVH_DROPPED,
		MESH_DAG_DROPPED,
	};

	struct meshInfoRecord
	{
		uint lodNum = 0;
		float halfExtent[3] = {};
		std::vector<meshInfoLod> lods;
		std::vector<meshInfoCluster> clusters;
		meshDag dag;
		MESH_DAG_STATUS dagStatus = MESH_DAG_NONE;
	};

	bool parseMeshInfoText(const std::string& text, meshInfoRecord& out);
	std::vector<float> dagBvhMinOwnErrors(const meshDag& dag);
	bool meshDagIndicesInRange(const meshDag& dag, uint vertexCount);
	bool uploadRangeValid(UINT64 capacity, uint offset, uint size);
	bool alignArenaSize(UINT64 rawSize, uint& alignedSize);
	bool commitMeshInfo(const meshInfoRecord& info, meshData& out);

	void loadFiletoMesh(const std::string& fileName, meshData* meshdata, uint id);
	void uploadLoadedMesh(meshData* meshdata, float* p, float* n, const float* t, uint* i, uint vNum, uint iNum, uint id);

	buffer* loadTextureFromFile(const std::wstring& filename, bool mip);
	buffer* createSolidColorTexture(uint rgba8, const char* debugName);

	uint estimateBufferSize(uint_8 flags);

	enum graphicBufferFlags : uint_8
	{
		GBF_NONE,
		GBF_UAV					= (1 << 0),
		GBF_CBV					= (1 << 1),
		GBF_SRV					= (1 << 2),
		GBF_DEPTH_STENCIL		= (1 << 3),
		GBF_RT					= (1 << 4),
		GBF_FBO					= (1 << 5),
		GBF_COUNT = 6,
	};

	enum resourceFlags : uint
	{
		RESOURCE_NONE		= 0,
		RESOURCE_UPLOAD		= (1 << 0),
		RESOURCE_READBACK	= (1 << 1),
		RESOURCE_COPY		= (1 << 2),
		RESOURCE_DEPTH		= (1 << 3),
		RESOURCE_TEXTURE	= (1 << 4),
		//only reside one frame will be deallocated next frame
		RESOURCE_ONETIME	= (1 << 5),
		RESOURCE_CLEAR		= (1 << 6),
		RESOURCE_SHARED		= (1 << 7), // attach to an existing resource owned by another buffer; takes its own AddRef'd reference instead of transferring ownership
	};

	class viewAllocator
	{
	public:
		typedef char* (*allocateViewFunc)(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, UINT16 mipViewCount);

		static char* allocateUAVs(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, UINT16 mipViewCount);
		static char* allocateCBVs(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, UINT16 mipViewCount);
		static char* allocateSRVs(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, UINT16 mipViewCount);
		static char* allocateDepthViews(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, UINT16 mipViewCount);
		static char* allocateRenderTarget(char* viewPos, buffer* buf, const CD3DX12_RESOURCE_DESC& bufDesc, UINT16 mipSlice, UINT16 mipViewCount);
	};


	static viewAllocator::allocateViewFunc allocateViews[graphicBufferFlags::GBF_COUNT] = {
		viewAllocator::allocateUAVs,
		viewAllocator::allocateCBVs,
		viewAllocator::allocateSRVs,
		viewAllocator::allocateDepthViews,
		viewAllocator::allocateRenderTarget,
	};
}

class arena_free_list
{
private:
	uint capacityBytes = 0;
	std::vector<std::pair<uint, uint>> blocks;

public:
	void reset(uint capacity);
	bool reserve(uint size, uint& start);
	bool release(uint start, uint size);
#if ENGINE_DEBUG_RESOURCEVIEW || ENGINE_VALIDATOR_ON
	uint capacity() const;
	uint usedBytes() const;
	uint blockCount() const;
	bool block(uint index, uint& start, uint& size) const;
#endif // ENGINE_DEBUG_RESOURCEVIEW || ENGINE_VALIDATOR_ON
};

class buffer_id_source
{
private:
	uint nextId = 0;

public:
	void reset(uint firstId);
	bool acquire(uint& id);
};

struct buffer_allocator
{
private:
	char* data = nullptr;

	buffer_id_source idSource;

	arena_free_list freeList;
	std::vector<buffer*> memBlocks;

	void freeInternal(uint startPos, uint size, uint bufferId);
public:

	void init();
	void update();
	buffer* alloc(char* bufferData = nullptr, uint size = 0, uint stride = sizeof(float), uint_8 viewFlags = buf::GBF_NONE, uint flag = buf::RESOURCE_NONE,
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN, UINT64 width = 0, UINT height = 0, UINT16 mipLevels = 1, DirectX::XMFLOAT4 clearColor = {}, ID3D12Resource* resource = nullptr,
		UINT16 mipSlice = 0, UINT16 mipViewCount = 0, const char* debugName = nullptr, std::source_location debugLoc = std::source_location::current());
	void free(uint index);

#if ENGINE_DEBUG_RESOURCEVIEW
	uint getArenaCapacity() const;
	uint getArenaUsed() const;
	uint getFreeBlockCount() const;
	void getFreeBlock(uint i, uint& start, uint& size) const;
#endif // ENGINE_DEBUG_RESOURCEVIEW
};

struct buffer_header
{
	uint dataSize;
	uint totalSize;
	uint bufferId;

	struct packed_data
	{
		uint allocated	: 1;
		uint viewFlags	: 8;
		uint stride		: 4;
		uint texture	: 1;
		uint lifetime	: 1;
		uint external	: 1;
	} packedData;

	//D3D12_VERTEX_BUFFER_VIEW
	//D3D12_INDEX_BUFFER_VIEW
	//D3D12_UNORDERED_ACCESS_VIEW_DESC
	//D3D12_CONSTANT_BUFFER_VIEW_DESC
	//D3D12_DEPTH_STENCIL_VIEW_DESC
	//D3D12_SHADER_RESOURCE_VIEW_DESC
};

struct buffer
{
public:
	uint getElemSize() const;
	uint getId() const;

	ID3D12Resource* getResource() const;
	buffer_header* getHeader();
	const buffer_header* getHeader() const;

	bool uploadBuffer(uint size, uint offset, void* data);

	descriptor* getDesc(buf::graphicBufferFlags flag);

	CD3DX12_RESOURCE_BARRIER getTransition(D3D12_RESOURCE_STATES after);
	D3D12_RESOURCE_STATES getCurResourceState() const;

	bool mapBuffer(unsigned char** dataPtr);
	void unmapBuffer();

	bool mapReadbackBuffer(unsigned char** dataPtr, uint readSize);
	void unmapReadbackBuffer();
private:
	friend struct buffer_allocator;
	friend class buf::viewAllocator;

	char* baseLoc = nullptr;
	Microsoft::WRL::ComPtr<ID3D12Resource> resource;

	buffer_header header{};
	D3D12_RESOURCE_STATES curState = D3D12_RESOURCE_STATE_COMMON;
};

#if ENGINE_DEBUG_RESOURCEVIEW
namespace buf
{
	struct resourceViewRecord
	{
		uint heapIndex;
		uint heapOffset;
		BUFFER_TYPE viewType;
	};

	struct resourceDebugInfo
	{
		char name[64]{};
		buffer* owner = nullptr;
		std::vector<resourceViewRecord> views;
		uint cpuArenaBytes = 0;
		uint_8 viewFlags = 0;
		bool texture = false;
		bool external = false;
		bool oneTime = false;

		const char* file = nullptr;
		uint line = 0;
		bool valid = false;

		D3D12_RESOURCE_DIMENSION dimension = D3D12_RESOURCE_DIMENSION_UNKNOWN;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		UINT64 width = 0;
		UINT height = 0;
		UINT16 mipLevels = 0;
		D3D12_HEAP_TYPE heapType = D3D12_HEAP_TYPE_DEFAULT;
		UINT64 gpuBytes = 0;
	};

	class resource_debug_table
	{
	private:
		std::deque<resourceDebugInfo> entries;

	public:
		resourceDebugInfo* ensure(uint bufferId);
		resourceDebugInfo* find(uint bufferId);
		const resourceDebugInfo* find(uint bufferId) const;
		uint count() const;
	};

	const char* getResourceDisplayName(uint bufferId);
	void recordResourceView(buffer* buf, const descriptor& desc, BUFFER_TYPE type);
	void guiResourceViewerSetting();
	void guiMemoryViewerSetting();
	uint getResourceDebugInfoCount();
	bool isBufferResource(uint bufferId);
	bool isTextureResource(uint bufferId);
	buffer* getResourceOwner(uint bufferId);
	UINT64 getResourceWidth(uint bufferId);
}
#endif // ENGINE_DEBUG_RESOURCEVIEW

constexpr uint BUFFER_ARENA_ALIGNMENT = alignof(buffer);

extern buffer_allocator e_globBufAllocator;