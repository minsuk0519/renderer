#include <world/world.hpp>
#include <world/world_load.hpp>
#include <world/object.hpp>
#include <render/camera.hpp>
#include <render/mesh.hpp>
#include <render/pipelinestate.hpp>
#include <render/shader_defines.hpp>
#include <system/gui.hpp>
#include <system/input.hpp>
#include <system/logger.hpp>
#include <world/spatial_hierarchy.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <thread>
#include <utility>
#include <vector>

static_assert(sgh::GROUP_MAX == instlist::GROUP_CULL_THREADS, "GroupCull runs one thread per group slot");
static_assert(instlist::BOX_BYTES == sizeof(sgh::FloatBox), "static cull boxes are a byte copy of sgh::FloatBox");
static_assert(MAX_CULL_INSTANCES <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION, "one thread group per list entry must fit one dispatch dimension");

world e_globWorld;

namespace
{
	void computeWorldAabb(const DirectX::XMFLOAT4X4& m, const float* h, double outMin[3], double outMax[3])
	{
		for (int c = 0; c < 3; ++c)
		{
			const double ext = std::fabs(static_cast<double>(m.m[0][c])) * static_cast<double>(h[msh::AXIS_X])
				+ std::fabs(static_cast<double>(m.m[1][c])) * static_cast<double>(h[msh::AXIS_Y])
				+ std::fabs(static_cast<double>(m.m[2][c])) * static_cast<double>(h[msh::AXIS_Z]);
			outMin[c] = static_cast<double>(m.m[3][c]) - ext;
			outMax[c] = static_cast<double>(m.m[3][c]) + ext;
		}
	}

	std::vector<sgh::WorldBounds> gatherSceneBounds(object* objects, uint objectNum)
	{
		if (objects == nullptr)
		{
			return {};
		}
		std::vector<sgh::WorldBounds> scene(objectNum);
		for (uint i = 0; i < objectNum; ++i)
		{
			DirectX::XMFLOAT4X4 m{};
			DirectX::XMStoreFloat4x4(&m, objects[i].getTransform()->getMat());
			computeWorldAabb(m, objects[i].getMesh()->getData()->boundData.halfExtent, scene[i].mn, scene[i].mx);
		}
		return scene;
	}

	std::vector<sgh::InstanceIn> gatherInstances(const std::vector<sgh::WorldBounds>& scene)
	{
		std::vector<sgh::InstanceIn> instances(scene.size());
		for (size_t i = 0; i < scene.size(); ++i)
		{
			sgh::InstanceIn& in = instances[i];
			in.key = i;
			std::copy(std::begin(scene[i].mn), std::end(scene[i].mn), std::begin(in.worldMin));
			std::copy(std::begin(scene[i].mx), std::end(scene[i].mx), std::begin(in.worldMax));
		}
		return instances;
	}

	sgh::BuildResult bakeHierarchy(const std::vector<sgh::WorldBounds>& scene)
	{
		sgh::BuildParams params;
		params.threadCount = (std::max)(1u, std::thread::hardware_concurrency());
		return sgh::build(gatherInstances(scene), 0, params);
	}

	bool readHierarchyBytes(const std::string& filePath, std::vector<uint8_t>& bytes)
	{
		std::ifstream f(filePath, std::ios::binary);
		if (!f.is_open())
		{
			return false;
		}
		bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
		return true;
	}

	template <typename T>
	void copyElements(unsigned char* dst, const std::vector<T>& source)
	{
		if (!source.empty())
		{
			memcpy(dst, source.data(), source.size() * sizeof(T));
		}
	}

	bool writeHierarchyBytes(const std::string& filePath, const std::vector<uint8_t>& bytes)
	{
		std::ofstream f(filePath, std::ios::binary | std::ios::trunc);
		if (!f.is_open())
		{
			TC_LOG_ERROR(std::format("[SpatialHierarchy] failed to open '{}' for writing", filePath).c_str());
			return false;
		}
		f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		return true;
	}
}

namespace game
{
	static world* worldPtr = nullptr;

	world* getWorld()
	{
		if (worldPtr == nullptr) worldPtr = new world();

		return worldPtr;
	}
}

object* world::getObjects()
{
	return objects;
}

camera* world::getMainCam() const
{
	return mainCamera;
}

#if ENGINE_DEBUG_DEBUGCAM
void world::updateDebugCamera(float dt)
{
	debugCamera->update(dt);
}
#endif // #if ENGINE_DEBUG_DEBUGCAM

void world::setMainCamera(camera* cam)
{
	cam->setCamAsMain();
	this->mainCamera = cam;
}

void world::guiLevelEditor()
{
	ImGui::BeginChild("left pane", ImVec2(250, 0), ImGuiChildFlags_Border | ImGuiChildFlags_ResizeX);

	if (ImGui::Button("Load Map"))
	{
		loadCurrentMap(worldload::DEFAULT_LEVEL_PATH);
	}

	ImGui::SameLine();

	if (ImGui::Button("Save Map"))
	{
		saveCurrentMap(worldload::DEFAULT_LEVEL_PATH);
	}

	ImGui::SameLine();

	if (ImGui::Button("Build Spatial Hierarchy"))
	{
		buildSpatialHierarchy(worldload::DEFAULT_SPATIAL_HIERARCHY_PATH);
	}

	ImGui::SameLine();

	if (ImGui::Button("Clear Map"))
	{
		clearMap();
	}

	ImGui::Separator();

	for (uint i = 0; i < objectNum; ++i)
	{
		std::string displayName = objects[i].getName().empty() ? "<unnamed>" : objects[i].getName();
		displayName += "##" + std::to_string(i);

		if (ImGui::Selectable(displayName.c_str(), i == selectedObjectIndex))
		{
			selectedObjectIndex = i;
		}
	}

	ImGui::EndChild();
	ImGui::SameLine();
	ImGui::BeginChild("object view pane", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()));

	if (selectedObjectIndex < objectNum)
	{
		objects[selectedObjectIndex].guiSetting();
	}
	else
	{
		gui::text("No entity selected");
	}

	ImGui::EndChild();
}


bool world::init()
{
	camera* camPtr = new camera();
	camPtr->init();
	setMainCamera(camPtr);

#if ENGINE_DEBUG_DEBUGCAM
	camera* debugCamPtr = new camera();
	debugCamPtr->init();
	debugCamPtr->toggleDebugMode();
	debugCamera = debugCamPtr;
#endif // #if ENGINE_DEBUG_DEBUGCAM

	objects = new object[MAX_OBJECTS];

	for (uint i = 0; i < MAX_OBJECTS; ++i)
	{
		objects[i].allocate();
	}

	setupScene();

	return true;
}

void world::update(float dt)
{
	//for (uint i = 0; i < objectNum; ++i)
	//{
	//	objects[i].update(dt);
	//}

#if ENGINE_DEBUG_DEBUGCAM
	if (input::isTriggered(input::KEY_SPACE))
	{
		mainCamera->toggleDebugMode();
		debugCamera->toggleDebugMode();
	}
#endif // #if ENGINE_DEBUG_DEBUGCAM

	mainCamera->update(dt);
#if ENGINE_DEBUG_DEBUGCAM
	debugCamera->update(dt);
#endif // #if ENGINE_DEBUG_DEBUGCAM
}

void world::close()
{
	if (objects != nullptr)
	{
		for (uint i = 0; i < MAX_OBJECTS; ++i)
		{
			objects[i].close();
		}
		delete[] objects;
		objects = nullptr;
	}
	clearMap();

	if (mainCamera != nullptr)
	{
		mainCamera->close();
		delete mainCamera;
		mainCamera = nullptr;
	}

#if ENGINE_DEBUG_DEBUGCAM
	if (debugCamera != nullptr)
	{
		debugCamera->close();
		delete debugCamera;
		debugCamera = nullptr;
	}
#endif // #if ENGINE_DEBUG_DEBUGCAM
}

void world::uploadObjectInfo(void* viewInfoLoc, void* materialLoc)
{
	unsigned char* viewInfoGpuAddress = reinterpret_cast<unsigned char*>(viewInfoLoc);
	unsigned char* materialGpuAddress = reinterpret_cast<unsigned char*>(materialLoc);

	for (uint i = 0; i < objectNum; ++i)
	{
		objects[i].uploadViewInfo(viewInfoGpuAddress);
		objects[i].uploadMaterial(materialGpuAddress);

		viewInfoGpuAddress += sizeof(uint) * 10;
		materialGpuAddress += sizeof(uint) * 5;
	}
}

world::sghFrameCounts world::writeSghFrameLists(unsigned char* dst) const
{
	sghFrameCounts counts;
	if (!sghReady || dst == nullptr || mainCamera == nullptr || objects == nullptr)
	{
		return counts;
	}

	DirectX::XMFLOAT4X4 viewProj{};
	DirectX::XMStoreFloat4x4(&viewProj, mainCamera->getViewProj());
	float viewProjElements[16] = {};
	static_assert(sizeof(viewProjElements) == sizeof(viewProj));
	memcpy(viewProjElements, &viewProj, sizeof(viewProjElements));
	sgh::Plane planes[sgh::CULL_PLANE_COUNT] = {};
	sgh::extractFrustumPlanes(viewProjElements, planes);

	const sgh::CullResult cull = sgh::cullFrustum(sghRuntime, planes);
	if (!cull.ok)
	{
		TC_LOG_ERROR(std::format("[SpatialHierarchy] frustum cull failed: {}", cull.error).c_str());
		return counts;
	}

	DirectX::XMFLOAT3 eyePosition{};
	DirectX::XMStoreFloat3(&eyePosition, mainCamera->getEyePosition());
	const float eye[3] = { eyePosition.x, eyePosition.y, eyePosition.z };
	const sgh::CullLists lists = sgh::buildCullLists(sghRuntime, cull, eye);

	const size_t slotTotal = sghRuntime.instanceCount;
	const bool listsBounded = slotTotal <= MAX_CULL_INSTANCES
		&& sghRuntime.slotKey.size() == slotTotal
		&& lists.groups.size() <= MAX_CULL_INSTANCES
		&& lists.leaves.size() + lists.memberCount <= slotTotal;
	TC_CONDITION(listsBounded, "[SpatialHierarchy] visible lists exceed the instance capacity");
	if (!listsBounded)
	{
		return counts;
	}

	for (size_t slot = 0; slot < slotTotal; ++slot)
	{
		const uint64_t key = sghRuntime.slotKey[slot];
		TC_CONDITION(key < objectNum, "[SpatialHierarchy] slot key is outside the scene object range");
		if (key >= objectNum)
		{
			return counts;
		}
		objects[key].submit(dst + instlist::FRAME_PACKED_OFFSET + slot * instlist::ENTRY_BYTES, static_cast<uint>(key));
	}

	copyElements(dst + instlist::FRAME_GROUPS_OFFSET, lists.groups);
	copyElements(dst + instlist::FRAME_LEAVES_OFFSET, lists.leaves);

	counts.visibleGroups = static_cast<uint>(lists.groups.size());
	counts.visibleLeaves = static_cast<uint>(lists.leaves.size());
	counts.candidateBound = counts.visibleLeaves + lists.memberCount;
	return counts;
}

void world::writeSghStatic(unsigned char* dst) const
{
	if (!sghReady || dst == nullptr)
	{
		return;
	}

	const bool fits = sghRuntime.instanceBoxes.size() <= MAX_CULL_INSTANCES
		&& sghRuntime.groupBoxes.size() <= MAX_CULL_INSTANCES
		&& sghRuntime.groupSlotBegin.size() <= static_cast<size_t>(MAX_CULL_INSTANCES) + 1;
	TC_CONDITION(fits, "[SpatialHierarchy] hierarchy exceeds the static cull buffer");
	if (!fits)
	{
		return;
	}

	copyElements(dst + instlist::STATIC_INSTANCE_BOXES_OFFSET, sghRuntime.instanceBoxes);
	copyElements(dst + instlist::STATIC_GROUP_BOXES_OFFSET, sghRuntime.groupBoxes);
	copyElements(dst + instlist::STATIC_GROUP_SLOT_OFFSET, sghRuntime.groupSlotBegin);
}

uint world::getSghVersion() const
{
	return sghVersion;
}

uint world::getSghGroupTotal() const
{
	return sghRuntime.groupCount;
}

uint world::getSghSlotTotal() const
{
	return sghRuntime.instanceCount;
}

bool world::loadSpatialHierarchy()
{
	const std::vector<sgh::WorldBounds> scene = gatherSceneBounds(objects, objectNum);
	const std::string& filePath = worldload::DEFAULT_SPATIAL_HIERARCHY_PATH;

	std::string reason = "cannot open the file";
	std::vector<uint8_t> bytes;
	if (readHierarchyBytes(filePath, bytes) && adoptHierarchy(bytes, scene, reason))
	{
		TC_LOG(std::format("[SpatialHierarchy] loaded '{}'", filePath).c_str());
		return true;
	}

	TC_LOG_WARNING(std::format("[SpatialHierarchy] '{}' unusable ({}); baking in memory", filePath, reason).c_str());

	const sgh::BuildResult r = bakeHierarchy(scene);
	if (r.ok && adoptHierarchy(r.bytes, scene, reason))
	{
		return true;
	}
	if (!r.ok)
	{
		reason = r.error;
	}

	TC_LOG_ERROR(std::format("[SpatialHierarchy] no usable hierarchy: {}", reason).c_str());
	dropHierarchy();
	return false;
}

bool world::adoptHierarchy(const std::vector<uint8_t>& bytes, const std::vector<sgh::WorldBounds>& scene, std::string& error)
{
	sgh::ReadResult read = sgh::readFile(bytes);
	if (!read.ok)
	{
		error = read.error;
		return false;
	}
	if (read.file.instanceCount > MAX_CULL_INSTANCES || read.file.groupCount > MAX_CULL_INSTANCES)
	{
		error = std::format("{} instances and {} groups exceed the cull capacity {}", read.file.instanceCount, read.file.groupCount, MAX_CULL_INSTANCES);
		return false;
	}
	error = sgh::checkSceneMatch(read.file, scene);
	if (!error.empty())
	{
		return false;
	}

	sghRuntime = std::move(read.file);
	sghReady = true;
	++sghVersion;
	TC_LOG(std::format("[SpatialHierarchy] runtime: {} instances, {} groups, {} nodes", sghRuntime.instanceCount, sghRuntime.groupCount, sghRuntime.nodeCount).c_str());
	return true;
}

void world::dropHierarchy()
{
	sghRuntime = sgh::File{};
	sghReady = false;
	++sghVersion;
}

uint world::writeInstanceBounds(unsigned char* dst) const
{
	for (uint i = 0; i < objectNum; ++i)
	{
		objects[i].boundData(dst + static_cast<size_t>(i) * 6 * sizeof(float));
	}

	return objectNum;
}

void world::setupScene()
{
	if (!worldload::loadMap(worldload::DEFAULT_LEVEL_PATH, *this))
	{
		TC_LOG_ERROR("Failed to load map from data/level.json");
	}
	loadSpatialHierarchy();
}

bool world::loadCurrentMap(const std::string& filePath)
{
	const bool ok = worldload::loadMap(filePath, *this);
	selectedObjectIndex = 0;
	loadSpatialHierarchy();
	return ok;
}

bool world::saveCurrentMap(const std::string& filePath)
{
	return worldload::saveMap(filePath, *this);
}

bool world::buildSpatialHierarchy(const std::string& filePath)
{
	const std::vector<sgh::WorldBounds> scene = gatherSceneBounds(objects, objectNum);

	const sgh::BuildResult r = bakeHierarchy(scene);
	if (!r.ok)
	{
		TC_LOG_ERROR(std::format("[SpatialHierarchy] build failed: {}", r.error).c_str());
		return false;
	}

	if (!writeHierarchyBytes(filePath, r.bytes))
	{
		return false;
	}

	TC_LOG(std::format("[SpatialHierarchy] wrote '{}': {} instances, {} levels, {} groups, {} nodes, hash {:016x}",
		filePath, r.stats.instanceCount, r.stats.levelCount, r.stats.groupCount, r.stats.nodeCount, r.contentHash).c_str());

	std::string reason;
	if (!adoptHierarchy(r.bytes, scene, reason))
	{
		TC_LOG_ERROR(std::format("[SpatialHierarchy] built hierarchy rejected: {}", reason).c_str());
		return false;
	}

	return true;
}

void world::clearMap()
{
	objectNum = 0;
	mapName.clear();
	selectedObjectIndex = 0;
	dropHierarchy();
}

void world::setupCam(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList, bool forceMain, bool forceFull)
{
	if(forceMain) mainCamera->preDraw(cmdList, forceFull);
#if ENGINE_DEBUG_DEBUGCAM
	else
	{
		//debugCam will be always full
		debugCamera->preDraw(cmdList, true);
	}
#endif // #if ENGINE_DEBUG_DEBUGCAM
}
