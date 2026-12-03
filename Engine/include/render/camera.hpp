#pragma once

#include <system\defines.hpp>
#include <render\descriptorheap.hpp>

#include <d3dx12.h>
#include <wrl.h>

#include <DirectXMath.h>

struct transform;

struct CD3DX12_VIEWPORT;
struct CD3DX12_RECT;
struct constantbuffer;

namespace cam
{
	struct viewport
	{
		float topLeftX;
		float topLeftY;
		float width;
		float height;
	};

	struct scissorRect
	{
		long left;
		long right;
		long top;
		long bottom;
	};

	enum VIEWPORT_TYPE
	{
		VIEWPORT_MINI,
		VIEWPORT_FULL,
	};

	enum CAMTYPE
	{
		CAMTYPE_MAIN = 0,
#if ENGINE_DEBUG_DEBUGCAM
		CAMTYPE_DEBUG = 1,
#endif // #if ENGINE_DEBUG_DEBUGCAM
		CAMTYPE_INVALID = -1,
	};
};

class alignas(16) camera
{
public:
	bool init();
	void update(float dt);
	void close();

	//the main camera have to be unique entity
	void setCamAsMain();

	void draw(uint psoIndex, const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList);
	void preDraw(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, bool forceFull);

	void changeViewport(const cam::VIEWPORT_TYPE type);

	cam::viewport screenViewport{};
	cam::scissorRect scissor = {};

	buffer* projectionBuffer = nullptr;
	buffer* objectBuffer = nullptr;

	cam::VIEWPORT_TYPE viewportType = cam::VIEWPORT_FULL;

	transform* getTransform() const;

	DirectX::XMMATRIX getMat() const;

	bool hasPrevViewProj() const;
	DirectX::XMMATRIX getViewProj() const;
	DirectX::XMVECTOR getEyePosition() const;
	float getFovYRadians() const;

#if ENGINE_DEBUG_DEBUGCAM
	void toggleDebugMode();
#endif // #if ENGINE_DEBUG_DEBUGCAM
private:
#if ENGINE_DEBUG_DEBUGCAM
	cam::CAMTYPE type = cam::CAMTYPE_DEBUG;
#else
	cam::CAMTYPE type = cam::CAMTYPE_MAIN;
#endif // #else #if ENGINE_DEBUG_DEBUGCAM

#if ENGINE_DEBUG_DEBUGCAM
	bool debugMode = false;
#endif // #if ENGINE_DEBUG_DEBUGCAM

	void move(float x, float y, int mousex, int mousey, float dt);

	transform* transformPtr = nullptr;

	DirectX::XMMATRIX curViewProj = DirectX::XMMatrixIdentity();
	DirectX::XMMATRIX prevViewProj = DirectX::XMMatrixIdentity();
	bool prevViewProjValid = false;
};