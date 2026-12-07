#include <world\object.hpp>
#include <render\mesh.hpp>
#include <render/pipelinestate.hpp>
#include <render/camera.hpp>
#include <render/descriptorheap.hpp>
#include <system/gui.hpp>
#include <system/config.hpp>

#include <algorithm>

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
	lod = 0;
	useDag = true;
	name.clear();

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
		const uint lodNum = lodSource->lodNum;
		if (useDag && !lodSource->dag.groups.empty())
		{
			lodBits = lodNum;
		}
		else if (lodNum > 0)
		{
			lodBits = (std::min)((std::min)(lod, lodNum - 1), MAX_LODS - 1);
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

	gui::editfloat("Position##" + std::to_string(id), 3, trans->getPosPointer(), 0.0f, 0.0f);
	gui::editfloat("Scale##" + std::to_string(id), 3, trans->getScalePointer(), 0.0f, 0.0f);
	gui::editfloat("Rotation##" + std::to_string(id), 3, trans->getRotationPointer(), 0.0f, 0.0f);

	if (meshPtr == nullptr)
    {
        return;
    }

    const int maxLOD = meshPtr->getData()->lodNum;
	if (!meshPtr->getData()->dag.groups.empty())
	{
		ImGui::Checkbox(("Use DAG##" + std::to_string(id)).c_str(), &useDag);
	}
	gui::editintwithrange("ForceLOD##" + std::to_string(id), reinterpret_cast<int *>(&lod), 0, maxLOD - 1);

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

uint object::fallbackClusterCount() const
{
	if (meshPtr == nullptr || meshPtr->getData() == nullptr)
	{
		return 0;
	}
	const meshData* data = meshPtr->getData();
	if (data->lodNum == 0)
	{
		return 0;
	}
	const uint fallbackLevel = (std::min)(data->lodNum - 1, MAX_LODS - 1);
	if (data->lodData.size() <= fallbackLevel)
	{
		return 0;
	}
	return data->lodData[fallbackLevel].clusterNum;
}

void object::setName(const std::string& n)
{
	name = n;
}

const std::string& object::getName() const
{
	return name;
}

void object::setLOD(uint l)
{
	lod = l;
}

uint object::getLOD() const
{
	return lod;
}

uint object::getPSO() const
{
	return pso;
}

float object::getMetal() const
{
	return metal;
}

float object::getRoughness() const
{
	return roughness;
}

const DirectX::XMFLOAT4& object::getAlbedo() const
{
	return albedo;
}
