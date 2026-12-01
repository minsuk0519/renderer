#pragma once

#include <system/defines.hpp>
#include <system/config.hpp>
#include <world/sgh_format.hpp>

#include <cstdint>
#include <string>
#include <vector>
#include <d3dx12.h>
#include <wrl.h>
#include <DirectXMath.h>

class camera;
class object;
class world;

namespace sgh
{
	struct WorldBounds;
}

namespace game
{
	world* getWorld();
}

class world
{
public:
	bool init();
	void update(float dt);
	void close();

	struct sghFrameCounts
	{
		uint visibleGroups = 0;
		uint visibleLeaves = 0;
		uint candidateBound = 0;
	};

	void uploadObjectInfo(void* viewInfoLoc, void* materialLoc);
	uint writeInstanceBounds(unsigned char* dst) const;
	sghFrameCounts writeSghFrameLists(unsigned char* dst) const;
	void writeSghStatic(unsigned char* dst) const;
	uint getSghVersion() const;
	uint getSghGroupTotal() const;
	uint getSghSlotTotal() const;

	void setupScene();
	void setupCam(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, bool forceMain, bool forceFull);

	void guiLevelEditor();
	bool loadCurrentMap(const std::string& filePath);
	bool saveCurrentMap(const std::string& filePath);
	bool buildSpatialHierarchy(const std::string& filePath);
	void clearMap();

	uint envIndex = 0;
	uint preEnvIndex = envIndex;

	object* getObjects();

	uint objectNum = 0;
	std::string mapName;

	object* objects = nullptr;

	camera* getMainCam() const;

#if ENGINE_DEBUG_DEBUGCAM
	void updateDebugCamera(float dt);
#endif // #if ENGINE_DEBUG_DEBUGCAM
protected:
	void setMainCamera(camera* cam);

private:
	camera* mainCamera = nullptr;

#if ENGINE_DEBUG_DEBUGCAM
	camera* debugCamera = nullptr;
#endif // #if ENGINE_DEBUG_DEBUGCAM

	uint selectedObjectIndex = 0;

	bool loadSpatialHierarchy();
	bool adoptHierarchy(const std::vector<uint8_t>& bytes, const std::vector<sgh::WorldBounds>& scene, std::string& error);
	void dropHierarchy();

	sgh::File sghRuntime;
	bool sghReady = false;
	uint sghVersion = 0;
};

extern world e_globWorld;
