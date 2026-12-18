#include <world\object.hpp>
#include <render\mesh.hpp>
#include <render/pipelinestate.hpp>
#include <render/camera.hpp>
#include <render/descriptorheap.hpp>
#include <render/renderer.hpp>
#include <render/shader_defines.hpp>
#include <system/gui.hpp>
#include <system/config.hpp>

#include <algorithm>
#include <cstring>
#include <format>

namespace obj
{
	uint remainID = 0;
}

transform* object::getTransform() const
{
	return trans;
}

bool object::allocate()
{
	trans = new transform();
	cbv = e_globBufAllocator.alloc(nullptr, consts::CONST_OBJ_SIZE, 1, buf::GBF_CBV);
	id = obj::remainID++;
	return true;
}

bool object::reset(const msh::MESH_INDEX meshIdx, const uint psoIndex)
{
	pso = psoIndex;
	meshEnumIndex = meshIdx;
	meshPtr = msh::getMesh(meshIdx);

	metal = 0.5f;
	roughness = 0.5f;
	albedo = DirectX::XMFLOAT4{ 1, 1, 1, 1 };
	useDag = true;
	name.clear();
	albedoTexturePath.clear();
	useAlbedoTexture = false;

	trans->setPosition({ 0, 0, 0 });
	trans->setScale({ 1, 1, 1 });
	trans->setRotation({ 0, 0, 0 });

	return true;
}


void object::update([[maybe_unused]] float dt)
{
	float* matPointer = trans->getMatPointer();

	float a[] = {
		albedo.x, albedo.y, albedo.z,
		metal,
		roughness,
	};

	cbv->uploadBuffer(sizeof(float) * (4 * 4), 0, matPointer);
	cbv->uploadBuffer(sizeof(float) * (3 + 1 + 1), sizeof(float) * (4 * 4), &a);
}

void object::submit(void* cbvLoc, uint localID)
{
	uint data = 0;

	uint lodBits = 0;
	if (meshPtr != nullptr && meshPtr->getData() != nullptr)
	{
		const meshData* lodSource = meshPtr->getData();
		if (useDag && !lodSource->dag.groups.empty())
		{
			lodBits = lodSource->lodNum;
		}
	}

	data = (localID << 16) | (getMeshIdx() << 3) | lodBits;

	memcpy(cbvLoc, &data, 4);
}

void object::uploadViewInfo(unsigned char* dataLoc)
{
	DirectX::XMVECTOR quat = trans->getQuaternion();
	//translate
	memcpy(dataLoc, trans->getPosPointer(), sizeof(uint) * 3);
	//scale
	memcpy(dataLoc + sizeof(uint) * 3, trans->getScalePointer(), sizeof(uint) * 3);
	//rotate
	memcpy(dataLoc + sizeof(uint) * 6, &quat, sizeof(uint) * 4);
}

void object::uploadMaterial(unsigned char* dataLoc)
{
	float a[] = {
		albedo.x, albedo.y, albedo.z,
		metal,
		roughness,
	};

	memcpy(dataLoc, &a, sizeof(float) * (5));

	const uint materialFlags = useAlbedoTexture ? consts::MATERIAL_FLAG_ALBEDO_TEXTURE : 0u;
	memcpy(dataLoc + sizeof(float) * 5, &materialFlags, sizeof(uint));
}

void object::boundData(unsigned char* data)
{
	const meshData* mshData = getMesh()->getData();

	float aabbData[6];

	float xScale = mshData->boundData.halfExtent[msh::AXIS_X];
	float yScale = mshData->boundData.halfExtent[msh::AXIS_Y];
	float zScale = mshData->boundData.halfExtent[msh::AXIS_Z];

	aabbData[0] = xScale * DirectX::XMVectorGetX(trans->getScale());
	aabbData[1] = yScale * DirectX::XMVectorGetY(trans->getScale());
	aabbData[2] = zScale * DirectX::XMVectorGetZ(trans->getScale());

	aabbData[3] = DirectX::XMVectorGetX(trans->getPosition());
	aabbData[4] = DirectX::XMVectorGetY(trans->getPosition());
	aabbData[5] = DirectX::XMVectorGetZ(trans->getPosition());

	memcpy(data, aabbData, sizeof(float) * 6);
}

void object::close()
{
	delete trans;
	trans = nullptr;
}

void object::guiSetting()
{
	gui::editstring("Name##" + std::to_string(id), &name);

	gui::color("Albedo##" + std::to_string(id), &albedo.x);
	gui::editfloat("Metal##" + std::to_string(id), 1, &metal, 0.0f, 1.0f);
	gui::editfloat("Roughness##" + std::to_string(id), 1, &roughness, 0.0f, 1.0f);
	const std::string albedoTextureLine = std::format("Albedo texture: {} [{}]", albedoTexturePath.empty() ? "(none)" : albedoTexturePath, useAlbedoTexture ? "active" : "inactive");
	ImGui::TextUnformatted(albedoTextureLine.c_str());

	gui::editfloat("Position##" + std::to_string(id), 3, trans->getPosPointer(), 0.0f, 0.0f);
	gui::editfloat("Scale##" + std::to_string(id), 3, trans->getScalePointer(), 0.0f, 0.0f);
	gui::editfloat("Rotation##" + std::to_string(id), 3, trans->getRotationPointer(), 0.0f, 0.0f);

	if (meshPtr == nullptr)
    {
        return;
    }

	if (!meshPtr->getData()->dag.groups.empty())
	{
		ImGui::Checkbox(("Use DAG##" + std::to_string(id)).c_str(), &useDag);
	}

	meshEnumIndex = meshPtr->getId();

	if (meshEnumIndex != -1)
	{
		uint currentMeshId = meshEnumIndex;
				
		gui::comboBox("Mesh##" + std::to_string(id), msh::MESHNAME, sizeof(msh::MESHNAME) / sizeof(const char*), currentMeshId);
				
		if (meshEnumIndex != currentMeshId)
		{
			meshPtr = msh::getMesh(static_cast<msh::MESH_INDEX>(currentMeshId));
			meshEnumIndex = currentMeshId;
		}
	}
}

mesh* object::getMesh() const
{
	return meshPtr;
}

void object::setMaterial(float m, float r)
{
	metal = m;
	roughness = r;
}

void object::setAlbedo(float r, float g, float b)
{
	albedo = DirectX::XMFLOAT4{ r, g, b, 1 };
}

uint64_t object::getCBVLoc() const
{
	return cbv->getResource()->GetGPUVirtualAddress();
}

uint object::getMeshIdx() const
{
	return meshEnumIndex;
}

uint object::getObjID() const
{
	return id;
}

void object::setName(const std::string& n)
{
	name = n;
}

const std::string& object::getName() const
{
	return name;
}

uint object::getPSO() const
{
	return pso;
}

float object::getMetal() const
{
	return metal;
}

void object::setAlbedoTexture(const std::string& path)
{
	albedoTexturePath = path;
	useAlbedoTexture = !path.empty() && e_globRenderer.requestMaterialAlbedoTexture(path);
}

const std::string& object::getAlbedoTexturePath() const
{
	return albedoTexturePath;
}

float object::getRoughness() const
{
	return roughness;
}

const DirectX::XMFLOAT4& object::getAlbedo() const
{
	return albedo;
}
