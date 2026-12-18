#include <render\mesh.hpp>
#include <system\gui.hpp>
#include <render/renderer.hpp>
#include <render/framebuffer.hpp>
#include <render/shader_defines.hpp>
#include <system/logger.hpp>

#include <array>
#include <cmath>
#include <algorithm>

#include <d3dx12.h>

namespace msh
{
	std::array<mesh*, MESH_SIZE> meshes;

#if ENGINE_DEBUG_MESH
	static buffer* debugProjectionBuffer;
	static float meshDebugDrawCamArmLength_Default = 2.5f;
	static DirectX::XMVECTOR meshDebugDrawCamPos_Default = DirectX::XMVECTOR{ 0.0f, 0.0f, meshDebugDrawCamArmLength_Default };
	static float meshDebugDrawCamArmLength = meshDebugDrawCamArmLength_Default;
	static DirectX::XMVECTOR meshDebugDrawCamPos = meshDebugDrawCamPos_Default;
	static bool openDebugWindow = false;
#endif // #if ENGINE_DEBUG_MESH

	bool loadResources()
	{
        //create cube vertex
        {
            mesh* newData = new mesh(MESH_CUBE);
            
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

                1.0f,  1.0f,  1.0f,
                1.0f,  1.0f, -1.0f,
               -1.0f,  1.0f,  1.0f,
               -1.0f,  1.0f, -1.0f,

                1.0f, -1.0f,  1.0f,
                1.0f, -1.0f, -1.0f,
               -1.0f, -1.0f,  1.0f,
               -1.0f, -1.0f, -1.0f,

                1.0f,  1.0f,  1.0f,
                1.0f,  1.0f, -1.0f,
                1.0f, -1.0f,  1.0f,
                1.0f, -1.0f, -1.0f,

               -1.0f,  1.0f,  1.0f,
               -1.0f, -1.0f,  1.0f,
               -1.0f,  1.0f, -1.0f,
               -1.0f, -1.0f, -1.0f,
            };

            float cubeNorm[] = {
                0.0f, 0.0f, 1.0f,
                0.0f, 0.0f, 1.0f,
                0.0f, 0.0f, 1.0f,
                0.0f, 0.0f, 1.0f,

                0.0f, 0.0f, -1.0f,
                0.0f, 0.0f, -1.0f,
                0.0f, 0.0f, -1.0f,
                0.0f, 0.0f, -1.0f,

                0.0f, 1.0f, 0.0f,
                0.0f, 1.0f, 0.0f,
                0.0f, 1.0f, 0.0f,
                0.0f, 1.0f, 0.0f,

                0.0f, -1.0f, 0.0f,
                0.0f, -1.0f, 0.0f,
                0.0f, -1.0f, 0.0f,
                0.0f, -1.0f, 0.0f,

                1.0f, 0.0f, 0.0f,
                1.0f, 0.0f, 0.0f,
                1.0f, 0.0f, 0.0f,
                1.0f, 0.0f, 0.0f,

                -1.0f, 0.0f, 0.0f,
                -1.0f, 0.0f, 0.0f,
                -1.0f, 0.0f, 0.0f,
                -1.0f, 0.0f, 0.0f,
            };

            float cubeTexcoords[] = {
                1.0f, 0.0f,  1.0f, 1.0f,  0.0f, 0.0f,  0.0f, 1.0f,
                1.0f, 0.0f,  1.0f, 1.0f,  0.0f, 0.0f,  0.0f, 1.0f,
                1.0f, 0.0f,  1.0f, 1.0f,  0.0f, 0.0f,  0.0f, 1.0f,
                1.0f, 0.0f,  1.0f, 1.0f,  0.0f, 0.0f,  0.0f, 1.0f,
                1.0f, 0.0f,  0.0f, 0.0f,  1.0f, 1.0f,  0.0f, 1.0f,
                1.0f, 0.0f,  1.0f, 1.0f,  0.0f, 0.0f,  0.0f, 1.0f,
            };

            uint cubeIndices[] = {
                3, 0, 2,
                0, 3, 1,

                7, 4, 5,
                7, 6, 4,

                10, 8, 11,
                8, 9, 11,

                13, 12, 15,
                12, 14, 15,

                19, 16, 18,
                19, 17, 16,

                21, 20, 23,
                20, 22, 23,
            };

            //no LOD
            newData->getData()->lodNum = 1;
            newData->getData()->lodData.push_back(lodInfos(1, 36, { 36 }));

            newData->getData()->boundData.halfExtent[msh::AXIS_X] = CUBE_HALF_EXTENT[AXIS_X];
            newData->getData()->boundData.halfExtent[msh::AXIS_Y] = CUBE_HALF_EXTENT[AXIS_Y];
            newData->getData()->boundData.halfExtent[msh::AXIS_Z] = CUBE_HALF_EXTENT[AXIS_Z];

            newData->getData()->boundData.radius = 1.0f;

            clusterbounddata bound{};
            bound.sphere.center[0] = 0.0f;
            bound.sphere.center[1] = 0.0f;
            bound.sphere.center[2] = 0.0f;
            bound.sphere.radius = std::sqrt(3.0f);
            bound.aabb.center[0] = 0.0f;
            bound.aabb.center[1] = 0.0f;
            bound.aabb.center[2] = 0.0f;
            bound.aabb.hExtent[0] = 1.0f;
            bound.aabb.hExtent[1] = 1.0f;
            bound.aabb.hExtent[2] = 1.0f;
            newData->getData()->clusterBounds.push_back(bound);

            meshes[MESH_CUBE] = newData;

            buf::uploadLoadedMesh(newData->getData(), cubeVertices, cubeNorm, cubeTexcoords, cubeIndices, 24, 36, MESH_CUBE);
        }

        {
            mesh* newData = new mesh(MESH_SPHERE);
            
            buf::loadFiletoMesh(std::string(DATA_ROOT) + MODEL_OBJ_PATH[MESH_SPHERE], newData->getData(), MESH_SPHERE);
            
            meshes[MESH_SPHERE] = newData;
        }

		{
			mesh* newData = new mesh(MESH_BUNNY);
            
			buf::loadFiletoMesh(std::string(DATA_ROOT) + MODEL_OBJ_PATH[MESH_BUNNY], newData->getData(), MESH_BUNNY);

			meshes[MESH_BUNNY] = newData;
		}

#if ENGINE_DEBUG_MESH
		debugProjectionBuffer = e_globBufAllocator.alloc(nullptr, consts::CONST_PROJ_SIZE, 1, buf::GBF_CBV, buf::RESOURCE_UPLOAD);
#endif // #if ENGINE_DEBUG_MESH

        return true;
	}

    std::vector<uint> terrainGridIndices()
    {
        constexpr uint TILE_SQUARES = 8;
        constexpr uint TILES_PER_AXIS = TERRAIN_GRID_SQUARES / TILE_SQUARES;
        constexpr uint INDICES_PER_SQUARE = 6;
        constexpr uint SQUARES_PER_CLUSTER = TERRAIN_CLUSTER_INDEX_COUNT / INDICES_PER_SQUARE;
        constexpr uint ROWS_PER_CLUSTER = SQUARES_PER_CLUSTER / TILE_SQUARES;
        static_assert(SQUARES_PER_CLUSTER % TILE_SQUARES == 0 && TILE_SQUARES % ROWS_PER_CLUSTER == 0);
        const size_t indexCount = static_cast<size_t>(TERRAIN_GRID_SQUARES) * TERRAIN_GRID_SQUARES * 6;
        std::vector<uint> indices(indexCount, 0u);

        const auto gridIndex = [](const uint u, const uint v) -> uint
        {
            return u + v * TERRAIN_GRID_VERTICES;
        };

        for (uint gy = 0; gy < TILES_PER_AXIS; ++gy)
        {
            for (uint gx = 0; gx < TILES_PER_AXIS; ++gx)
            {
                for (uint ty = 0; ty < TILE_SQUARES; ++ty)
                {
                    for (uint tx = 0; tx < TILE_SQUARES; ++tx)
                    {
                        const uint tileSlot = (ty / ROWS_PER_CLUSTER) * SQUARES_PER_CLUSTER + tx * ROWS_PER_CLUSTER + ty % ROWS_PER_CLUSTER;
                        const uint square = tileSlot + TILE_SQUARES * TILE_SQUARES * gx + gy * TERRAIN_GRID_SQUARES * TILE_SQUARES;
                        const uint u = gx * TILE_SQUARES + tx;
                        const uint v = gy * TILE_SQUARES + ty;
                        const size_t first = static_cast<size_t>(square) * 6;
                        TC_ASSERT(first + 5 < indices.size());

                        indices[first + 0] = gridIndex(u, v);
                        indices[first + 1] = gridIndex(u, v + 1);
                        indices[first + 2] = gridIndex(u + 1, v);
                        indices[first + 3] = gridIndex(u + 1, v);
                        indices[first + 4] = gridIndex(u, v + 1);
                        indices[first + 5] = gridIndex(u + 1, v + 1);
                    }
                }
            }
        }
        return indices;
    }

    meshData* setUpTerrain()
    {
        mesh* newData = new mesh(MESH_TERRAIN);
        meshData* newMeshData = new meshData();

        const std::vector<uint> indices = terrainGridIndices();
        const uint indexCount = static_cast<uint>(indices.size());
        TC_ASSERT(indexCount % TERRAIN_CLUSTER_INDEX_COUNT == 0);
        const uint clusterCount = indexCount / TERRAIN_CLUSTER_INDEX_COUNT;

        newMeshData->lodNum = 1;
        newMeshData->lodData.push_back(lodInfos(clusterCount, indexCount));
        for (uint i = 0; i < clusterCount; ++i)
        {
            newMeshData->lodData[0].indexSize.push_back(TERRAIN_CLUSTER_INDEX_COUNT);
        }

        newMeshData->boundData.halfExtent[msh::AXIS_X] = TERRAIN_HALF_EXTENT[AXIS_X];
        newMeshData->boundData.halfExtent[msh::AXIS_Y] = TERRAIN_HALF_EXTENT[AXIS_Y];
        newMeshData->boundData.halfExtent[msh::AXIS_Z] = TERRAIN_HALF_EXTENT[AXIS_Z];

        newMeshData->boundData.radius = 256.0f;

        meshlet::encodeMeshStreams(*newMeshData, indices, TERRAIN_GRID_VERTICES * TERRAIN_GRID_VERTICES, newMeshData->meshlets);

        newData->init(newMeshData);

        meshes[MESH_TERRAIN] = newData;

        return newMeshData;
    }

    void cleanUp()
    {
        for (uint i = 0; i < MESH_END; ++i)
        {
            if (meshes[i] == nullptr)
            {
                continue;
            }
            meshes[i]->close();
            delete meshes[i];
            meshes[i] = nullptr;
        }
    }

    mesh* getMesh(const uint& idx)
    {
        return meshes[idx];
    }

    mesh* getMesh(const MESH_INDEX idx)
    {
        return meshes[idx];
    }

    void guiMeshSetting(bool& openMeshWindow, uint& meshID)
    {
        const uint meshSize = MESH_END;

        for (uint i = 0; i < meshSize; ++i)
        {
            //mesh* msh = meshes[i];

            const std::string nameText = std::format("Name : {}", MESHNAME[i]);

            ImGui::BulletText(nameText.c_str()); ImGui::SameLine();

            if (ImGui::Button(("View##MESH" + std::to_string(i)).c_str()))
            {
                openMeshWindow = true;
                meshID = i;
            }

            //if (vertexbuffer* vb = msh->getData()->vbs; vb != nullptr)
            //{
            //    uint channel = vb->view.StrideInBytes / 4;
            //    uint size = vb->view.SizeInBytes / (channel * 4);

            //    std::string str = std::format("Vertex Size : {}, Channel : {}", size, channel);

            //    ImGui::Text(str.c_str());
            //}

            //if (vertexbuffer* norm = msh->getData()->norm; norm != nullptr)
            //{
            //    uint channel = norm->view.StrideInBytes / 4;
            //    uint size = norm->view.SizeInBytes / (channel * 4);

            //    std::string str = std::format("Normal Size : {}, Channel : {}", size, channel);

            //    ImGui::Text(str.c_str());
            //}

            //if (indexbuffer* ib = msh->getData()->idx; ib != nullptr)
            //{
            //    uint size = ib->view.SizeInBytes / 4;

            //    std::string str = std::format("Index Size : {}", size);

            //    ImGui::Text(str.c_str());
            //}


        }
    }

#if ENGINE_DEBUG_MESH
	void guiMeshViewSetting(bool openMeshClick, uint meshID)
	{
		if (openMeshClick)
		{
			e_globRenderer.debugFrameBufferRequest(meshID, debugProjectionBuffer);
			openDebugWindow = true;
		}

		if (openDebugWindow)
		{
			framebuffer* fbo = e_globRenderer.getDebugFrameBuffer();
			ImGui::Image((ImTextureID)(fbo->getDescHandle(0).ptr), ImVec2(256.0f, 256.0f), ImVec2(0, 0), ImVec2(1, 1), ImVec4(1, 1, 1, 1), ImGui::GetStyleColorVec4(ImGuiCol_Border));

			static float x = 0;
			static float y = PI / 2.0f;

			bool changed = false;

			ImGui::SameLine();
			ImGui::BeginChild("ArrowButtons", ImVec2(70.0f, 70.0f));
			ImGui::Columns(3, nullptr, false);
			ImGui::PushButtonRepeat(true);
			for (int i = 0; i < 9; i++)
			{
				if (i == 0) if (ImGui::Button("+##ZoomIn")) { meshDebugDrawCamArmLength -= 0.1f; changed = true; }
				if (i == 1) if (ImGui::ArrowButton("meshView##Up", ImGuiDir_Up)) { y -= 0.1f; changed = true; }
				if (i == 2) if (ImGui::Button("-##ZoomOut")) { meshDebugDrawCamArmLength += 0.1f; changed = true; }
				if (i == 3) if (ImGui::ArrowButton("meshView##Left", ImGuiDir_Left)) { x -= 0.1f; changed = true; }
				if (i == 5) if (ImGui::ArrowButton("meshView##Right", ImGuiDir_Right)) { x += 0.1f; changed = true; }
				if (i == 7) if (ImGui::ArrowButton("meshView##Down", ImGuiDir_Down)) { y += 0.1f; changed = true; }
				ImGui::NextColumn();
			}
			ImGui::PopButtonRepeat();

			ImGui::EndChild();

			if (ImGui::Button("Reset##MeshView"))
			{
				meshDebugDrawCamPos = meshDebugDrawCamPos_Default;
				x = 0;
				y = PI / 2.0f;
			}

			if (y > PI) y = PI - 0.01f;
			if (y < 0.0f) y = 0.01f;

			if(ImGui::Button("Close##MeshView"))
			{
				openDebugWindow = false;
			}

			if (changed || openMeshClick)
			{
				const float xPos = std::sinf(x) * std::sinf(y) * meshDebugDrawCamArmLength;
				const float yPos = std::cosf(y) * meshDebugDrawCamArmLength;
				const float zPos = std::cosf(x) * std::sinf(y) * meshDebugDrawCamArmLength;
				meshDebugDrawCamPos = DirectX::XMVECTOR{ xPos, yPos, zPos };
				e_globRenderer.debugFrameBufferRequest(meshID, debugProjectionBuffer);

				const DirectX::XMVECTOR forward = DirectX::XMVector3Normalize(DirectX::XMVectorNegate(meshDebugDrawCamPos));
				const DirectX::XMVECTOR globUp =DirectX::XMVECTOR{ 0.0f, 1.0f, 0.0f };

				const DirectX::XMVECTOR right = DirectX::XMVector3Cross(forward, globUp);
				const DirectX::XMVECTOR up = DirectX::XMVector3Cross(right, forward);

				const DirectX::XMMATRIX view = DirectX::XMMatrixLookToRH(meshDebugDrawCamPos, forward, up);

				const DirectX::XMMATRIX projection = DirectX::XMMatrixPerspectiveFovRH(DirectX::XMConvertToRadians(45.0f), 1.0f, 0.1f, 10.0f);

				DirectX::XMMATRIX viewProj = DirectX::XMMatrixMultiply(view, projection);

				const float* aabbSize = msh::getMesh(meshID)->getData()->boundData.halfExtent;

				float safeExtent[3] =
				{
					(std::max)(aabbSize[msh::AXIS_X], 1e-6f),
					(std::max)(aabbSize[msh::AXIS_Y], 1e-6f),
					(std::max)(aabbSize[msh::AXIS_Z], 1e-6f)
				};

				debugProjectionBuffer->uploadBuffer(sizeof(float) * 4 * 4, 0, &viewProj);
				debugProjectionBuffer->uploadBuffer(sizeof(float) * 3, sizeof(float) * 4 * 4, safeExtent);
			}
		}
	}

	void closeMeshView()
	{
		openDebugWindow = false;
	}
#endif // #if ENGINE_DEBUG_MESH
}

mesh::mesh(int index)
{
    data = new meshData();

    ID = index;
}

bool mesh::init(meshData* meshdata)
{
    if (meshdata == nullptr)
    {
        return false;
    }
    if (meshdata != data)
    {
        delete data;
        data = meshdata;
    }

    return true;
}

void mesh::close()
{
    if(data != nullptr) delete data;
}

int mesh::getId() const
{
    if (static_cast<uint>(msh::MESH_SIZE) <= ID)
    {
        return -1;
    }
    return ID;
}

meshData* mesh::getData() const
{
    return data;
}

//TODO : move this to renderer
void mesh::draw(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& cmdList)
{
    if (data == nullptr || data->lodData.empty() || data->lodData[0].clusterNum == 0)
    {
        return;
    }
    cmdList->DrawInstanced(3 * THREADS_NUM_CLUSTERS, data->lodData[0].clusterNum, 0, 0);
}