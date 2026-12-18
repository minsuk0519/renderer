#include <mesh_recon.hpp>
#include <system/logger.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <system_error>
#include <utility>

#include <glaze/glaze.hpp>

namespace meshrecon
{
	namespace
	{
		struct PlyProperty
		{
			bool isList = false;
			std::string name;
		};

		struct PlyElement
		{
			std::string name;
			uint32_t count = 0;
			std::vector<PlyProperty> properties;
		};

		struct PlyHeader
		{
			std::vector<PlyElement> elements;
			size_t vertexElement = 0;
			size_t faceElement = 0;
		};

		constexpr size_t QUAD_VERTEX_COUNT = 4;
		constexpr size_t TRIANGLE_VERTEX_COUNT = 3;
		constexpr size_t MIN_BODY_LINE_BYTES = 2;

		bool isBlank(const char c)
		{
			return c == ' ' || c == '\t';
		}

		bool nextLine(std::string_view& text, std::string_view& line)
		{
			if (text.empty())
			{
				return false;
			}
			const size_t newline = text.find('\n');
			if (newline == std::string_view::npos)
			{
				line = text;
				text = std::string_view();
			}
			else
			{
				line = text.substr(0, newline);
				text.remove_prefix(newline + 1);
			}
			while (!line.empty() && line.back() == '\r')
			{
				line.remove_suffix(1);
			}
			return true;
		}

		void skipBlanks(std::string_view& text)
		{
			size_t blanks = 0;
			while (blanks < text.size() && isBlank(text[blanks]))
			{
				++blanks;
			}
			text.remove_prefix(blanks);
		}

		std::vector<std::string_view> splitTokens(const std::string_view line)
		{
			std::vector<std::string_view> tokens;
			size_t pos = 0;
			while (pos < line.size())
			{
				while (pos < line.size() && isBlank(line[pos]))
				{
					++pos;
				}
				if (pos >= line.size())
				{
					break;
				}
				const size_t start = pos;
				while (pos < line.size() && !isBlank(line[pos]))
				{
					++pos;
				}
				tokens.push_back(line.substr(start, pos - start));
			}
			return tokens;
		}

		template <typename T>
		std::from_chars_result fromCharsView(const std::string_view text, T& value)
		{
			const char* const first = text.data();
			return std::from_chars(first, first + text.size(), value);
		}

		bool parseUnsigned(const std::string_view token, uint32_t& value)
		{
			if (token.empty())
			{
				return false;
			}
			uint32_t parsed = 0;
			const auto [ptr, ec] = fromCharsView(token, parsed);
			if (ec != std::errc{} || ptr != token.data() + token.size())
			{
				return false;
			}
			value = parsed;
			return true;
		}

		bool parseFormatLine(const std::vector<std::string_view>& tokens, std::string& error)
		{
			if (tokens.size() != 3)
			{
				error = "malformed format line";
				return false;
			}
			if (tokens[1] == "ascii" && tokens[2] == "1.0")
			{
				return true;
			}
			if (tokens[1].starts_with("binary"))
			{
				error = "binary PLY is not supported";
				return false;
			}
			error = std::format("unsupported PLY format '{} {}'", tokens[1], tokens[2]);
			return false;
		}

		bool parseElementLine(const std::vector<std::string_view>& tokens, PlyHeader& header, std::string& error)
		{
			if (tokens.size() != 3)
			{
				error = "malformed element line";
				return false;
			}
			PlyElement element;
			element.name = std::string(tokens[1]);
			if (!parseUnsigned(tokens[2], element.count))
			{
				error = std::format("element '{}' has an invalid count '{}'", tokens[1], tokens[2]);
				return false;
			}
			if (element.count > MAX_PLY_ELEMENT_COUNT)
			{
				error = std::format("element '{}' count {} exceeds the limit {}", tokens[1], element.count, MAX_PLY_ELEMENT_COUNT);
				return false;
			}
			header.elements.push_back(std::move(element));
			return true;
		}

		bool parsePropertyLine(const std::vector<std::string_view>& tokens, PlyHeader& header, std::string& error)
		{
			if (header.elements.empty())
			{
				error = "property before any element";
				return false;
			}
			PlyProperty property;
			if (tokens.size() >= 2 && tokens[1] == "list")
			{
				if (tokens.size() != 5)
				{
					error = "malformed list property line";
					return false;
				}
				property.isList = true;
				property.name = std::string(tokens[4]);
			}
			else
			{
				if (tokens.size() != 3)
				{
					error = "malformed property line";
					return false;
				}
				property.name = std::string(tokens[2]);
			}
			header.elements.back().properties.push_back(std::move(property));
			return true;
		}

		bool hasLeadingScalarXyz(const PlyElement& element)
		{
			constexpr std::array<std::string_view, 3> AXES = { "x", "y", "z" };
			if (element.properties.size() < AXES.size())
			{
				return false;
			}
			for (size_t axis = 0; axis < AXES.size(); ++axis)
			{
				if (element.properties[axis].isList || element.properties[axis].name != AXES[axis])
				{
					return false;
				}
			}
			return true;
		}

		bool locateElements(PlyHeader& header, std::string& error)
		{
			std::optional<size_t> vertexElement;
			std::optional<size_t> faceElement;
			for (size_t i = 0; i < header.elements.size(); ++i)
			{
				const std::string& name = header.elements[i].name;
				std::optional<size_t>* slot = nullptr;
				if (name == "vertex")
				{
					slot = &vertexElement;
				}
				else if (name == "face")
				{
					slot = &faceElement;
				}
				if (slot == nullptr)
				{
					continue;
				}
				if (slot->has_value())
				{
					error = std::format("duplicate '{}' element", name);
					return false;
				}
				*slot = i;
			}

			if (!vertexElement.has_value())
			{
				error = "missing vertex element";
				return false;
			}
			if (!faceElement.has_value())
			{
				error = "missing face element";
				return false;
			}
			if (*faceElement < *vertexElement)
			{
				error = "face element must come after the vertex element";
				return false;
			}
			if (!hasLeadingScalarXyz(header.elements[*vertexElement]))
			{
				error = "vertex element must start with scalar properties x, y, z";
				return false;
			}
			const PlyElement& face = header.elements[*faceElement];
			if (face.properties.empty() || !face.properties.front().isList)
			{
				error = "face element must start with a list property";
				return false;
			}
			header.vertexElement = *vertexElement;
			header.faceElement = *faceElement;
			return true;
		}

		bool parseHeader(std::string_view& text, PlyHeader& header, std::string& error)
		{
			std::string_view line;
			if (!nextLine(text, line))
			{
				error = "empty input";
				return false;
			}
			const std::vector<std::string_view> magic = splitTokens(line);
			if (magic.size() != 1 || magic[0] != "ply")
			{
				error = "missing 'ply' magic";
				return false;
			}

			bool formatSeen = false;
			bool headerEnded = false;
			while (nextLine(text, line))
			{
				const std::vector<std::string_view> tokens = splitTokens(line);
				if (tokens.empty())
				{
					continue;
				}
				const std::string_view keyword = tokens[0];
				if (keyword == "end_header")
				{
					headerEnded = true;
					break;
				}
				if (keyword == "comment" || keyword == "obj_info")
				{
					continue;
				}

				bool lineOk = false;
				if (keyword == "format")
				{
					lineOk = parseFormatLine(tokens, error);
					formatSeen = formatSeen || lineOk;
				}
				else if (keyword == "element")
				{
					lineOk = parseElementLine(tokens, header, error);
				}
				else if (keyword == "property")
				{
					lineOk = parsePropertyLine(tokens, header, error);
				}
				else
				{
					error = std::format("unknown header keyword '{}'", keyword);
				}
				if (!lineOk)
				{
					return false;
				}
			}

			if (!headerEnded)
			{
				error = "missing end_header";
				return false;
			}
			if (!formatSeen)
			{
				error = "missing format line";
				return false;
			}
			return locateElements(header, error);
		}

		bool parseVertexLine(std::string_view line, const uint32_t index, Vec3d& out, std::string& error)
		{
			std::array<double, 3> values = {};
			for (double& value : values)
			{
				skipBlanks(line);
				const auto [ptr, ec] = fromCharsView(line, value);
				if (ec == std::errc::result_out_of_range)
				{
					error = std::format("coordinate out of range on vertex {}", index);
					return false;
				}
				if (ec != std::errc{})
				{
					error = std::format("vertex {} has fewer than 3 numbers", index);
					return false;
				}
				if (!std::isfinite(value))
				{
					error = std::format("non-finite coordinate on vertex {}", index);
					return false;
				}
				line.remove_prefix(static_cast<size_t>(ptr - line.data()));
			}
			out = Vec3d{ values[0], values[1], values[2] };
			return true;
		}

		double squaredDistance(const Vec3d& a, const Vec3d& b)
		{
			const double dx = a.x - b.x;
			const double dy = a.y - b.y;
			const double dz = a.z - b.z;
			return dx * dx + dy * dy + dz * dz;
		}

		void pushQuadAsTriangles(const std::array<uint32_t, QUAD_VERTEX_COUNT>& quad, const std::vector<Vec3d>& positions, std::vector<Triangle>& triangles)
		{
			const double d02 = squaredDistance(positions[quad[0]], positions[quad[2]]);
			const double d13 = squaredDistance(positions[quad[1]], positions[quad[3]]);
			const bool d02IsLess = d02 < d13;
			triangles.push_back(Triangle{ quad[0], quad[1], d02IsLess ? quad[2] : quad[3] });
			triangles.push_back(Triangle{ d02IsLess ? quad[0] : quad[1], quad[2], quad[3] });
		}

		bool parseFaceLine(std::string_view line, const uint32_t faceIndex, const std::vector<Vec3d>& positions, std::vector<Triangle>& triangles, std::string& error)
		{
			skipBlanks(line);
			uint32_t vertexCount = 0;
			{
				const auto [ptr, ec] = fromCharsView(line, vertexCount);
				if (ec != std::errc{})
				{
					error = std::format("face {} has no vertex count", faceIndex);
					return false;
				}
				line.remove_prefix(static_cast<size_t>(ptr - line.data()));
			}
			if (vertexCount != TRIANGLE_VERTEX_COUNT && vertexCount != QUAD_VERTEX_COUNT)
			{
				error = std::format("face {} has {} vertices; only triangles and quads are supported", faceIndex, vertexCount);
				return false;
			}

			std::array<uint32_t, QUAD_VERTEX_COUNT> indices = {};
			for (uint32_t i = 0; i < vertexCount; ++i)
			{
				skipBlanks(line);
				const auto [ptr, ec] = fromCharsView(line, indices[i]);
				if (ec == std::errc::result_out_of_range)
				{
					error = std::format("face {} index {} is out of range", faceIndex, i);
					return false;
				}
				if (ec != std::errc{})
				{
					error = std::format("face {} has fewer than {} indices", faceIndex, vertexCount);
					return false;
				}
				if (indices[i] >= positions.size())
				{
					error = std::format("face {} index {} is out of range (vertex count {})", faceIndex, indices[i], positions.size());
					return false;
				}
				line.remove_prefix(static_cast<size_t>(ptr - line.data()));
			}

			if (vertexCount == TRIANGLE_VERTEX_COUNT)
			{
				triangles.push_back(Triangle{ indices[0], indices[1], indices[2] });
			}
			else
			{
				pushQuadAsTriangles(indices, positions, triangles);
			}
			return true;
		}

		bool readBody(std::string_view& text, const PlyHeader& header, PlyMesh& mesh, std::string& error)
		{
			for (size_t e = 0; e < header.elements.size(); ++e)
			{
				const PlyElement& element = header.elements[e];
				const bool isVertex = e == header.vertexElement;
				const bool isFace = e == header.faceElement;
				if (isVertex)
				{
					mesh.positions.reserve((std::min)(static_cast<size_t>(element.count), text.size() / MIN_BODY_LINE_BYTES));
				}
				else if (isFace)
				{
					mesh.triangles.reserve((std::min)(static_cast<size_t>(element.count), text.size() / MIN_BODY_LINE_BYTES));
				}

				for (uint32_t k = 0; k < element.count; ++k)
				{
					std::string_view line;
					if (!nextLine(text, line))
					{
						error = std::format("expected {} {} lines, found {}", element.count, element.name, k);
						return false;
					}
					if (isVertex)
					{
						Vec3d position;
						if (!parseVertexLine(line, k, position, error))
						{
							return false;
						}
						mesh.positions.push_back(position);
					}
					else if (isFace)
					{
						if (!parseFaceLine(line, k, mesh.positions, mesh.triangles, error))
						{
							return false;
						}
					}
				}
			}
			return true;
		}

		bool isFiniteVec(const Vec3d& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}

		bool unitDirection(const Vec3d& target, const Vec3d& origin, Vec3d& out)
		{
			const double dx = target.x - origin.x;
			const double dy = target.y - origin.y;
			const double dz = target.z - origin.z;
			const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
			if (!std::isfinite(length) || length <= 0.0)
			{
				return false;
			}
			out = Vec3d{ dx / length, dy / length, dz / length };
			return true;
		}

		Vec3d crossProduct(const Vec3d& a, const Vec3d& b)
		{
			return Vec3d{ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
		}

		void applyAuthoredNormals(const std::vector<Vec3d>& authored, std::vector<Vec3d>& normals)
		{
			constexpr double MIN_AUTHORED_NORMAL_LENGTH = 1e-12;
			if (authored.empty() || authored.size() != normals.size())
			{
				return;
			}
			for (size_t i = 0; i < authored.size(); ++i)
			{
				const Vec3d& n = authored[i];
				const double length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
				if (!std::isfinite(length) || length <= MIN_AUTHORED_NORMAL_LENGTH)
				{
					continue;
				}
				normals[i] = Vec3d{ n.x / length, n.y / length, n.z / length };
			}
		}

		using Mat4 = std::array<double, 16>;
		using Mat3 = std::array<double, 9>;

		constexpr uint32_t GLB_MAGIC = 0x46546C67u;
		constexpr uint32_t GLB_VERSION = 2u;
		constexpr uint32_t GLB_CHUNK_JSON = 0x4E4F534Au;
		constexpr uint32_t GLB_CHUNK_BIN = 0x004E4942u;
		constexpr size_t GLB_HEADER_BYTES = 12;
		constexpr size_t GLB_CHUNK_HEADER_BYTES = 8;
		constexpr uint32_t GLTF_MODE_TRIANGLES = 4;
		constexpr uint32_t GLTF_COMPONENT_UNSIGNED_BYTE = 5121;
		constexpr uint32_t GLTF_COMPONENT_UNSIGNED_SHORT = 5123;
		constexpr uint32_t GLTF_COMPONENT_UNSIGNED_INT = 5125;
		constexpr uint32_t GLTF_COMPONENT_FLOAT = 5126;
		constexpr size_t MAX_NODE_DEPTH = 64;
		constexpr size_t NODE_SINGLE_BUFFER_INDEX = 0;
		constexpr double MIN_QUATERNION_LENGTH = 1e-12;
	}

	namespace gltf_dto
	{
		struct GltfTextureRef
		{
			uint32_t index = 0;
			uint32_t texCoord = 0;
		};

		struct GltfPbr
		{
			std::optional<GltfTextureRef> baseColorTexture;
			std::optional<GltfTextureRef> metallicRoughnessTexture;
		};

		struct GltfMaterial
		{
			std::optional<GltfPbr> pbrMetallicRoughness;
			std::optional<GltfTextureRef> normalTexture;
			std::optional<GltfTextureRef> occlusionTexture;
			std::optional<GltfTextureRef> emissiveTexture;
		};

		struct GltfPrimitive
		{
			std::map<std::string, uint32_t> attributes;
			std::optional<uint32_t> indices;
			std::optional<uint32_t> material;
			uint32_t mode = GLTF_MODE_TRIANGLES;
		};

		struct GltfMesh
		{
			std::vector<GltfPrimitive> primitives;
		};

		struct GltfNode
		{
			std::optional<uint32_t> mesh;
			std::vector<uint32_t> children;
			std::optional<std::array<double, 16>> matrix;
			std::optional<std::array<double, 3>> translation;
			std::optional<std::array<double, 3>> scale;
			std::optional<std::array<double, 4>> rotation;
		};

		struct GltfScene
		{
			std::vector<uint32_t> nodes;
		};

		struct GltfSparse
		{
			uint32_t count = 0;
		};

		struct GltfAccessor
		{
			std::optional<uint32_t> bufferView;
			uint64_t byteOffset = 0;
			uint32_t componentType = 0;
			bool normalized = false;
			uint32_t count = 0;
			std::string type;
			std::optional<GltfSparse> sparse;
		};

		struct GltfBufferView
		{
			uint32_t buffer = 0;
			uint64_t byteOffset = 0;
			uint64_t byteLength = 0;
			std::optional<uint32_t> byteStride;
		};

		struct GltfBuffer
		{
			uint64_t byteLength = 0;
			std::optional<std::string> uri;
		};

		struct GltfDocument
		{
			std::optional<uint32_t> scene;
			std::vector<GltfScene> scenes;
			std::vector<GltfNode> nodes;
			std::vector<GltfMesh> meshes;
			std::vector<GltfAccessor> accessors;
			std::vector<GltfBufferView> bufferViews;
			std::vector<GltfBuffer> buffers;
			std::vector<GltfMaterial> materials;
			std::vector<std::string> extensionsRequired;
		};
	} // namespace gltf_dto

	namespace
	{
		using gltf_dto::GltfAccessor;
		using gltf_dto::GltfBuffer;
		using gltf_dto::GltfBufferView;
		using gltf_dto::GltfDocument;
		using gltf_dto::GltfMaterial;
		using gltf_dto::GltfMesh;
		using gltf_dto::GltfNode;
		using gltf_dto::GltfPbr;
		using gltf_dto::GltfPrimitive;
		using gltf_dto::GltfScene;
		using gltf_dto::GltfSparse;
		using gltf_dto::GltfTextureRef;

		enum class AccessorKind
		{
			Float,
			Texcoord,
			Index
		};

		struct NodeTransform
		{
			Mat4 world = {};
			Mat3 cofactor = {};
			double determinantSign = 1.0;
		};

		struct PendingNode
		{
			uint32_t index = 0;
			Mat4 parentWorld = {};
			size_t depth = 0;
		};

		struct GlbAccumulator
		{
			PlyMesh mesh;
			bool allHaveNormals = true;
		};

		uint32_t readLittleEndianU32(const std::string_view bytes, const size_t offset)
		{
			TC_ASSERT(offset + sizeof(uint32_t) <= bytes.size());
			uint32_t value = 0;
			std::memcpy(&value, bytes.data() + offset, sizeof(value));
			return value;
		}

		bool rangeFits(const uint64_t offset, const uint64_t length, const uint64_t total)
		{
			return offset <= total && length <= total - offset;
		}

		bool splitGlbChunks(const std::string_view bytes, std::string_view& json, std::string_view& bin, std::string& error)
		{
			if (bytes.size() < GLB_HEADER_BYTES)
			{
				error = "glb is shorter than its 12-byte header";
				return false;
			}
			if (readLittleEndianU32(bytes, 0) != GLB_MAGIC)
			{
				error = "missing 'glTF' magic";
				return false;
			}
			const uint32_t version = readLittleEndianU32(bytes, 4);
			if (version != GLB_VERSION)
			{
				error = std::format("unsupported glb version {}", version);
				return false;
			}
			const uint64_t declaredLength = readLittleEndianU32(bytes, 8);
			if (declaredLength < GLB_HEADER_BYTES || declaredLength > bytes.size())
			{
				error = std::format("glb header length {} is outside the file size {}", declaredLength, bytes.size());
				return false;
			}

			bool jsonSeen = false;
			bool binSeen = false;
			uint64_t offset = GLB_HEADER_BYTES;
			while (offset < declaredLength)
			{
				if (!rangeFits(offset, GLB_CHUNK_HEADER_BYTES, declaredLength))
				{
					error = "truncated glb chunk header";
					return false;
				}
				const uint32_t chunkLength = readLittleEndianU32(bytes, static_cast<size_t>(offset));
				const uint32_t chunkType = readLittleEndianU32(bytes, static_cast<size_t>(offset) + sizeof(uint32_t));
				offset += GLB_CHUNK_HEADER_BYTES;
				if (!rangeFits(offset, chunkLength, declaredLength))
				{
					error = std::format("glb chunk length {} exceeds the file", chunkLength);
					return false;
				}
				const std::string_view payload = bytes.substr(static_cast<size_t>(offset), chunkLength);
				offset += chunkLength;

				if (!jsonSeen)
				{
					if (chunkType != GLB_CHUNK_JSON)
					{
						error = "first glb chunk is not JSON";
						return false;
					}
					json = payload;
					jsonSeen = true;
				}
				else if (chunkType == GLB_CHUNK_BIN && !binSeen)
				{
					bin = payload;
					binSeen = true;
				}
			}
			if (!jsonSeen)
			{
				error = "glb has no JSON chunk";
				return false;
			}
			return true;
		}

		bool parseGltfJson(const std::string_view json, GltfDocument& doc, std::string& error)
		{
			const std::string jsonText(json);
			const glz::error_ctx parseResult = glz::read<glz::opts{ .error_on_unknown_keys = false }>(doc, jsonText);
			if (parseResult.ec != glz::error_code::none)
			{
				error = "invalid glTF JSON: " + glz::format_error(parseResult, jsonText);
				return false;
			}
			if (!doc.extensionsRequired.empty())
			{
				error = std::format("required glTF extension '{}' is not supported", doc.extensionsRequired.front());
				return false;
			}
			return true;
		}

		size_t componentCountOf(const std::string_view type)
		{
			if (type == "SCALAR")
			{
				return 1;
			}
			if (type == "VEC2")
			{
				return 2;
			}
			if (type == "VEC3")
			{
				return 3;
			}
			return 0;
		}

		size_t componentSizeOf(const uint32_t componentType)
		{
			switch (componentType)
			{
			case GLTF_COMPONENT_UNSIGNED_BYTE:
				return 1;
			case GLTF_COMPONENT_UNSIGNED_SHORT:
				return 2;
			case GLTF_COMPONENT_UNSIGNED_INT:
			case GLTF_COMPONENT_FLOAT:
				return 4;
			default:
				return 0;
			}
		}

		bool componentTypeAllowed(const GltfAccessor& accessor, const AccessorKind kind)
		{
			switch (kind)
			{
			case AccessorKind::Float:
				return accessor.componentType == GLTF_COMPONENT_FLOAT;
			case AccessorKind::Texcoord:
				return accessor.componentType == GLTF_COMPONENT_FLOAT
					|| (accessor.normalized && (accessor.componentType == GLTF_COMPONENT_UNSIGNED_BYTE || accessor.componentType == GLTF_COMPONENT_UNSIGNED_SHORT));
			case AccessorKind::Index:
				return !accessor.normalized && (accessor.componentType == GLTF_COMPONENT_UNSIGNED_BYTE || accessor.componentType == GLTF_COMPONENT_UNSIGNED_SHORT || accessor.componentType == GLTF_COMPONENT_UNSIGNED_INT);
			}
			return false;
		}

		bool decodeComponent(const std::string_view bytes, const uint64_t offset, const GltfAccessor& accessor, double& value, std::string& error)
		{
			const char* const source = bytes.data() + offset;
			switch (accessor.componentType)
			{
			case GLTF_COMPONENT_FLOAT:
			{
				float decoded = 0.0f;
				std::memcpy(&decoded, source, sizeof(decoded));
				if (!std::isfinite(decoded))
				{
					error = "accessor contains a non-finite float";
					return false;
				}
				value = static_cast<double>(decoded);
				return true;
			}
			case GLTF_COMPONENT_UNSIGNED_BYTE:
			{
				uint8_t decoded = 0;
				std::memcpy(&decoded, source, sizeof(decoded));
				value = accessor.normalized ? static_cast<double>(decoded) / static_cast<double>(UINT8_MAX) : static_cast<double>(decoded);
				return true;
			}
			case GLTF_COMPONENT_UNSIGNED_SHORT:
			{
				uint16_t decoded = 0;
				std::memcpy(&decoded, source, sizeof(decoded));
				value = accessor.normalized ? static_cast<double>(decoded) / static_cast<double>(UINT16_MAX) : static_cast<double>(decoded);
				return true;
			}
			case GLTF_COMPONENT_UNSIGNED_INT:
			{
				uint32_t decoded = 0;
				std::memcpy(&decoded, source, sizeof(decoded));
				value = static_cast<double>(decoded);
				return true;
			}
			default:
				error = std::format("unsupported accessor component type {}", accessor.componentType);
				return false;
			}
		}

		bool readAccessor(const GltfDocument& doc, const std::string_view bin, const uint32_t index, const std::string_view expectedType, const AccessorKind kind, std::vector<double>& out, std::string& error)
		{
			out.clear();
			if (index >= doc.accessors.size())
			{
				error = std::format("accessor index {} is out of range", index);
				return false;
			}
			const GltfAccessor& accessor = doc.accessors[index];
			if (accessor.sparse.has_value())
			{
				error = std::format("accessor {} uses sparse storage, which is not supported", index);
				return false;
			}
			if (!accessor.bufferView.has_value())
			{
				error = std::format("accessor {} has no bufferView", index);
				return false;
			}
			if (accessor.type != expectedType)
			{
				error = std::format("accessor {} has type '{}', expected '{}'", index, accessor.type, expectedType);
				return false;
			}
			if (accessor.count > MAX_PLY_ELEMENT_COUNT)
			{
				error = std::format("accessor {} count {} exceeds the limit {}", index, accessor.count, MAX_PLY_ELEMENT_COUNT);
				return false;
			}
			if (!componentTypeAllowed(accessor, kind))
			{
				error = std::format("accessor {} component type {} is not supported for this attribute", index, accessor.componentType);
				return false;
			}
			if (*accessor.bufferView >= doc.bufferViews.size())
			{
				error = std::format("accessor {} bufferView {} is out of range", index, *accessor.bufferView);
				return false;
			}
			const GltfBufferView& view = doc.bufferViews[*accessor.bufferView];
			if (view.buffer != NODE_SINGLE_BUFFER_INDEX || doc.buffers.empty() || doc.buffers[NODE_SINGLE_BUFFER_INDEX].uri.has_value())
			{
				error = std::format("bufferView {} does not reference the embedded GLB buffer; external buffers are not supported", *accessor.bufferView);
				return false;
			}
			if (!rangeFits(view.byteOffset, view.byteLength, bin.size()))
			{
				error = std::format("bufferView {} lies outside the BIN chunk", *accessor.bufferView);
				return false;
			}

			const size_t components = componentCountOf(accessor.type);
			const size_t elementSize = componentSizeOf(accessor.componentType) * components;
			if (elementSize == 0)
			{
				error = std::format("accessor {} has an unsupported layout", index);
				return false;
			}
			const uint64_t stride = view.byteStride.has_value() ? *view.byteStride : elementSize;
			if (stride < elementSize)
			{
				error = std::format("accessor {} stride {} is smaller than its element size {}", index, stride, elementSize);
				return false;
			}
			if (accessor.count == 0)
			{
				return true;
			}
			if (accessor.byteOffset > view.byteLength)
			{
				error = std::format("accessor {} byteOffset lies outside its bufferView", index);
				return false;
			}
			const uint64_t lastElementEnd = accessor.byteOffset + stride * (static_cast<uint64_t>(accessor.count) - 1u) + elementSize;
			if (lastElementEnd > view.byteLength)
			{
				error = std::format("accessor {} reads past the end of its bufferView", index);
				return false;
			}

			const size_t componentSize = componentSizeOf(accessor.componentType);
			out.reserve(static_cast<size_t>(accessor.count) * components);
			for (uint32_t element = 0; element < accessor.count; ++element)
			{
				const uint64_t elementOffset = view.byteOffset + accessor.byteOffset + stride * element;
				for (size_t c = 0; c < components; ++c)
				{
					double value = 0.0;
					if (!decodeComponent(bin, elementOffset + c * componentSize, accessor, value, error))
					{
						out.clear();
						return false;
					}
					out.push_back(value);
				}
			}
			TC_ASSERT(out.size() == static_cast<size_t>(accessor.count) * components);
			return true;
		}

		Mat4 identityMatrix()
		{
			Mat4 m = {};
			m[0] = 1.0;
			m[5] = 1.0;
			m[10] = 1.0;
			m[15] = 1.0;
			return m;
		}

		Mat4 multiplyMatrices(const Mat4& a, const Mat4& b)
		{
			Mat4 result = {};
			for (size_t column = 0; column < 4; ++column)
			{
				for (size_t row = 0; row < 4; ++row)
				{
					double sum = 0.0;
					for (size_t k = 0; k < 4; ++k)
					{
						sum += a[k * 4 + row] * b[column * 4 + k];
					}
					result[column * 4 + row] = sum;
				}
			}
			return result;
		}

		bool buildLocalMatrix(const GltfNode& node, Mat4& out, std::string& error)
		{
			Mat4 local = identityMatrix();
			if (node.matrix.has_value())
			{
				local = *node.matrix;
			}
			else
			{
				const std::array<double, 3> translation = node.translation.value_or(std::array<double, 3>{ 0.0, 0.0, 0.0 });
				const std::array<double, 3> scale = node.scale.value_or(std::array<double, 3>{ 1.0, 1.0, 1.0 });
				std::array<double, 4> q = node.rotation.value_or(std::array<double, 4>{ 0.0, 0.0, 0.0, 1.0 });
				const double length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
				if (!std::isfinite(length) || length <= MIN_QUATERNION_LENGTH)
				{
					error = "node rotation quaternion is degenerate";
					return false;
				}
				for (double& component : q)
				{
					component /= length;
				}
				const double x = q[0];
				const double y = q[1];
				const double z = q[2];
				const double w = q[3];

				local[0] = (1.0 - 2.0 * (y * y + z * z)) * scale[0];
				local[1] = (2.0 * (x * y + z * w)) * scale[0];
				local[2] = (2.0 * (x * z - y * w)) * scale[0];
				local[4] = (2.0 * (x * y - z * w)) * scale[1];
				local[5] = (1.0 - 2.0 * (x * x + z * z)) * scale[1];
				local[6] = (2.0 * (y * z + x * w)) * scale[1];
				local[8] = (2.0 * (x * z + y * w)) * scale[2];
				local[9] = (2.0 * (y * z - x * w)) * scale[2];
				local[10] = (1.0 - 2.0 * (x * x + y * y)) * scale[2];
				local[12] = translation[0];
				local[13] = translation[1];
				local[14] = translation[2];
			}
			if (!std::ranges::all_of(local, [](const double value) { return std::isfinite(value); }))
			{
				error = "node transform contains a non-finite value";
				return false;
			}
			out = local;
			return true;
		}

		bool buildNodeTransform(const Mat4& world, NodeTransform& out, std::string& error)
		{
			auto a = [&world](const size_t row, const size_t column) { return world[column * 4 + row]; };
			Mat3 cofactor = {};
			cofactor[0] = a(1, 1) * a(2, 2) - a(1, 2) * a(2, 1);
			cofactor[1] = -(a(1, 0) * a(2, 2) - a(1, 2) * a(2, 0));
			cofactor[2] = a(1, 0) * a(2, 1) - a(1, 1) * a(2, 0);
			cofactor[3] = -(a(0, 1) * a(2, 2) - a(0, 2) * a(2, 1));
			cofactor[4] = a(0, 0) * a(2, 2) - a(0, 2) * a(2, 0);
			cofactor[5] = -(a(0, 0) * a(2, 1) - a(0, 1) * a(2, 0));
			cofactor[6] = a(0, 1) * a(1, 2) - a(0, 2) * a(1, 1);
			cofactor[7] = -(a(0, 0) * a(1, 2) - a(0, 2) * a(1, 0));
			cofactor[8] = a(0, 0) * a(1, 1) - a(0, 1) * a(1, 0);
			const double determinant = a(0, 0) * cofactor[0] + a(0, 1) * cofactor[1] + a(0, 2) * cofactor[2];
			if (!std::isfinite(determinant) || !std::ranges::all_of(world, [](const double value) { return std::isfinite(value); }))
			{
				error = "accumulated node transform is not finite";
				return false;
			}
			out.world = world;
			out.cofactor = cofactor;
			out.determinantSign = determinant < 0.0 ? -1.0 : 1.0;
			return true;
		}

		Vec3d transformPoint(const Mat4& m, const Vec3d& p)
		{
			return Vec3d{ m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13], m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14] };
		}

		Vec3d transformNormal(const NodeTransform& transform, const Vec3d& n)
		{
			const Mat3& c = transform.cofactor;
			const double s = transform.determinantSign;
			return Vec3d{ s * (c[0] * n.x + c[1] * n.y + c[2] * n.z), s * (c[3] * n.x + c[4] * n.y + c[5] * n.z), s * (c[6] * n.x + c[7] * n.y + c[8] * n.z) };
		}

		uint32_t textureSetOf(const std::optional<GltfTextureRef>& texture, const uint32_t fallback)
		{
			return texture.has_value() ? texture->texCoord : fallback;
		}

		uint32_t uvSetForMaterial(const GltfMaterial& material)
		{
			if (material.pbrMetallicRoughness.has_value() && material.pbrMetallicRoughness->baseColorTexture.has_value())
			{
				return material.pbrMetallicRoughness->baseColorTexture->texCoord;
			}
			if (material.pbrMetallicRoughness.has_value() && material.pbrMetallicRoughness->metallicRoughnessTexture.has_value())
			{
				return material.pbrMetallicRoughness->metallicRoughnessTexture->texCoord;
			}
			if (material.normalTexture.has_value())
			{
				return textureSetOf(material.normalTexture, 0);
			}
			if (material.occlusionTexture.has_value())
			{
				return textureSetOf(material.occlusionTexture, 0);
			}
			return textureSetOf(material.emissiveTexture, 0);
		}

		const uint32_t* findAttribute(const GltfPrimitive& primitive, const std::string& name)
		{
			const auto it = primitive.attributes.find(name);
			return it == primitive.attributes.end() ? nullptr : &it->second;
		}

		bool readTexcoords(const GltfDocument& doc, const std::string_view bin, const GltfPrimitive& primitive, const size_t vertexCount, std::vector<double>& out, std::string& error)
		{
			uint32_t set = 0;
			if (primitive.material.has_value())
			{
				if (*primitive.material >= doc.materials.size())
				{
					error = std::format("primitive material index {} is out of range", *primitive.material);
					return false;
				}
				set = uvSetForMaterial(doc.materials[*primitive.material]);
			}

			const uint32_t* accessorIndex = findAttribute(primitive, "TEXCOORD_" + std::to_string(set));
			if (accessorIndex == nullptr)
			{
				accessorIndex = findAttribute(primitive, "TEXCOORD_0");
			}
			if (accessorIndex == nullptr)
			{
				out.assign(vertexCount * 2, 0.0);
				return true;
			}
			if (!readAccessor(doc, bin, *accessorIndex, "VEC2", AccessorKind::Texcoord, out, error))
			{
				return false;
			}
			if (out.size() != vertexCount * 2)
			{
				error = "TEXCOORD accessor count differs from POSITION count";
				return false;
			}
			return true;
		}

		bool appendPrimitive(const GltfDocument& doc, const std::string_view bin, const GltfPrimitive& primitive, const NodeTransform& transform, GlbAccumulator& accumulator, std::string& error)
		{
			if (primitive.mode != GLTF_MODE_TRIANGLES)
			{
				error = std::format("primitive mode {} is not supported; only triangle lists are", primitive.mode);
				return false;
			}
			const uint32_t* positionAccessor = findAttribute(primitive, "POSITION");
			if (positionAccessor == nullptr)
			{
				error = "primitive has no POSITION attribute";
				return false;
			}

			std::vector<double> positionValues;
			if (!readAccessor(doc, bin, *positionAccessor, "VEC3", AccessorKind::Float, positionValues, error))
			{
				return false;
			}
			const size_t vertexCount = positionValues.size() / 3;

			std::vector<double> normalValues;
			const uint32_t* normalAccessor = findAttribute(primitive, "NORMAL");
			const bool hasNormals = normalAccessor != nullptr;
			if (hasNormals)
			{
				if (!readAccessor(doc, bin, *normalAccessor, "VEC3", AccessorKind::Float, normalValues, error))
				{
					return false;
				}
				if (normalValues.size() != positionValues.size())
				{
					error = "NORMAL accessor count differs from POSITION count";
					return false;
				}
			}

			std::vector<double> uvValues;
			if (!readTexcoords(doc, bin, primitive, vertexCount, uvValues, error))
			{
				return false;
			}

			std::vector<double> indexValues;
			size_t indexCount = vertexCount;
			if (primitive.indices.has_value())
			{
				if (!readAccessor(doc, bin, *primitive.indices, "SCALAR", AccessorKind::Index, indexValues, error))
				{
					return false;
				}
				indexCount = indexValues.size();
			}
			if (indexCount == 0)
			{
				return true;
			}
			if (indexCount % TRIANGLE_VERTEX_COUNT != 0)
			{
				error = std::format("primitive index count {} is not a multiple of 3", indexCount);
				return false;
			}

			PlyMesh& mesh = accumulator.mesh;
			const size_t baseVertex = mesh.positions.size();
			if (baseVertex + vertexCount > MAX_PLY_ELEMENT_COUNT || mesh.triangles.size() + indexCount / TRIANGLE_VERTEX_COUNT > MAX_PLY_ELEMENT_COUNT)
			{
				error = std::format("glb exceeds the element limit {}", MAX_PLY_ELEMENT_COUNT);
				return false;
			}

			std::vector<Triangle> triangles;
			triangles.reserve(indexCount / TRIANGLE_VERTEX_COUNT);
			for (size_t t = 0; t < indexCount / TRIANGLE_VERTEX_COUNT; ++t)
			{
				std::array<uint32_t, TRIANGLE_VERTEX_COUNT> corner = {};
				for (size_t k = 0; k < TRIANGLE_VERTEX_COUNT; ++k)
				{
					const size_t slot = t * TRIANGLE_VERTEX_COUNT + k;
					const double raw = primitive.indices.has_value() ? indexValues[slot] : static_cast<double>(slot);
					if (!(raw >= 0.0) || raw >= static_cast<double>(vertexCount))
					{
						error = std::format("primitive index {} is out of range (vertex count {})", raw, vertexCount);
						return false;
					}
					corner[k] = static_cast<uint32_t>(raw) + static_cast<uint32_t>(baseVertex);
				}
				if (transform.determinantSign < 0.0)
				{
					std::swap(corner[1], corner[2]);
				}
				triangles.push_back(Triangle{ corner[0], corner[1], corner[2] });
			}

			for (size_t v = 0; v < vertexCount; ++v)
			{
				mesh.positions.push_back(transformPoint(transform.world, Vec3d{ positionValues[v * 3], positionValues[v * 3 + 1], positionValues[v * 3 + 2] }));
				mesh.texcoords.push_back(Vec2d{ uvValues[v * 2], uvValues[v * 2 + 1] });
			}
			if (hasNormals && accumulator.allHaveNormals)
			{
				for (size_t v = 0; v < vertexCount; ++v)
				{
					mesh.normals.push_back(transformNormal(transform, Vec3d{ normalValues[v * 3], normalValues[v * 3 + 1], normalValues[v * 3 + 2] }));
				}
			}
			else
			{
				accumulator.allHaveNormals = false;
			}
			mesh.triangles.insert(mesh.triangles.end(), triangles.begin(), triangles.end());

			TC_ASSERT(mesh.texcoords.size() == mesh.positions.size());
			return true;
		}

		bool collectSceneRoots(const GltfDocument& doc, std::vector<uint32_t>& roots, std::string& error)
		{
			roots.clear();
			if (!doc.scenes.empty())
			{
				const uint32_t sceneIndex = doc.scene.value_or(0u);
				if (sceneIndex >= doc.scenes.size())
				{
					error = std::format("scene index {} is out of range", sceneIndex);
					return false;
				}
				roots = doc.scenes[sceneIndex].nodes;
				return true;
			}

			std::vector<uint8_t> isChild(doc.nodes.size(), 0);
			for (const GltfNode& node : doc.nodes)
			{
				for (const uint32_t child : node.children)
				{
					if (child >= doc.nodes.size())
					{
						error = std::format("child node index {} is out of range", child);
						return false;
					}
					isChild[child] = 1;
				}
			}
			for (uint32_t i = 0; i < doc.nodes.size(); ++i)
			{
				if (isChild[i] == 0)
				{
					roots.push_back(i);
				}
			}
			return true;
		}

		bool collectPrimitives(const GltfDocument& doc, const std::string_view bin, GlbAccumulator& accumulator, std::string& error)
		{
			std::vector<uint32_t> roots;
			if (!collectSceneRoots(doc, roots, error))
			{
				return false;
			}

			std::vector<PendingNode> stack;
			for (auto it = roots.rbegin(); it != roots.rend(); ++it)
			{
				stack.push_back(PendingNode{ *it, identityMatrix(), 0 });
			}

			std::vector<uint8_t> visited(doc.nodes.size(), 0);
			while (!stack.empty())
			{
				const PendingNode pending = stack.back();
				stack.pop_back();
				if (pending.index >= doc.nodes.size())
				{
					error = std::format("node index {} is out of range", pending.index);
					return false;
				}
				if (pending.depth > MAX_NODE_DEPTH)
				{
					error = std::format("node hierarchy is deeper than {}", MAX_NODE_DEPTH);
					return false;
				}
				if (visited[pending.index] != 0)
				{
					error = std::format("node {} is reachable more than once", pending.index);
					return false;
				}
				visited[pending.index] = 1;

				const GltfNode& node = doc.nodes[pending.index];
				Mat4 local = {};
				if (!buildLocalMatrix(node, local, error))
				{
					return false;
				}
				const Mat4 world = multiplyMatrices(pending.parentWorld, local);

				if (node.mesh.has_value())
				{
					if (*node.mesh >= doc.meshes.size())
					{
						error = std::format("node {} mesh index {} is out of range", pending.index, *node.mesh);
						return false;
					}
					NodeTransform transform;
					if (!buildNodeTransform(world, transform, error))
					{
						return false;
					}
					for (const GltfPrimitive& primitive : doc.meshes[*node.mesh].primitives)
					{
						if (!appendPrimitive(doc, bin, primitive, transform, accumulator, error))
						{
							return false;
						}
					}
				}

				for (auto it = node.children.rbegin(); it != node.children.rend(); ++it)
				{
					stack.push_back(PendingNode{ *it, world, pending.depth + 1 });
				}
			}
			return true;
		}
	}

	bool parsePly(const std::string_view text, PlyMesh& out, std::string& error)
	{
		out = PlyMesh{};
		error.clear();

		std::string_view body = text;
		PlyHeader header;
		if (!parseHeader(body, header, error))
		{
			return false;
		}

		PlyMesh result;
		if (!readBody(body, header, result, error))
		{
			return false;
		}
		out = std::move(result);
		return true;
	}

	bool parseGlb(const std::string_view bytes, PlyMesh& out, std::string& error)
	{
		out = PlyMesh{};
		error.clear();

		std::string_view json;
		std::string_view bin;
		if (!splitGlbChunks(bytes, json, bin, error))
		{
			return false;
		}

		GltfDocument doc;
		if (!parseGltfJson(json, doc, error))
		{
			return false;
		}

		GlbAccumulator accumulator;
		if (!collectPrimitives(doc, bin, accumulator, error))
		{
			return false;
		}
		if (accumulator.mesh.triangles.empty())
		{
			error = "glb contains no triangle primitives";
			return false;
		}
		if (!accumulator.allHaveNormals)
		{
			accumulator.mesh.normals.clear();
		}
		TC_ASSERT(accumulator.mesh.texcoords.size() == accumulator.mesh.positions.size());
		TC_ASSERT(accumulator.mesh.normals.empty() || accumulator.mesh.normals.size() == accumulator.mesh.positions.size());
		out = std::move(accumulator.mesh);
		return true;
	}

	bool readTextFile(const std::filesystem::path& path, std::string& out, std::string& error)
	{
		out.clear();
		error.clear();

		std::ifstream file(path, std::ios::binary);
		if (!file.is_open())
		{
			error = std::format("cannot open '{}'", path.string());
			return false;
		}
		out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		if (file.bad())
		{
			out.clear();
			error = std::format("failed while reading '{}'", path.string());
			return false;
		}
		return true;
	}

	bool compactUnusedVertices(PlyMesh& mesh, std::string& error)
	{
		error.clear();

		const size_t vertexCount = mesh.positions.size();
		if (!mesh.normals.empty() && mesh.normals.size() != vertexCount)
		{
			error = std::format("normal count {} differs from vertex count {}", mesh.normals.size(), vertexCount);
			return false;
		}
		if (!mesh.texcoords.empty() && mesh.texcoords.size() != vertexCount)
		{
			error = std::format("texcoord count {} differs from vertex count {}", mesh.texcoords.size(), vertexCount);
			return false;
		}

		std::vector<uint8_t> used(vertexCount, 0);
		for (const Triangle& triangle : mesh.triangles)
		{
			for (const uint32_t index : { triangle.i0, triangle.i1, triangle.i2 })
			{
				if (index >= vertexCount)
				{
					error = std::format("triangle index {} is out of range (vertex count {})", index, vertexCount);
					return false;
				}
				used[index] = 1;
			}
		}

		std::vector<uint32_t> remap(vertexCount, 0);
		std::vector<Vec3d> kept;
		std::vector<Vec3d> keptNormals;
		std::vector<Vec2d> keptTexcoords;
		kept.reserve(vertexCount);
		for (size_t i = 0; i < vertexCount; ++i)
		{
			remap[i] = static_cast<uint32_t>(kept.size());
			if (used[i] != 0)
			{
				kept.push_back(mesh.positions[i]);
				if (!mesh.normals.empty())
				{
					keptNormals.push_back(mesh.normals[i]);
				}
				if (!mesh.texcoords.empty())
				{
					keptTexcoords.push_back(mesh.texcoords[i]);
				}
			}
		}

		for (Triangle& triangle : mesh.triangles)
		{
			triangle.i0 = remap[triangle.i0];
			triangle.i1 = remap[triangle.i1];
			triangle.i2 = remap[triangle.i2];
		}
		mesh.positions = std::move(kept);
		mesh.normals = std::move(keptNormals);
		mesh.texcoords = std::move(keptTexcoords);
		TC_ASSERT(mesh.normals.empty() || mesh.normals.size() == mesh.positions.size());
		TC_ASSERT(mesh.texcoords.empty() || mesh.texcoords.size() == mesh.positions.size());

		std::vector<uint8_t> referenced(mesh.positions.size(), 0);
		for (const Triangle& triangle : mesh.triangles)
		{
			referenced[triangle.i0] = 1;
			referenced[triangle.i1] = 1;
			referenced[triangle.i2] = 1;
		}
		const bool allReferenced = std::ranges::all_of(referenced, [](const uint8_t flag) { return flag != 0; });
		TC_CONDITION(allReferenced, "[Baker] compactUnusedVertices left an unreferenced vertex");
		return true;
	}

	Vec3d centerOnBoundsMidpoint(std::vector<Vec3d>& positions)
	{
		if (positions.empty())
		{
			return Vec3d{};
		}

		double minX = DBL_MAX;
		double maxX = -DBL_MAX;
		double minY = DBL_MAX;
		double maxY = -DBL_MAX;
		double minZ = DBL_MAX;
		double maxZ = -DBL_MAX;
		for (const Vec3d& p : positions)
		{
			minX = std::fmin(minX, p.x);
			maxX = std::fmax(maxX, p.x);
			minY = std::fmin(minY, p.y);
			maxY = std::fmax(maxY, p.y);
			minZ = std::fmin(minZ, p.z);
			maxZ = std::fmax(maxZ, p.z);
		}

		const double xLen = maxX - minX;
		const double xMid = (maxX + minX) / 2.0;
		const double yLen = maxY - minY;
		const double yMid = (maxY + minY) / 2.0;
		const double zLen = maxZ - minZ;
		const double zMid = (maxZ + minZ) / 2.0;

		for (Vec3d& p : positions)
		{
			p.x -= xMid;
			p.y -= yMid;
			p.z -= zMid;
		}
		return Vec3d{ xLen, yLen, zLen };
	}

	std::vector<Vec3d> computeVertexNormals(const std::vector<Vec3d>& positions, const std::vector<Triangle>& triangles)
	{
		std::vector<Vec3d> sums(positions.size());
		std::vector<uint32_t> counts(positions.size(), 0);

		for (const Triangle& triangle : triangles)
		{
			const bool inRange = triangle.i0 < positions.size() && triangle.i1 < positions.size() && triangle.i2 < positions.size();
			TC_CONDITION(inRange, "[Baker] computeVertexNormals received an out-of-range triangle index");
			if (!inRange)
			{
				continue;
			}

			const Vec3d& p0 = positions[triangle.i0];
			Vec3d e0;
			Vec3d e1;
			if (!unitDirection(positions[triangle.i1], p0, e0) || !unitDirection(positions[triangle.i2], p0, e1))
			{
				continue;
			}

			const Vec3d normal = crossProduct(e0, e1);
			for (const uint32_t index : { triangle.i0, triangle.i1, triangle.i2 })
			{
				sums[index].x += normal.x;
				sums[index].y += normal.y;
				sums[index].z += normal.z;
				++counts[index];
			}
		}

		std::vector<Vec3d> normals(positions.size());
		for (size_t i = 0; i < normals.size(); ++i)
		{
			if (counts[i] == 0)
			{
				continue;
			}
			const double count = static_cast<double>(counts[i]);
			normals[i] = Vec3d{ sums[i].x / count, sums[i].y / count, sums[i].z / count };
		}
		TC_ASSERT(normals.size() == positions.size());
		return normals;
	}

	bool prepareMesh(PlyMesh mesh, PreparedMesh& out, std::string& error)
	{
		out = PreparedMesh{};
		error.clear();

		if (mesh.triangles.empty())
		{
			error = "mesh has no triangles";
			return false;
		}
		if (!compactUnusedVertices(mesh, error))
		{
			return false;
		}

		PreparedMesh result;
		result.extentLength = centerOnBoundsMidpoint(mesh.positions);
		result.normals = computeVertexNormals(mesh.positions, mesh.triangles);
		applyAuthoredNormals(mesh.normals, result.normals);

		const bool centeredFinite = std::ranges::all_of(mesh.positions, isFiniteVec) && isFiniteVec(result.extentLength);
		if (!centeredFinite)
		{
			error = "mesh coordinates overflow after centering";
			return false;
		}

		result.positions = std::move(mesh.positions);
		result.triangles = std::move(mesh.triangles);
		result.texcoords = std::move(mesh.texcoords);
		TC_ASSERT(result.positions.size() == result.normals.size());
		TC_ASSERT(result.texcoords.empty() || result.texcoords.size() == result.positions.size());
		out = std::move(result);
		return true;
	}

	bool writeTextFileAtomically(const std::filesystem::path& path, const std::string_view text, std::string& error)
	{
		error.clear();

		if (path.empty())
		{
			error = "empty output path";
			return false;
		}

		std::filesystem::path tmpPath = path;
		tmpPath += ".tmp";

		{
			std::ofstream f(tmpPath, std::ios::binary | std::ios::trunc);
			if (!f.is_open())
			{
				error = std::format("cannot open '{}' for writing", tmpPath.string());
				return false;
			}
			f.write(text.data(), static_cast<std::streamsize>(text.size()));
			f.close();
			if (f.fail())
			{
				error = std::format("failed while writing '{}'", tmpPath.string());
				std::error_code removeError;
				std::filesystem::remove(tmpPath, removeError);
				return false;
			}
		}

		std::error_code renameError;
		std::filesystem::rename(tmpPath, path, renameError);
		if (renameError)
		{
			error = std::format("cannot move '{}' to '{}': {}", tmpPath.string(), path.string(), renameError.message());
			std::error_code removeError;
			std::filesystem::remove(tmpPath, removeError);
			return false;
		}
		return true;
	}
}
