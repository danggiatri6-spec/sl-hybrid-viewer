#include "hybridworld_scene_package.h"
#include "hybridworld_character_controller.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <cmath>
#include <filesystem>
#include <regex>
#include <sstream>

namespace hybridworld
{
namespace
{
bool readStringField(const std::string& json, const std::string& key,
                     std::string& value, bool required, std::string& error)
{
    const std::regex field("\\"" + key + "\\"\\s*:\\s*\\"([^\\"\\\\]*)\\"");
    const std::regex key_only("\\"" + key + "\\"\\s*:");
    const auto count = std::distance(std::sregex_iterator(json.begin(), json.end(), key_only),
                                     std::sregex_iterator());
    if (count > 1) { error = "Duplicate manifest field: " + key; return false; }
    if (count == 0)
    {
        if (required) { error = "Missing manifest field: " + key; return false; }
        value.clear();
        return true;
    }
    std::smatch match;
    if (!std::regex_search(json, match, field))
    {
        error = "Manifest field must be a plain JSON string: " + key;
        return false;
    }
    value = match[1].str();
    return true;
}

bool readNumberField(const std::string& json, const std::string& key,
                     double& value, bool required, std::string& error)
{
    const std::regex field("\\"" + key + "\\"\\s*:\\s*(-?(?:[0-9]+(?:\\.[0-9]*)?|\\.[0-9]+)(?:[eE][+-]?[0-9]+)?)");
    const std::regex key_only("\\"" + key + "\\"\\s*:");
    const auto count = std::distance(std::sregex_iterator(json.begin(), json.end(), key_only),
                                     std::sregex_iterator());
    if (count > 1) { error = "Duplicate manifest field: " + key; return false; }
    if (count == 0)
    {
        if (required) { error = "Missing manifest field: " + key; return false; }
        value = 0.0;
        return true;
    }
    std::smatch match;
    if (!std::regex_search(json, match, field))
    {
        error = "Manifest field must be a finite JSON number: " + key;
        return false;
    }
    try { value = std::stod(match[1].str()); }
    catch (...) { error = "Invalid numeric manifest field: " + key; return false; }
    if (!std::isfinite(value)) { error = "Non-finite manifest field: " + key; return false; }
    return true;
}

bool validIdentifier(const std::string& value)
{
    return !value.empty() && value.size() <= 96 &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
}

bool validRelativePath(const std::string& value)
{
    if (value.empty() || value.size() > 240 || value.front() == '/' ||
        value.front() == '\\' || value.find(':') != std::string::npos ||
        value.find('\\') != std::string::npos)
        return false;
    std::filesystem::path path(value);
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory()) return false;
    for (const auto& part : path)
    {
        if (part == "." || part == ".." || part.empty()) return false;
    }
    return true;
}
} // namespace

bool parseScenePackageManifest(const std::string& json,
                               HybridWorldScenePackageManifest& out_manifest,
                               std::string& out_error)
{
    out_error.clear();
    if (json.empty() || json.size() > 64 * 1024 || json.front() != '{' || json.back() != '}')
    {
        out_error = "Manifest must be a JSON object no larger than 64 KiB";
        return false;
    }

    HybridWorldScenePackageManifest parsed;
    double schema = 0.0, sx = 0.0, sy = 0.0, sz = 0.0, ground = 0.0;
    if (!readNumberField(json, "schema_version", schema, true, out_error) ||
        !readStringField(json, "scene_id", parsed.scene_id, true, out_error) ||
        !readStringField(json, "scene_version", parsed.scene_version, true, out_error) ||
        !readStringField(json, "scene_file", parsed.scene_file, true, out_error) ||\n        !readStringField(json, "scene_sha256", parsed.scene_sha256, true, out_error) ||
        !readStringField(json, "coordinate_system", parsed.coordinate_system, true, out_error) ||
        !readStringField(json, "collision_file", parsed.collision_file, false, out_error) ||\n        !readStringField(json, "collision_sha256", parsed.collision_sha256, false, out_error) ||\n        !readStringField(json, "heightmap_file", parsed.heightmap_file, false, out_error) ||\n        !readStringField(json, "heightmap_sha256", parsed.heightmap_sha256, false, out_error) ||
        !readStringField(json, "license", parsed.license, true, out_error) ||
        !readStringField(json, "source", parsed.source, true, out_error) ||
        !readNumberField(json, "spawn_x", sx, true, out_error) ||
        !readNumberField(json, "spawn_y", sy, true, out_error) ||
        !readNumberField(json, "spawn_z", sz, true, out_error) ||
        !readNumberField(json, "ground_z", ground, true, out_error))
        return false;

    if (schema != 1.0) { out_error = "Unsupported scene manifest schema_version"; return false; }
    parsed.schema_version = 1;
    if (!validIdentifier(parsed.scene_id)) { out_error = "scene_id must use lowercase letters, digits, '-' or '_'"; return false; }
    if (parsed.scene_version.empty() || parsed.scene_version.size() > 48)
    { out_error = "Invalid scene_version"; return false; }
    const bool is_glb = parsed.scene_file.size() >= 4 &&
        parsed.scene_file.substr(parsed.scene_file.size() - 4) == ".glb";
    const bool is_gltf = parsed.scene_file.size() >= 5 &&
        parsed.scene_file.substr(parsed.scene_file.size() - 5) == ".gltf";
    if (!validRelativePath(parsed.scene_file) || !(is_glb || is_gltf))
    { out_error = "scene_file must be a safe package-relative .glb or .gltf path"; return false; }
    if (!isSha256Hex(parsed.scene_sha256))\n    { out_error = "scene_sha256 must be a 64-character hexadecimal SHA-256 digest"; return false; }\n    const bool collision_is_csv = parsed.collision_file.size() >= 4 &&
        parsed.collision_file.substr(parsed.collision_file.size() - 4) == ".csv";
    if (!parsed.collision_file.empty() &&
        (!validRelativePath(parsed.collision_file) || !collision_is_csv))
    { out_error = "collision_file must be a safe package-relative .csv path"; return false; }
    if (!parsed.collision_file.empty() && !isSha256Hex(parsed.collision_sha256))\n    { out_error = "collision_sha256 is required when collision_file is set"; return false; }\n    const bool heightmap_is_csv = parsed.heightmap_file.size() >= 4 && parsed.heightmap_file.substr(parsed.heightmap_file.size() - 4) == ".csv";\n    if (!parsed.heightmap_file.empty() && (!validRelativePath(parsed.heightmap_file) || !heightmap_is_csv || !isSha256Hex(parsed.heightmap_sha256)))\n    { out_error = "heightmap_file requires a safe .csv path and heightmap_sha256"; return false; }\n    if (parsed.heightmap_file.empty() && !parsed.heightmap_sha256.empty())\n    { out_error = "heightmap_sha256 cannot be set without heightmap_file"; return false; }\n    if (parsed.coordinate_system != "gltf_y_up" && parsed.coordinate_system != "sl_z_up")
    { out_error = "Unsupported coordinate_system"; return false; }
    if (parsed.license.empty() || parsed.license.size() > 256 ||
        parsed.source.empty() || parsed.source.size() > 512)
    { out_error = "license and source metadata are required"; return false; }

    constexpr double kCoordinateLimit = 1000000.0;
    for (double v : {sx, sy, sz, ground})
    {
        if (std::abs(v) > kCoordinateLimit)
        { out_error = "Scene coordinates exceed the supported range"; return false; }
    }
    parsed.spawn = {static_cast<float>(sx), static_cast<float>(sy), static_cast<float>(sz)};
    parsed.ground_z = static_cast<float>(ground);
    out_manifest = std::move(parsed);
    return true;
}

bool resolveScenePackagePath(const std::string& package_root,
                             const std::string& relative_path,
                             std::string& out_absolute_path,
                             std::string& out_error)
{
    out_error.clear();
    if (!validRelativePath(relative_path))
    {
        out_error = "Unsafe package-relative path";
        return false;
    }
    try
    {
        const auto root = std::filesystem::canonical(std::filesystem::path(package_root));
        const auto target = std::filesystem::canonical(root / std::filesystem::path(relative_path));
        const auto relative = target.lexically_relative(root);
        if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
        {
            out_error = "Resolved package path escapes the package root";
            return false;
        }
        if (!std::filesystem::is_regular_file(target))
        {
            out_error = "Package resource is not a regular file";
            return false;
        }
        out_absolute_path = target.string();
        return true;
    }
    catch (const std::filesystem::filesystem_error&)
    {
        out_error = "Package root or resource does not exist";
        return false;
    }
}

bool parseSceneCollisionCsv(const std::string& csv,
                            std::vector<AABBCollider>& out_colliders,
                            std::string& out_error)
{
    out_error.clear();
    if (csv.size() > 4 * 1024 * 1024)
    {
        out_error = "Collision CSV exceeds 4 MiB";
        return false;
    }
    std::vector<AABBCollider> parsed;
    std::istringstream input(csv);
    std::string line;
    size_t line_number = 0;
    while (std::getline(input, line))
    {
        ++line_number;
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') continue;
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        double values[6]{};
        int ramp = 0;
        std::string trailing;
        if (!(row >> values[0] >> values[1] >> values[2] >>
                    values[3] >> values[4] >> values[5] >> ramp) || (row >> trailing))
        {
            out_error = "Invalid collision CSV row " + std::to_string(line_number);
            return false;
        }
        for (double value : values)
        {
            if (!std::isfinite(value) || std::abs(value) > 1000000.0)
            {
                out_error = "Invalid collision coordinate on row " + std::to_string(line_number);
                return false;
            }
        }
        if (ramp != 0 && ramp != 1)
        {
            out_error = "is_ramp must be 0 or 1 on row " + std::to_string(line_number);
            return false;
        }
        if (values[0] >= values[3] || values[1] >= values[4] || values[2] > values[5])
        {
            out_error = "Invalid collider bounds on row " + std::to_string(line_number);
            return false;
        }
        parsed.push_back({{static_cast<float>(values[0]), static_cast<float>(values[1]), static_cast<float>(values[2])},
                          {static_cast<float>(values[3]), static_cast<float>(values[4]), static_cast<float>(values[5])},
                          ramp == 1});
        if (parsed.size() > 10000)
        {
            out_error = "Collision package contains too many colliders";
            return false;
        }
    }
    out_colliders = std::move(parsed);
    return true;
}

} // namespace hybridworld
