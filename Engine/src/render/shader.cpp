#include <render/shader.hpp>
#include <system/logger.hpp>
#include <system/jsonhelper.hpp>
#include <system/gui.hpp>
#include <system/config.hpp>
#include <render/shader_defines.hpp>
#include <render/meshlet.hpp>

#include <d3d12shader.h>
#include <d3dx12.h>

#include <unordered_set>

#include <array>
#include <cstring>
#include <filesystem>
#include <format>
#include <stack>
#include <string>
#include <vector>

namespace shaders
{
	std::vector<shader*> shaders;

	Microsoft::WRL::ComPtr<IDxcUtils> pUtils;
	Microsoft::WRL::ComPtr<IDxcCompiler3> pCompiler;
	Microsoft::WRL::ComPtr<IDxcIncludeHandler> pIncludeHandler;
	Microsoft::WRL::ComPtr<IDxcBlobEncoding> pSource;

	bool loadShaderSource(DxcBuffer& source, LPCWSTR filePath)
	{
		HRESULT hr = pUtils->LoadFile(filePath, nullptr, &pSource);
		if (FAILED(hr) || pSource == nullptr)
		{
			std::wstring fileStr(filePath);
			std::string fileA(fileStr.begin(), fileStr.end());
			std::string errorMsg = std::format("Failed to load shader file: {}", fileA.c_str());
			TC_LOG_ERROR(errorMsg.c_str());
			return false;
		}
		source.Ptr = pSource->GetBufferPointer();
		source.Size = pSource->GetBufferSize();
		source.Encoding = DXC_CP_ACP; // Assume BOM says UTF8 or UTF16 or this is ANSI text.
		return true;
	}

	namespace
	{
		std::wstring makeShaderDefine(const wchar_t* name, uint value)
		{
			return std::format(L"{}={}u", name, value);
		}

		std::vector<std::wstring> sharedConstantDefines()
		{
			std::vector<std::wstring> defines =
			{
				makeShaderDefine(L"MAX_CLUSTERS", MAX_CLUSTERS),
				makeShaderDefine(L"MAX_LODS", MAX_LODS),
				makeShaderDefine(L"CULL_CLUSTER_SIZE_DRAW_ARGS_SLOT", cullslots::CLUSTER_SIZE_DRAW_ARGS_SLOT),
				makeShaderDefine(L"CULL_CLUSTER_SIZE_SURVIVOR_SLOT", cullslots::CLUSTER_SIZE_SURVIVOR_SLOT),
				makeShaderDefine(L"CULL_CLUSTER_SIZE_VISIBLE_RESERVED_SLOT", cullslots::CLUSTER_SIZE_VISIBLE_RESERVED_SLOT),
				makeShaderDefine(L"CULL_CLUSTER_SIZE_DRAW_COUNT_SLOT", cullslots::CLUSTER_SIZE_DRAW_COUNT_SLOT),
				makeShaderDefine(L"CULL_CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT", cullslots::CLUSTER_SIZE_RASTER_ARGS_YZ_SLOT),
				makeShaderDefine(L"CULL_CLUSTER_SIZE_SLOT_COUNT", cullslots::CLUSTER_SIZE_SLOT_COUNT),
				makeShaderDefine(L"CULL_STAT_CLUSTER_CANDIDATE_SLOT", cullslots::STAT_CLUSTER_CANDIDATE_SLOT),
				makeShaderDefine(L"CULL_STAT_FRUSTUM_CULLED_SLOT", cullslots::STAT_FRUSTUM_CULLED_SLOT),
				makeShaderDefine(L"CULL_STAT_HZB_OCCLUDED_SLOT", cullslots::STAT_HZB_OCCLUDED_SLOT),
				makeShaderDefine(L"CULL_STAT_SURVIVOR_SLOT", cullslots::STAT_SURVIVOR_SLOT),
				makeShaderDefine(L"CULL_STAT_TRI_CANDIDATE_SLOT", cullslots::STAT_TRI_CANDIDATE_SLOT),
				makeShaderDefine(L"CULL_STAT_TRI_SURVIVOR_SLOT", cullslots::STAT_TRI_SURVIVOR_SLOT),
				makeShaderDefine(L"CULL_STAT_VISIBLE_DROPPED_SLOT", cullslots::STAT_VISIBLE_DROPPED_SLOT),
				makeShaderDefine(L"CULL_STAT_PASS_SLOT_COUNT", cullslots::STAT_PASS_SLOT_COUNT),
				makeShaderDefine(L"CULL_STAT_PASS1_SNAPSHOT_BASE_SLOT", cullslots::STAT_PASS1_SNAPSHOT_BASE_SLOT),
				makeShaderDefine(L"CULL_DEBUG_STATS_SLOT_COUNT", cullslots::DEBUG_STATS_SLOT_COUNT),
				makeShaderDefine(L"DAGSTAT_P1_NODES_TESTED", dagstats::P1_NODES_TESTED),
				makeShaderDefine(L"DAGSTAT_P1_CLUSTERS_EMITTED", dagstats::P1_CLUSTERS_EMITTED),
				makeShaderDefine(L"DAGSTAT_P1_BVH_INSTANCES", dagstats::P1_BVH_INSTANCES),
				makeShaderDefine(L"DAGSTAT_P2_NODES_TESTED", dagstats::P2_NODES_TESTED),
				makeShaderDefine(L"DAGSTAT_P2_CLUSTERS_EMITTED", dagstats::P2_CLUSTERS_EMITTED),
				makeShaderDefine(L"DAGSTAT_P2_BVH_INSTANCES", dagstats::P2_BVH_INSTANCES),
				makeShaderDefine(L"DAGSTAT_P1_NODES_HZB_DEFERRED", dagstats::P1_NODES_HZB_DEFERRED),
				makeShaderDefine(L"DAGSTAT_P1_DEFER_LIST_FULL", dagstats::P1_DEFER_LIST_FULL),
				makeShaderDefine(L"DAGSTAT_P2_NODES_HZB_CULLED", dagstats::P2_NODES_HZB_CULLED),
				makeShaderDefine(L"DAGSTAT_P2_NODES_REVIVED", dagstats::P2_NODES_REVIVED),
				makeShaderDefine(L"DAGSTAT_GUARD_REJECTED", dagstats::GUARD_REJECTED),
				makeShaderDefine(L"DAGSTAT_P1_SEED_NODES", dagstats::P1_SEED_NODES),
				makeShaderDefine(L"DAGSTAT_P2_SEED_NODES", dagstats::P2_SEED_NODES),
				makeShaderDefine(L"DAGSTAT_P1_NODE_QUEUE_DROPPED", dagstats::P1_NODE_QUEUE_DROPPED),
				makeShaderDefine(L"DAGSTAT_P2_NODE_QUEUE_DROPPED", dagstats::P2_NODE_QUEUE_DROPPED),
				makeShaderDefine(L"DAGSTAT_P1_CLUSTER_QUEUE_DROPPED", dagstats::P1_CLUSTER_QUEUE_DROPPED),
				makeShaderDefine(L"DAGSTAT_P2_CLUSTER_QUEUE_DROPPED", dagstats::P2_CLUSTER_QUEUE_DROPPED),
				makeShaderDefine(L"DAGSTAT_P1_ITERATIONS", dagstats::P1_ITERATIONS),
				makeShaderDefine(L"DAGSTAT_P2_ITERATIONS", dagstats::P2_ITERATIONS),
				makeShaderDefine(L"DAGSTAT_P1_ITEMS", dagstats::P1_ITEMS),
				makeShaderDefine(L"DAGSTAT_P2_ITEMS", dagstats::P2_ITEMS),
				makeShaderDefine(L"DAGSTAT_P1_EMPTY_POLLS", dagstats::P1_EMPTY_POLLS),
				makeShaderDefine(L"DAGSTAT_P2_EMPTY_POLLS", dagstats::P2_EMPTY_POLLS),
				makeShaderDefine(L"DAGSTAT_P1_GROUPS_WITH_WORK", dagstats::P1_GROUPS_WITH_WORK),
				makeShaderDefine(L"DAGSTAT_P2_GROUPS_WITH_WORK", dagstats::P2_GROUPS_WITH_WORK),
				makeShaderDefine(L"DAGSTAT_P1_ITERATION_CAP_HIT", dagstats::P1_ITERATION_CAP_HIT),
				makeShaderDefine(L"DAGSTAT_P2_ITERATION_CAP_HIT", dagstats::P2_ITERATION_CAP_HIT),
				makeShaderDefine(L"TRAV_NOT_READY", traversal::NOT_READY),
				makeShaderDefine(L"TRAV_INSTANCE_BITS", traversal::INSTANCE_BITS),
				makeShaderDefine(L"TRAV_NODE_INDEX_BITS", traversal::NODE_INDEX_BITS),
				makeShaderDefine(L"TRAV_NODE_INSTANCE_SHIFT", traversal::NODE_INSTANCE_SHIFT),
				makeShaderDefine(L"TRAV_NODE_RETEST_BIT", traversal::NODE_RETEST_BIT),
				makeShaderDefine(L"TRAV_CLUSTER_INDEX_BITS", traversal::CLUSTER_INDEX_BITS),
				makeShaderDefine(L"TRAV_CLUSTER_INSTANCE_SHIFT", traversal::CLUSTER_INSTANCE_SHIFT),
				makeShaderDefine(L"TRAV_NODE_QUEUE_CAPACITY", traversal::NODE_QUEUE_CAPACITY),
				makeShaderDefine(L"TRAV_DEFERRED_CAPACITY", traversal::DEFERRED_CAPACITY),
				makeShaderDefine(L"TRAV_CLUSTER_QUEUE_CAPACITY", traversal::CLUSTER_QUEUE_CAPACITY),
				makeShaderDefine(L"TRAV_RASTER_MAX_GROUPS", traversal::RASTER_MAX_GROUPS),
				makeShaderDefine(L"TRAV_MAX_SEED_DEPTH", traversal::MAX_SEED_DEPTH),
				makeShaderDefine(L"TRAV_SEED_GROUPS", traversal::SEED_GROUPS),
				makeShaderDefine(L"TRAV_MAX_GROUPS", traversal::MAX_GROUPS),
				makeShaderDefine(L"TRAV_MAX_BATCH", traversal::MAX_BATCH),
				makeShaderDefine(L"TRAV_DEBUG_ITERATION_CAP", traversal::DEBUG_ITERATION_CAP),
				makeShaderDefine(L"TRAV_DEFAULT_SEED_DEPTH", traversal::DEFAULT_SEED_DEPTH),
				makeShaderDefine(L"TRAV_DEFAULT_GROUPS", traversal::DEFAULT_GROUPS),
				makeShaderDefine(L"TRAV_DEFAULT_NODE_BATCH", traversal::DEFAULT_NODE_BATCH),
				makeShaderDefine(L"TRAV_DEFAULT_CLUSTER_BATCH", traversal::DEFAULT_CLUSTER_BATCH),
				makeShaderDefine(L"TRAV_THREADS", traversal::THREADS),
				makeShaderDefine(L"TRAV_FILL_THREADS", traversal::FILL_THREADS),
				makeShaderDefine(L"TRAV_TRAVERSE_CONSTS_DWORDS", traversal::TRAVERSE_CONSTS_DWORDS),
				makeShaderDefine(L"TRAV_QUEUE_FILL_CONSTS_DWORDS", traversal::QUEUE_FILL_CONSTS_DWORDS),
				makeShaderDefine(L"TRAV_HDR_NODE_WRITE", traversal::HDR_NODE_WRITE),
				makeShaderDefine(L"TRAV_HDR_NODE_READ", traversal::HDR_NODE_READ),
				makeShaderDefine(L"TRAV_HDR_NODE_PENDING", traversal::HDR_NODE_PENDING),
				makeShaderDefine(L"TRAV_HDR_DEFERRED_COUNT", traversal::HDR_DEFERRED_COUNT),
				makeShaderDefine(L"TRAV_HDR_P1_CLUSTER_WRITE", traversal::HDR_P1_CLUSTER_WRITE),
				makeShaderDefine(L"TRAV_HDR_P1_CLUSTER_READ", traversal::HDR_P1_CLUSTER_READ),
				makeShaderDefine(L"TRAV_HDR_P2_CLUSTER_WRITE", traversal::HDR_P2_CLUSTER_WRITE),
				makeShaderDefine(L"TRAV_HDR_P2_CLUSTER_READ", traversal::HDR_P2_CLUSTER_READ),
				makeShaderDefine(L"TRAV_HEADER_BYTES", traversal::HEADER_BYTES),
				makeShaderDefine(L"TRAV_HEADER_DWORDS", traversal::HEADER_DWORDS),
				makeShaderDefine(L"TRAV_INSTANCE_TABLE_OFFSET", traversal::INSTANCE_TABLE_OFFSET),
				makeShaderDefine(L"TRAV_GROUP_WORK_OFFSET", traversal::GROUP_WORK_OFFSET),
				makeShaderDefine(L"TRAV_NODE_QUEUE_OFFSET", traversal::NODE_QUEUE_OFFSET),
				makeShaderDefine(L"TRAV_P1_CLUSTER_QUEUE_OFFSET", traversal::P1_CLUSTER_QUEUE_OFFSET),
				makeShaderDefine(L"TRAV_P2_CLUSTER_QUEUE_OFFSET", traversal::P2_CLUSTER_QUEUE_OFFSET),
				makeShaderDefine(L"TRAV_DEFERRED_OFFSET", traversal::DEFERRED_OFFSET),
				makeShaderDefine(L"TRAV_BYTES", traversal::BYTES),
				makeShaderDefine(L"TRAV_FRAME_FILL_DWORDS", traversal::FRAME_FILL_DWORDS),
				makeShaderDefine(L"TRAV_PASS2_FILL_DWORDS", traversal::PASS2_FILL_DWORDS),
				makeShaderDefine(L"TRAV_FILL_GROUPS", traversal::FILL_GROUPS),
				makeShaderDefine(L"MAX_OBJECTS", MAX_OBJECTS),
				makeShaderDefine(L"MAX_MESHES_LOD", MAX_MESHES_LOD),
				makeShaderDefine(L"MAX_DAG_BVH_NODES", MAX_DAG_BVH_NODES),
			};
#if ENGINE_DEBUG_CULLTEST
			defines.push_back(makeShaderDefine(L"CULL_TEST_FORCE_FLAT_DAG", culltestcapture::SHADER_FLAG_FORCE_FLAT_DAG));
			defines.push_back(makeShaderDefine(L"CULL_TEST_NO_DAG_FRUSTUM", culltestcapture::SHADER_FLAG_NO_DAG_FRUSTUM));
			defines.push_back(makeShaderDefine(L"CULL_TEST_CAPTURE", culltestcapture::SHADER_FLAG_CAPTURE));
			defines.push_back(makeShaderDefine(L"CULL_TEST_FORCE_NODE_DEFER", culltestcapture::SHADER_FLAG_FORCE_NODE_DEFER));
			defines.push_back(makeShaderDefine(L"CULL_TEST_FORCE_NODE_DEFER_ODD", culltestcapture::SHADER_FLAG_FORCE_NODE_DEFER_ODD));
			defines.push_back(makeShaderDefine(L"CULL_TEST_MAIN_COUNT_OFFSET", culltestcapture::MAIN_COUNT_OFFSET));
			defines.push_back(makeShaderDefine(L"CULL_TEST_POST_COUNT_OFFSET", culltestcapture::POST_COUNT_OFFSET));
			defines.push_back(makeShaderDefine(L"CULL_TEST_ENTRY_BYTES", culltestcapture::ENTRY_BYTES));
			defines.push_back(makeShaderDefine(L"CULL_TEST_MAIN_ENTRIES_OFFSET", culltestcapture::MAIN_ENTRIES_OFFSET));
			defines.push_back(makeShaderDefine(L"CULL_TEST_POST_ENTRIES_OFFSET", culltestcapture::POST_ENTRIES_OFFSET));
			defines.push_back(makeShaderDefine(L"CULL_TEST_FLAG_SURVIVED", culltestcapture::FLAG_SURVIVED));
			defines.push_back(makeShaderDefine(L"CULL_TEST_FLAG_HZB_OCCLUDED", culltestcapture::FLAG_HZB_OCCLUDED));
			defines.push_back(makeShaderDefine(L"CULL_TEST_FLAG_FRUSTUM_CULLED", culltestcapture::FLAG_FRUSTUM_CULLED));
#endif // #if ENGINE_DEBUG_CULLTEST
			defines.push_back(makeShaderDefine(L"MESHLET_DELTA_BITS", meshlet::DELTA_BITS));
			defines.push_back(makeShaderDefine(L"MESHLET_BASE_BITS", meshlet::BASE_BITS));
			defines.push_back(makeShaderDefine(L"MESHLET_TRIANGLE_BITS", meshlet::TRIANGLE_BITS));
#if ENGINE_USE_MS
			defines.push_back(makeShaderDefine(L"MESH_MS_THREADS", MESH_MS_THREADS));
			defines.push_back(makeShaderDefine(L"MESH_MS_MAX_PRIMITIVES", MESH_MS_MAX_PRIMITIVES));
			defines.push_back(makeShaderDefine(L"MESH_MS_MAX_VERTICES", MESH_MS_MAX_VERTICES));
			defines.push_back(makeShaderDefine(L"MESH_MS_TASK_THREADS", MESH_MS_TASK_THREADS));
#endif // ENGINE_USE_MS
			defines.push_back(makeShaderDefine(L"MATERIAL_RECORD_DWORDS", consts::MATERIAL_RECORD_DWORDS));
			defines.push_back(makeShaderDefine(L"MATERIAL_FLAG_ALBEDO_TEXTURE", consts::MATERIAL_FLAG_ALBEDO_TEXTURE));
			return defines;
		}
	}

	bool compileShader(const std::wstring& filePath, LPCWSTR entry, LPCWSTR target, DxcBuffer source, Microsoft::WRL::ComPtr<IDxcResult>& pResults)
	{
		std::wstring path = filePath + L".cso";
		std::vector<std::wstring> defineStorage =
		{
			std::format(L"MAX_MESHES={}", MAX_MESHES),
			std::format(L"DAG_BVH_HEADER_BYTES={}", DAG_BVH_HEADER_BYTES),
			std::format(L"DAG_BVH_QUEUE_CAPACITY={}", DAG_BVH_QUEUE_CAPACITY),
			std::format(L"DAG_SPHERE_RELATIVE_TOLERANCE={}f", DAG_SPHERE_RELATIVE_TOLERANCE),
			std::format(L"DAG_SPHERE_ABSOLUTE_TOLERANCE={}f", DAG_SPHERE_ABSOLUTE_TOLERANCE),
			std::format(L"DAG_NODE_HZB_MARGIN={}f", DAG_NODE_HZB_MARGIN),
			std::format(L"CULL_STATS={}", ENGINE_DEBUG_BUFFER ? 1 : 0),
			std::format(L"CULL_TEST={}", ENGINE_DEBUG_CULLTEST ? 1 : 0),
			std::format(L"ENGINE_USE_MS={}", ENGINE_USE_MS),
		};
		for (const std::wstring& sharedDefine : sharedConstantDefines())
		{
			defineStorage.push_back(sharedDefine);
		}
		std::vector<LPCWSTR> pszArgs =
		{
			path.c_str(),
			L"-E", entry,
			L"-T", target,
			L"-Zs",                      // Enable debug information (slim format)
		};
		for (const std::wstring& define : defineStorage)
		{
			pszArgs.push_back(L"-D");
			pszArgs.push_back(define.c_str());
		}

		HRESULT compileStatus = pCompiler->Compile(
			&source,                // Source buffer.
			pszArgs.data(),         // Array of pointers to arguments.
			static_cast<UINT32>(pszArgs.size()), // Number of arguments.
			pIncludeHandler.Get(),  // User-provided interface to handle #include directives (optional).
			IID_PPV_ARGS(&pResults) // Compiler output status, buffer, and errors.
		);

		std::string fileStr;
		fileStr.reserve(filePath.size());
		for (wchar_t c : filePath)
		{
			fileStr += static_cast<char>(c);
		}
		if (compileStatus != S_OK)
		{
			std::string warning = std::format("Failed to compile shader : {} : {}", fileStr.c_str(), compileStatus);
			TC_LOG_ERROR(warning.c_str());
		}

		if (pResults == nullptr)
		{
			return false;
		}

		Microsoft::WRL::ComPtr<IDxcBlobUtf8> pErrors = nullptr;
		pResults->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&pErrors), nullptr);

		if (pErrors != nullptr && pErrors->GetStringLength() != 0)
		{
			std::string warning = std::format("Warning on compile shader : {} : \n{}", fileStr.c_str(), pErrors->GetStringPointer());
			TC_LOG_WARNING(warning.c_str());
		}

		HRESULT hrStatus = E_FAIL;
		const HRESULT statusResult = pResults->GetStatus(&hrStatus);
		if (compileStatus != S_OK || FAILED(statusResult) || FAILED(hrStatus))
		{
			std::string errorMsg = std::format("Failed to compile Shader! : {}", fileStr.c_str());
			TC_LOG_ERROR(errorMsg.c_str());
			return false;
		}

		return true;
	}

	bool loadResources()
	{
		std::vector<shaderJson> shaderJsons;

		readJsonBuffer(shaderJsons, JSON_FILE_NAME::SHADER_FILE);

		const HRESULT utilsResult = DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(&pUtils));
		TC_CONDITIONB(SUCCEEDED(utilsResult), "Failed to create DXC utils");
		const HRESULT compilerResult = DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&pCompiler));
		TC_CONDITIONB(SUCCEEDED(compilerResult), "Failed to create DXC compiler");
		const HRESULT includeHandlerResult = pUtils->CreateDefaultIncludeHandler(&pIncludeHandler);
		TC_CONDITIONB(SUCCEEDED(includeHandlerResult), "Failed to create default include handler");

		shaders.resize(shaderJsons.size());

		for (auto shaderData : shaderJsons)
		{
			if (shaderData.shaderIndex >= shaders.size())
			{
				TC_LOG_ERROR(std::format("shader.json: shaderIndex {} for {} ({}) is out of range (table size {})", shaderData.shaderIndex, shaderData.shaderFile, shaderData.entryPoint, shaders.size()).c_str());
				continue;
			}
			if (shaders[shaderData.shaderIndex] != nullptr)
			{
				TC_LOG_ERROR(std::format("shader.json: shaderIndex {} for {} ({}) is already loaded; duplicate entry skipped", shaderData.shaderIndex, shaderData.shaderFile, shaderData.entryPoint).c_str());
				continue;
			}

			if (shaderData.shaderType > shaders::SHADER_AS)
			{
				TC_LOG_ERROR(std::format("shader.json: shaderType {} for {} ({}) is not a known shader type", shaderData.shaderType, shaderData.shaderFile, shaderData.entryPoint).c_str());
				continue;
			}
#if !ENGINE_USE_MS
			if (shaderData.shaderType == shaders::SHADER_MS || shaderData.shaderType == shaders::SHADER_AS)
			{
				continue;
			}
#endif // !ENGINE_USE_MS

			std::wstring filePath = std::wstring(shaderData.shaderFile.begin(), shaderData.shaderFile.end());
			std::wstring entryPoint = std::wstring(shaderData.entryPoint.begin(), shaderData.entryPoint.end());
			std::wstring target = std::wstring(shaderData.target.begin(), shaderData.target.end());

			DxcBuffer Source{};
			if (!loadShaderSource(Source, filePath.c_str()))
			{
				continue;
			}
			Microsoft::WRL::ComPtr<IDxcResult> pResults;
			if (!compileShader(filePath, entryPoint.c_str(), target.c_str(), Source, pResults))
			{
				std::string fileA(filePath.begin(), filePath.end());
				std::string entryA(entryPoint.begin(), entryPoint.end());
				std::string errorMsg = std::format("Failed to compile shader: {} ({})", fileA.c_str(), entryA.c_str());
				TC_LOG_ERROR(errorMsg.c_str());
				continue;
			}

			shader* newShader = new shader();

			newShader->setshaderSource(pResults, (shaders::SHADER_TYPE)shaderData.shaderType, shaderData.entryPoint);
			if (!newShader->decipherHLSL())
			{
				const std::string fileA(filePath.begin(), filePath.end());
				const std::string entryA(entryPoint.begin(), entryPoint.end());
				const std::string errorMsg = std::format("Failed to decipher shader: {} ({})", fileA.c_str(), entryA.c_str());
				TC_LOG_ERROR(errorMsg.c_str());
				delete newShader;
				continue;
			}

			shaders[shaderData.shaderIndex] = newShader;
		}

		return true;
	}

	void cleanup()
	{
		for (uint i = 0; i < shaders.size(); ++i)
		{
			if (shaders[i] == nullptr)
			{
				continue;
			}
			shaders[i]->close();
			delete shaders[i];
		}

		shaders.clear();
	}

	shader* getShader(const uint index)
	{
		if (index >= shaders.size())
		{
			return nullptr;
		}
		return shaders[index];
	}

	static char bytes[1024 * 16];
	std::ifstream::pos_type endFile;

	void DirectoryTreeViewRecursive(const std::filesystem::path& path, uint* count, uint& selection_mask, std::filesystem::path& selectedPath)
	{
		ImGuiTreeNodeFlags base_flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_SpanFullWidth;

		bool any_node_clicked = false;

		for (const auto& entry : std::filesystem::directory_iterator(path))
		{
			ImGuiTreeNodeFlags node_flags = base_flags;
			const bool is_selected = (selection_mask == *count);
			if (is_selected) node_flags |= ImGuiTreeNodeFlags_Selected;

			std::string name = entry.path().string();

			auto lastSlash = name.find_last_of("/\\");
			lastSlash = lastSlash == std::string::npos ? 0 : lastSlash + 1;
			name = name.substr(lastSlash, name.size() - lastSlash);

			bool entryIsFile = !std::filesystem::is_directory(entry.path());
			if (entryIsFile) node_flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;

			bool node_open = ImGui::TreeNodeEx((void*)(count), node_flags, name.c_str());

			if (ImGui::IsItemClicked())
			{
				selection_mask = *count;
				any_node_clicked = true;

				if (entryIsFile)
				{
					selectedPath = entry.path();
				}
				else
				{
					selectedPath.clear();
				}
			}

			(*count)--;

			if (!entryIsFile)
			{
				if (node_open)
				{
					DirectoryTreeViewRecursive(entry.path(), count, selection_mask, selectedPath);

					ImGui::TreePop();
				}
				else
				{
					for ([[maybe_unused]] const auto& e : std::filesystem::recursive_directory_iterator(entry.path())) (*count)--;
				}
			}
		}
	}

	void guiShaderSourceSetting()
	{
		uint32_t count = 0;
		for ([[maybe_unused]] const auto& entry : std::filesystem::recursive_directory_iterator(config::shaderBasePath)) count++;

		static uint selection_mask = 0;
		static uint prev_selection_mask = 0;
		static std::filesystem::path selectedPath;

		ImGui::BeginChild("left pane", ImVec2(150, 0), ImGuiChildFlags_Border | ImGuiChildFlags_ResizeX);

		DirectoryTreeViewRecursive(config::shaderBasePath, &count, selection_mask, selectedPath);

		ImGui::EndChild();

		ImGui::SameLine();

		ImGui::BeginChild("item view", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()));

		if (!selectedPath.empty())
		{
			if (prev_selection_mask != selection_mask)
			{
				memset(bytes, '\0', endFile);

				std::ifstream ifs(selectedPath.c_str(), std::ios::in | std::ios::binary | std::ios::ate);

				endFile = ifs.tellg();
				ifs.seekg(0, std::ios::beg);

				ifs.read(bytes, endFile);

				prev_selection_mask = selection_mask;
			}

			static ImGuiInputTextFlags flags = ImGuiInputTextFlags_AllowTabInput;
			ImGui::InputTextMultiline("##source", bytes, IM_ARRAYSIZE(bytes), ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 32), flags);

			if (ImGui::Button("Save"))
			{
				std::ofstream ofs(selectedPath.c_str(), std::ios::out | std::ios::binary | std::ios::ate);

				ofs.write(bytes, (int)strlen(bytes));
			}

			ImGui::SameLine();
		}

		ImGui::EndChild();
	}

	void guiShaderSetting()
	{
		uint shaderIndex = 0;
		uint shaderNum = (uint)shaders.size();

		for (shaderIndex = 0; shaderIndex < shaderNum; ++shaderIndex)
		{
			shader* sh = shaders[shaderIndex];
			if (sh == nullptr)
			{
				continue;
			}

			if (ImGui::TreeNode(sh->getName().c_str()))
			{
				if (!sh->bufData.constantContainer.empty())
				{
					ImGui::BulletText("Constant");
					for (const auto& constant : sh->bufData.constantContainer)
					{
						ImGui::Text(("Name : " + constant.name).c_str());
						ImGui::Text("size : %d, loc : %d", constant.data, constant.loc);
					}
				}

				if (!sh->bufData.inputContainer.empty())
				{
					ImGui::BulletText("Input");
					for (const auto& input : sh->bufData.inputContainer)
					{
						ImGui::Text(("Name : " + input.name).c_str());
						ImGui::Text("size : float%d, loc : %d", input.data, input.loc);
					}
				}

				if (!sh->bufData.outputContainer.empty())
				{
					ImGui::BulletText("Output");
					for (const auto& output : sh->bufData.outputContainer)
					{
						ImGui::Text(("Name : " + output.name).c_str());
						ImGui::Text("size : float%d, loc : %d", output.data, output.loc);
					}
				}

				if (!sh->bufData.samplerContainer.empty())
				{
					ImGui::BulletText("Sampler");
					for (const auto& sampler : sh->bufData.samplerContainer)
					{
						ImGui::Text(("Name : " + sampler.name).c_str());
						ImGui::Text("loc : %d", sampler.loc);
					}
				}

				if (!sh->bufData.textureContainer.empty())
				{
					ImGui::BulletText("Texture");
					for (const auto& texture : sh->bufData.textureContainer)
					{
						ImGui::Text(("Name : " + texture.name).c_str());
						ImGui::Text("loc : %d", texture.loc);
					}
				}

				ImGui::TreePop();
			}
		}
	}

	uint getShaderLocFromName(std::string name)
	{
		uint num = 0;
		if (name[0] == 'c' && name[1] == 'b')
		{
			num = std::stoi(name.substr(2));
			num = GET_HLSL_LOC_CBV(num);
		}
		else if (name[0] == 't')
		{
			num = std::stoi(name.substr(1));
			num = GET_HLSL_LOC_SRV(num);
		}
		else if (name[0] == 's')
		{
			num = std::stoi(name.substr(1));
			num = GET_HLSL_LOC_SAMP(num);
		}
		else if (name[0] == 'u')
		{
			num = std::stoi(name.substr(1));
			num = GET_HLSL_LOC_UAV(num);
		}
		else
		{
			TC_BREAK();
		}

		return num;
	}
}

void shader::close()
{
	inputs.clear();

	shaderSource.Reset();
}

void shader::setshaderSource(const Microsoft::WRL::ComPtr<IDxcResult>& result, shaders::SHADER_TYPE shaderType, std::string shaderName)
{
	Microsoft::WRL::ComPtr<IDxcBlobUtf16> pShaderName = nullptr;
	result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&shaderSource), &pShaderName);

	type = shaderType;
	name = std::move(shaderName);
}

bool shader::decipherHLSL()
{
	if (shaderSource == nullptr)
	{
		TC_LOG_ERROR("decipherHLSL: shader has no compiled object");
		return false;
	}

	DxcBuffer source{};
	source.Ptr = shaderSource->GetBufferPointer();
	source.Size = shaderSource->GetBufferSize();

	Microsoft::WRL::ComPtr<IDxcResult> pResults;
	const HRESULT disassembleResult = shaders::pCompiler->Disassemble(&source, IID_PPV_ARGS(&pResults));
	if (FAILED(disassembleResult) || pResults == nullptr)
	{
		TC_LOG_ERROR("decipherHLSL: disassembly failed");
		return false;
	}
	Microsoft::WRL::ComPtr<IDxcBlobUtf8> pText = nullptr;
	pResults->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(&pText), nullptr);
	if (pText == nullptr)
	{
		TC_LOG_ERROR("decipherHLSL: disassembly text is missing");
		return false;
	}
	std::string sourceString;
	sourceString.assign(reinterpret_cast<const char*>(pText->GetBufferPointer()), pText->GetBufferSize());

	if (type != shaders::SHADER_CS && type != shaders::SHADER_MS && type != shaders::SHADER_AS)
	{
		//input signature
		{
			size_t searchPos = 0;
			bool foundTable = false;

			static const std::string kInputSigHeader = "Input signature:";
			while (!foundTable) {
				auto matchPos = sourceString.find(kInputSigHeader, searchPos);
				if (matchPos == std::string::npos) break;
				auto find = matchPos + kInputSigHeader.size();

				auto headerLineStart = sourceString.find_first_not_of("; \n\r", find);
				if (headerLineStart == std::string::npos) break;

				auto headerLineEnd = sourceString.find("\n", headerLineStart);
				if (headerLineEnd == std::string::npos) break;

				std::string headerLine = sourceString.substr(headerLineStart, headerLineEnd - headerLineStart);

				if (headerLine.find("Mask") == std::string::npos ||
					(headerLine.find("Register") == std::string::npos && headerLine.find("Format") == std::string::npos)) {
					searchPos = headerLineEnd + 1;
					continue;
				}

				foundTable = true;

				find = headerLineEnd + 1;
				find = sourceString.find("\n", find) + 1;
				find = sourceString.find("; ", find) + 1;

				while (true)
				{
					auto find2 = sourceString.find("\n", find) + 1;
					std::string line = sourceString.substr(find, find2 - find);
					find = find2;

					if (line.find(";\n") != std::string::npos)
					{
						break;
					}

					shaders::hlslBuf hlslbuf;

					uint variableIndex = 0;

					find2 = 0;

					while (true)
					{
						find2 = line.find_first_not_of("; ", find2);

						if (find2 == std::string::npos)
						{
							break;
						}
						if (line.find("no parameters") != std::string::npos)
						{
							break;
						}

						auto find3 = line.find_first_of(' ', find2);
						if (find3 == std::string::npos) find3 = line.size();
						std::string str = line.substr(find2, find3 - find2);

						if (variableIndex == 0)
						{
							hlslbuf.name = str;
						}
						else if (variableIndex == 2)
						{
							hlslbuf.data = (uint)str.size();
						}
						else if (variableIndex == 3)
						{
							hlslbuf.loc = std::stoi(str);
						}
						else if (variableIndex == 5)
						{
							uint channelSize = hlslbuf.data;

							if (str == "uint")
							{
								if (channelSize == 4)
								{
									hlslbuf.data = DXGI_FORMAT_R32G32B32A32_UINT;
								}
								else if (channelSize == 3)
								{
									hlslbuf.data = DXGI_FORMAT_R32G32B32_UINT;
								}
								else if (channelSize == 2)
								{
									hlslbuf.data = DXGI_FORMAT_R32G32_UINT;
								}
								else if (channelSize == 1)
								{
									hlslbuf.data = DXGI_FORMAT_R32_UINT;
								}
							}
							else
							{
								if (channelSize == 4)
								{
									hlslbuf.data = DXGI_FORMAT_R32G32B32A32_FLOAT;
								}
								else if (channelSize == 3)
								{
									hlslbuf.data = DXGI_FORMAT_R32G32B32_FLOAT;
								}
								else if (channelSize == 2)
								{
									hlslbuf.data = DXGI_FORMAT_R32G32_FLOAT;
								}
								else if (channelSize == 1)
								{
									hlslbuf.data = DXGI_FORMAT_R32_FLOAT;
								}
							}
						}
						find2 = find3;

						++variableIndex;
					}

					bufData.inputContainer.push_back(hlslbuf);
				}
			}
		}

		//output signature
		{
			size_t searchPos = 0;
			bool foundTable = false;

			static const std::string kOutputSigHeader = "Output signature:";
			while (!foundTable) {
				auto matchPos = sourceString.find(kOutputSigHeader, searchPos);
				if (matchPos == std::string::npos) break;
				auto find = matchPos + kOutputSigHeader.size();

				auto headerLineStart = sourceString.find_first_not_of("; \n\r", find);
				if (headerLineStart == std::string::npos) break;

				auto headerLineEnd = sourceString.find("\n", headerLineStart);
				if (headerLineEnd == std::string::npos) break;

				std::string headerLine = sourceString.substr(headerLineStart, headerLineEnd - headerLineStart);

				if (headerLine.find("Mask") == std::string::npos ||
					(headerLine.find("Register") == std::string::npos && headerLine.find("Format") == std::string::npos)) {
					searchPos = headerLineEnd + 1;
					continue;
				}

				foundTable = true;

				find = headerLineEnd + 1;
				find = sourceString.find("\n", find) + 1;
				find = sourceString.find("; ", find) + 1;

				while (true)
				{
					auto find2 = sourceString.find("\n", find) + 1;
					std::string line = sourceString.substr(find, find2 - find);
					find = find2;

					if (line.find(";\n") != std::string::npos)
					{
						break;
					}
					if (line.find("no parameters") != std::string::npos)
					{
						break;
					}

					shaders::hlslBuf hlslbuf;

					uint variableIndex = 0;

					find2 = 0;

					while (true)
					{
						find2 = line.find_first_not_of("; ", find2);

						if (find2 == std::string::npos)
						{
							break;
						}

						auto find3 = line.find_first_of(' ', find2);
						if (find3 == std::string::npos) find3 = line.size();
						std::string str = line.substr(find2, find3 - find2);

						if (variableIndex == 0)
						{
							hlslbuf.name = str;
						}
						if (variableIndex == 2)
						{
							hlslbuf.data = (uint)str.size();
						}
						if (variableIndex == 3)
						{
							hlslbuf.loc = std::stoi(str);
						}
						find2 = find3;

						++variableIndex;
					}

					bufData.outputContainer.push_back(hlslbuf);
				}
			}
		}
	}

	//constant buffer
	{
		auto find = sourceString.find("Resource Bindings:");
		find = sourceString.find("\n", find) + 1; // blank ";" line
		find = sourceString.find("\n", find) + 1; // header line ("Name Type Format ...")
		find = sourceString.find("\n", find) + 1; // dashes line
		find = sourceString.find("\n", find) + 1; // first data line (or blank if none)
		find = sourceString.find("; ", find) + 1;

		while (true)
		{
			auto find2 = sourceString.find("\n", find) + 1;
			std::string line = sourceString.substr(find, find2 - find);
			find = find2;

			if (line.find(";\n") != std::string::npos)
			{
				break;
			}

			if (line.find("ViewId state:") != std::string::npos)
			{
				break;
			}

			shaders::hlslBuf hlslbuf;

			uint variableIndex = 0;

			find2 = 0;

			while (true)
			{
				find2 = line.find_first_not_of("; ", find2);

				if (find2 == std::string::npos)
				{
					break;
				}

				auto find3 = line.find_first_of(' ', find2);
				if (find3 == std::string::npos) find3 = line.size();
				std::string str = line.substr(find2, find3 - find2);

				if (variableIndex == 4)
				{
					std::string cBufferLoc;

					if (str.find("CB") != std::string::npos)
					{
						cBufferLoc = str.substr(2);
					}
					else
					{
						cBufferLoc = str.substr(1);
					}
					hlslbuf.loc = std::stoi(cBufferLoc);
				}

				if (variableIndex == 5)
				{
					std::string cBufferLoc;

					if (str.find("cb") != std::string::npos)
					{
						cBufferLoc = str.substr(2);
						hlslbuf.loc = std::stoi(cBufferLoc);
						bufData.constantContainer.push_back(hlslbuf);
					}
					else if (str.find("s") != std::string::npos)
					{
						cBufferLoc = str.substr(1);
						hlslbuf.loc = std::stoi(cBufferLoc);
						bufData.samplerContainer.push_back(hlslbuf);
					}
					else if(str.find("t") != std::string::npos)
					{
						cBufferLoc = str.substr(1);
						hlslbuf.loc = std::stoi(cBufferLoc);
						bufData.textureContainer.push_back(hlslbuf);
					}
					else
					{
						TC_ASSERT(type == shaders::SHADER_CS || type == shaders::SHADER_MS || type == shaders::SHADER_AS);
						cBufferLoc = str.substr(1);
						hlslbuf.loc = std::stoi(cBufferLoc);
						bufData.outputContainer.push_back(hlslbuf);
					}

					break;
				}

				find2 = find3;

				++variableIndex;
			}
		}

		uint cbufferNum = 0;
		if (bufData.constantContainer.size() != 0)
		{
			static const uint hostlayoutPrefixLen = (uint)strlen("%hostlayout.");

			find = sourceString.find("\n%hostlayout") + 1;

			while (true)
			{
				auto find2 = sourceString.find("\n", find) + 1;
				std::string line = sourceString.substr(find, find2 - find);

				if (auto findcb = line.find("%cb_"); findcb != std::string::npos)
				{
					find = findcb;
					break;
				}

				find = find2;

				if (line.size() == 1)
				{
					break;
				}

				find2 = 0;

				auto find3 = line.find("%hostlayout");

				if (find3 == std::string::npos)
				{
					break;
				}

				find3 += hostlayoutPrefixLen;

				find2 = line.find(" ");

				std::string Name = line.substr(find3, find2 - find3);

				if (Name.find("struct") != std::string::npos)
				{
					continue;
				}

				if (Name.empty())
				{
					break;
				}

				bufData.constantContainer[cbufferNum].name = Name;

				uint size = 0;

				find2 = line.find("type { ") + 7;
				while (true)
				{
					line = line.substr(find2);
					find3 = line.find_first_of(", }");
					std::string constantName = line.substr(0, find3);

					if (constantName.find("i32") != std::string::npos || constantName.find("float") != std::string::npos)
					{
						size += 4;
						find2 = line.find_first_not_of(", }", find3);
						continue;
					}

					if (constantName.size() < 3)
					{
						break;
					}

					//get size from struct
					{
						auto constantSizePos = sourceString.find(constantName + " = type { ") + constantName.size() + 11;
						std::string constantSizeString = sourceString.substr(constantSizePos);

						uint stringIndex = 0;

						uint cumulate = 1;

						while (true)
						{
							char c = constantSizeString[stringIndex];

							if (c == '}') break;
							else if (c == 'f')
							{
								size += cumulate * 4;
								cumulate = 1;
								stringIndex += 5;
							}
							else if (c == 'i')
							{
								size += cumulate * 4;
								cumulate = 1;
								stringIndex += 3;
							}
							uint num = 0;
							while (c >= '0' && c <= '9')
							{
								uint i = static_cast<uint>(c - '0');
								num = num * 10 + i;
								++stringIndex;
								c = constantSizeString[stringIndex];
							}
							if (num != 0) cumulate *= num;

							++stringIndex;
						}
					}

					find2 = line.find_first_not_of(", }", find3);
				}
				bufData.constantContainer[cbufferNum].data = size;
				
				++cbufferNum;
			}

			while (bufData.constantContainer.size() != cbufferNum)
			{
				find = sourceString.find("\n%cb_", find);
				if (find == std::string::npos)
				{
					std::string errorMsg = std::format("Failed to find cbuffer layout in shader disassembly for cbuffer at location {}", bufData.constantContainer[cbufferNum].loc);
					TC_LOG_ERROR(errorMsg.c_str());
					break;
				}
				find += 1;

				auto find2 = sourceString.find("\n", find) + 1;
				std::string line = sourceString.substr(find, find2 - find);
				find = find2 - 1;

				find2 = line.find(" ");

				std::string Name = line.substr(1, find2 - 1);

				bufData.constantContainer[cbufferNum].name = Name;

				find2 = line.find("type { ");
				if (find2 == std::string::npos)
				{
					std::string errorMsg = std::format("Failed to find cbuffer type layout in shader disassembly for cbuffer at location {}", bufData.constantContainer[cbufferNum].loc);
					TC_LOG_ERROR(errorMsg.c_str());
					break;
				}
				find2 += 7;

				uint size = 0;

				line = line.substr(find2);

				{
					uint stringIndex = 0;

					std::stack<uint> stack;
					std::stack<uint> stack2;
					std::stack<uint> stack3;

					while (true)
					{
						char c = line[stringIndex];

						if (c == ' ')
						{
							++stringIndex;
							continue;
						}

						uint num = 0;
						if (c == '}') break;
						else if (c == 'f')
						{
							num = 1;
							stringIndex += 4;
						}
						else if (c == 'i')
						{
							num = 1;
							stringIndex += 2;
						}
						while (c >= '0' && c <= '9')
						{
							uint i = static_cast<uint>(c - '0');
							num = num * 10 + i;
							++stringIndex;
							c = line[stringIndex];
						}
						if(num != 0) stack.push(num);

						if (c == ']' || c == '>')
						{
							uint cumulate = stack.top();
							stack.pop();

							uint bracket = stack3.top();
							stack3.pop();

							while (stack.size() > bracket)
							{
								uint n = stack.top();
								stack.pop();

								uint op = stack2.top();
								stack2.pop();

								if (op == 0)
								{
									cumulate *= n;
								}
								else
								{
									cumulate += n;
								}
							}

							stack.push(cumulate);
						}
						else if (c == '[' || c == '<')
						{
							stack3.push((uint)stack.size());
						}
						else if (c == ',')
						{
							stack2.push(1);
						}
						else if (c == 'x')
						{
							stack2.push(0);
						}

						++stringIndex;
					}

					uint cumulate = stack.top();
					stack.pop();

					while (!stack.empty())
					{
						uint n = stack.top();
						stack.pop();

						uint op = stack2.top();
						stack2.pop();

						if (op == 0)
						{
							cumulate *= n;
						}
						else
						{
							cumulate += n;
						}
					}

					size = cumulate;
				}

				bufData.constantContainer[cbufferNum].data = size;

				++cbufferNum;
			}
		}
		TC_ASSERT(bufData.constantContainer.size() == cbufferNum);
	}

	//set input signature
	if (type == shaders::SHADER_VS)
	{
		uint inputContainerSize = (uint)bufData.inputContainer.size();
		for (uint i = 0; i < inputContainerSize; ++i)
		{
			DXGI_FORMAT format = (DXGI_FORMAT)bufData.inputContainer[i].data;

			if (bufData.inputContainer[i].name[0] == 'V')
			{
				inputs.push_back({ bufData.inputContainer[i].name.c_str(), 0, format, bufData.inputContainer[i].loc, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0});
			}
			else
			{
				uint allignOffset = 0;
				if (auto pos = bufData.inputContainer[i].name.find("_"); pos != std::string::npos)
				{
					std::string inputName = bufData.inputContainer[i].name.substr(0, pos);

					for (uint j = 0; j < i; ++j)
					{
						if (bufData.inputContainer[j].name.find(inputName) != std::string::npos)
						{
							bufData.inputContainer[i].loc = bufData.inputContainer[j].loc;

							if (format == DXGI_FORMAT_R32G32B32_FLOAT)
							{
								allignOffset += 12;
							}
							else if (format == DXGI_FORMAT_R32G32B32A32_FLOAT)
							{
								allignOffset += 16;
							}
							else if (format == DXGI_FORMAT_R32G32_FLOAT)
							{
								allignOffset += 8;
							}
							else if (format == DXGI_FORMAT_R32_FLOAT)
							{
								allignOffset += 4;
							}
						}
					}
				}
				inputs.push_back({ bufData.inputContainer[i].name.c_str(), 0, format, bufData.inputContainer[i].loc, allignOffset, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1});
			}
		}
	}

#if ENGINE_USE_MS
	if (type == shaders::SHADER_MS || type == shaders::SHADER_AS)
	{
		std::string srvLocs;
		for (const shaders::hlslBuf& texture : bufData.textureContainer)
		{
			srvLocs += std::format(" t{}", texture.loc);
		}
		std::string cbvLocs;
		for (const shaders::hlslBuf& constant : bufData.constantContainer)
		{
			cbvLocs += std::format(" b{}({})", constant.loc, constant.data);
		}
		std::string uavLocs;
		for (const shaders::hlslBuf& output : bufData.outputContainer)
		{
			uavLocs += std::format(" u{}", output.loc);
		}
		TC_LOG_INFO(std::format("[MeshShader] reflect {}: srv=[{} ] cbv=[{} ] uav=[{} ]", name, srvLocs, cbvLocs, uavLocs).c_str());
	}
#endif // ENGINE_USE_MS

	return true;
}

D3D12_SHADER_BYTECODE shader::getByteCode() const
{
	return CD3DX12_SHADER_BYTECODE(shaderSource->GetBufferPointer(), shaderSource->GetBufferSize());
}

shaders::SHADER_TYPE shader::getType() const
{
	return type;
}

std::string shader::getName() const
{
	return name;
}
