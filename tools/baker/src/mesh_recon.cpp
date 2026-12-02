#include <mesh_recon.hpp>
#include <system/logger.hpp>

#include <algorithm>
#include <array>
#include <cfloat>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>
#include <utility>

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
		kept.reserve(vertexCount);
		for (size_t i = 0; i < vertexCount; ++i)
		{
			remap[i] = static_cast<uint32_t>(kept.size());
			if (used[i] != 0)
			{
				kept.push_back(mesh.positions[i]);
			}
		}

		for (Triangle& triangle : mesh.triangles)
		{
			triangle.i0 = remap[triangle.i0];
			triangle.i1 = remap[triangle.i1];
			triangle.i2 = remap[triangle.i2];
		}
		mesh.positions = std::move(kept);

		std::vector<uint8_t> referenced(mesh.positions.size(), 0);
		for (const Triangle& triangle : mesh.triangles)
		{
			referenced[triangle.i0] = 1;
			referenced[triangle.i1] = 1;
			referenced[triangle.i2] = 1;
		}
		const bool allReferenced = std::ranges::all_of(referenced, [](const uint8_t flag) { return flag != 0; });
		TC_CONDITION(allReferenced, "[MeshRecon] compactUnusedVertices left an unreferenced vertex");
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
			TC_CONDITION(inRange, "[MeshRecon] computeVertexNormals received an out-of-range triangle index");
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

		const bool centeredFinite = std::ranges::all_of(mesh.positions, isFiniteVec) && isFiniteVec(result.extentLength);
		if (!centeredFinite)
		{
			error = "mesh coordinates overflow after centering";
			return false;
		}

		result.positions = std::move(mesh.positions);
		result.triangles = std::move(mesh.triangles);
		TC_ASSERT(result.positions.size() == result.normals.size());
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
