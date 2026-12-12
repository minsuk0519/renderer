#pragma once

#include <system\defines.hpp>
#include <render\shader_defines.hpp>

#include <vector>
#include <string>
#include <map>
#include <wrl.h>

#include <d3d12.h>

class pipelinestate;
class commandqueue;
class rootsignature;
#if ENGINE_USE_MS
struct D3DX12_MESH_SHADER_PIPELINE_STATE_DESC;
#endif // ENGINE_USE_MS

namespace render
{
	bool initPSO();
	void cleanUpPSO();

	pipelinestate* getpipelinestate(PSO_INDEX index);

	void guiPSOSetting();

	bool fillRTVFormats(const std::vector<uint>& formats, D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
#if ENGINE_USE_MS
	bool fillRTVFormats(const std::vector<uint>& formats, D3DX12_MESH_SHADER_PIPELINE_STATE_DESC& desc);
#endif // ENGINE_USE_MS

	struct psoData
	{
		uint vertexIndex = 0;
		uint pixelIndex = 0;
		std::string psoName;
		std::vector<uint> formats;
		bool cs = false;
		bool depth = false;
#if ENGINE_USE_MS
		bool mesh = false;
		uint taskIndex = 0;
#endif // ENGINE_USE_MS
	};

	struct cmdSigData
	{
		D3D12_INDIRECT_ARGUMENT_TYPE type;
		uint loc;
		uint num;
	};

}

class pipelinestate
{
private:
	Microsoft::WRL::ComPtr<ID3D12PipelineState> pipelineStateObject;

	rootsignature* rootsig = nullptr;

	std::map<uint, uint> hlslLoc;
	
	render::psoData data;
	bool isCompute = false;
#if ENGINE_USE_MS
	bool isMesh = false;
#endif // ENGINE_USE_MS

	Microsoft::WRL::ComPtr<ID3D12CommandSignature> cmdSignature;

public:
	bool init(std::string psoName, uint VS, uint PS, std::vector<uint> formats, D3D12_CULL_MODE cull, bool wireframe, bool depth);
	bool initCS(std::string psoName, uint CS);
#if ENGINE_USE_MS
	bool initMesh(std::string psoName, uint AS, uint MS, uint PS, std::vector<uint> formats, bool depth);
#endif // ENGINE_USE_MS

	void sendGraphicsData(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, uint loc, D3D12_GPU_DESCRIPTOR_HANDLE descLoc);
	void sendConstantData(const Microsoft::WRL::ComPtr< ID3D12GraphicsCommandList>& cmdList, uint loc, uint dataSize, void* data);

	void setCommandSignature(const std::vector<render::cmdSigData>& data);

	void close();

	ID3D12PipelineState* getPSO() const;
	rootsignature* getRootSig() const;
	ID3D12CommandSignature* getCmdSignature() const;
	bool usesHlslLoc(uint loc) const;

	void guiSetting();
};