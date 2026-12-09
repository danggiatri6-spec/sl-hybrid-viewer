/**
 * @file
 * @brief InRealm HybridWorld source code
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm HybridWorld Source Code
 * Copyright (C) 2026 InRealm contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 * $/LicenseInfo$
 */

/**
 * @file
 * @brief InRealm HybridWorld source code
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm HybridWorld Source Code
 * Copyright (C) 2026 InRealm contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 * $/LicenseInfo$
 */

#include "hybridworld_scene_package.h"
#include "hybridworld_character_controller.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <cmath>
#include <cctype>
#include <filesystem>
#include <regex>
#include <sstream>

namespace hybridworld
{
namespace
{

class Sha256
{
public:
    void update(const uint8_t* data, size_t length)
    {
        for (size_t i = 0; i < length; ++i)
        {
            m_buffer[m_buffer_size++] = data[i];
            if (m_buffer_size == 64) { transform(); m_bit_count += 512; m_buffer_size = 0; }
        }
    }
    std::string finish()
    {
        m_bit_count += static_cast<uint64_t>(m_buffer_size) * 8;
        size_t i = m_buffer_size;
        m_buffer[i++] = 0x80;
        if (i > 56) { while (i < 64) m_buffer[i++] = 0; transform(); i = 0; }
        while (i < 56) m_buffer[i++] = 0;
        for (int j = 7; j >= 0; --j) m_buffer[i++] = static_cast<uint8_t>(m_bit_count >> (j * 8));
        transform();
        static const char hex[] = "0123456789abcdef";
        std::string result;
        result.reserve(64);
        for (uint32_t word : m_state)
            for (int shift = 28; shift >= 0; shift -= 4) result.push_back(hex[(word >> shift) & 0x0f]);
        return result;
    }
private:
    static uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }
    void transform()
    {
        static const uint32_t k[64] = {
            0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
            0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
        };
        uint32_t w[64]{};
        for (int i=0;i<16;++i) w[i]=(uint32_t(m_buffer[i*4])<<24)|(uint32_t(m_buffer[i*4+1])<<16)|(uint32_t(m_buffer[i*4+2])<<8)|m_buffer[i*4+3];
        for (int i=16;i<64;++i) {
            const uint32_t s0=rotr(w[i-15],7)^rotr(w[i-15],18)^(w[i-15]>>3);
            const uint32_t s1=rotr(w[i-2],17)^rotr(w[i-2],19)^(w[i-2]>>10);
            w[i]=w[i-16]+s0+w[i-7]+s1;
        }
        uint32_t a=m_state[0],b=m_state[1],c=m_state[2],d=m_state[3],e=m_state[4],f=m_state[5],g=m_state[6],hh=m_state[7];
        for (int i=0;i<64;++i) {
            const uint32_t s1=rotr(e,6)^rotr(e,11)^rotr(e,25), ch=(e&f)^(~e&g), t1=hh+s1+ch+k[i]+w[i];
            const uint32_t s0=rotr(a,2)^rotr(a,13)^rotr(a,22), maj=(a&b)^(a&c)^(b&c), t2=s0+maj;
            hh=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        m_state[0]+=a;m_state[1]+=b;m_state[2]+=c;m_state[3]+=d;m_state[4]+=e;m_state[5]+=f;m_state[6]+=g;m_state[7]+=hh;
    }
    std::array<uint32_t,8> m_state{{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}};
    std::array<uint8_t,64> m_buffer{};
    size_t m_buffer_size=0;
    uint64_t m_bit_count=0;
};

bool isSha256Hex(const std::string& value)
{
    return value.size()==64 && std::all_of(value.begin(),value.end(),[](unsigned char c){
        return (c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F');
    });
}
bool readStringField(const std::string& json, const std::string& key,
                     std::string& value, bool required, std::string& error)
{
    const std::regex field("\"" + key + "\"\\s*:\\s*\"([^\"\\\\]*)\"");
    const std::regex key_only("\"" + key + "\"\\s*:");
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
    const size_t value_end = static_cast<size_t>(match.position() + match.length());
    if (value_end < json.size() &&
        !std::isspace(static_cast<unsigned char>(json[value_end])) &&
        json[value_end] != ',' && json[value_end] != '}')
    {
        error = "Unexpected characters after manifest string field: " + key;
        return false;
    }
    value = match[1].str();
    return true;
}

bool readNumberField(const std::string& json, const std::string& key,
                     double& value, bool required, std::string& error)
{
    const std::regex field("\"" + key + "\"\\s*:\\s*(-?(?:[0-9]+(?:\\.[0-9]*)?|\\.[0-9]+)(?:[eE][+-]?[0-9]+)?)");
    const std::regex key_only("\"" + key + "\"\\s*:");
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
    const size_t value_end = static_cast<size_t>(match.position() + match.length());
    if (value_end < json.size() &&
        !std::isspace(static_cast<unsigned char>(json[value_end])) &&
        json[value_end] != ',' && json[value_end] != '}')
    {
        error = "Unexpected characters after manifest number field: " + key;
        return false;
    }
    try { value = std::stod(match[1].str()); }
    catch (...) { error = "Invalid numeric manifest field: " + key; return false; }
    if (!std::isfinite(value)) { error = "Non-finite manifest field: " + key; return false; }
    return true;
}


bool rejectUnknownManifestFields(const std::string& json, std::string& error)
{
    static const std::vector<std::string> allowed = {
        "schema_version", "scene_id", "scene_version", "scene_file", "scene_sha256",
        "coordinate_system", "collision_file", "collision_sha256", "heightmap_file",
        "heightmap_sha256", "spawn_x", "spawn_y", "spawn_z", "spawn_yaw", "ground_z", "license", "source"
    };
    const std::regex key_pattern("\\\"([A-Za-z_][A-Za-z0-9_]*)\\\"\\s*:");
    for (std::sregex_iterator it(json.begin(), json.end(), key_pattern), end; it != end; ++it)
    {
        const std::string key = (*it)[1].str();
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
        {
            error = "Unknown scene manifest field: " + key;
            return false;
        }
    }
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
    size_t first = 0;
    size_t last = json.size();
    while (first < last && std::isspace(static_cast<unsigned char>(json[first]))) ++first;
    while (last > first && std::isspace(static_cast<unsigned char>(json[last - 1]))) --last;
    if (last - first < 2 || json.size() > 64 * 1024 || json[first] != '{' || json[last - 1] != '}')
    {
        out_error = "Manifest must be a JSON object no larger than 64 KiB";
        return false;
    }

    if (!rejectUnknownManifestFields(json, out_error)) return false;

    HybridWorldScenePackageManifest parsed;
    double schema = 0.0, sx = 0.0, sy = 0.0, sz = 0.0, spawn_yaw = 0.0, ground = 0.0;
    if (!readNumberField(json, "schema_version", schema, true, out_error) ||
        !readStringField(json, "scene_id", parsed.scene_id, true, out_error) ||
        !readStringField(json, "scene_version", parsed.scene_version, true, out_error) ||
        !readStringField(json, "scene_file", parsed.scene_file, true, out_error) ||
        !readStringField(json, "scene_sha256", parsed.scene_sha256, true, out_error) ||
        !readStringField(json, "coordinate_system", parsed.coordinate_system, true, out_error) ||
        !readStringField(json, "collision_file", parsed.collision_file, false, out_error) ||
        !readStringField(json, "collision_sha256", parsed.collision_sha256, false, out_error) ||
        !readStringField(json, "heightmap_file", parsed.heightmap_file, false, out_error) ||
        !readStringField(json, "heightmap_sha256", parsed.heightmap_sha256, false, out_error) ||
        !readStringField(json, "license", parsed.license, true, out_error) ||
        !readStringField(json, "source", parsed.source, true, out_error) ||
        !readNumberField(json, "spawn_x", sx, true, out_error) ||
        !readNumberField(json, "spawn_y", sy, true, out_error) ||
        !readNumberField(json, "spawn_z", sz, true, out_error) ||
        !readNumberField(json, "spawn_yaw", spawn_yaw, false, out_error) ||
        !readNumberField(json, "ground_z", ground, true, out_error))
        return false;

    if (schema != 1.0) { out_error = "Unsupported scene manifest schema_version"; return false; }
    parsed.schema_version = 1;
    if (!validIdentifier(parsed.scene_id)) { out_error = "scene_id must use lowercase letters, digits, '-' or '_'"; return false; }
    if (parsed.scene_version.empty() || parsed.scene_version.size() > 48)
    { out_error = "Invalid scene_version"; return false; }
    const bool is_glb = parsed.scene_file.size() >= 4 &&
        parsed.scene_file.substr(parsed.scene_file.size() - 4) == ".glb";
    if (!validRelativePath(parsed.scene_file) || !is_glb)
    { out_error = "scene_file must be a safe package-relative .glb file"; return false; }
    if (!isSha256Hex(parsed.scene_sha256))
    { out_error = "scene_sha256 must be a 64-character hexadecimal SHA-256 digest"; return false; }
    const bool collision_is_csv = parsed.collision_file.size() >= 4 &&
        parsed.collision_file.substr(parsed.collision_file.size() - 4) == ".csv";
    if (!parsed.collision_file.empty() &&
        (!validRelativePath(parsed.collision_file) || !collision_is_csv))
    { out_error = "collision_file must be a safe package-relative .csv path"; return false; }
    if (parsed.collision_file.empty() && !parsed.collision_sha256.empty())
    { out_error = "collision_sha256 cannot be set without collision_file"; return false; }
    if (!parsed.collision_file.empty() && !isSha256Hex(parsed.collision_sha256))
    { out_error = "collision_sha256 is required when collision_file is set"; return false; }
    const bool heightmap_is_csv = parsed.heightmap_file.size() >= 4 && parsed.heightmap_file.substr(parsed.heightmap_file.size() - 4) == ".csv";
    if (!parsed.heightmap_file.empty() && (!validRelativePath(parsed.heightmap_file) || !heightmap_is_csv || !isSha256Hex(parsed.heightmap_sha256)))
    { out_error = "heightmap_file requires a safe .csv path and heightmap_sha256"; return false; }
    if (parsed.heightmap_file.empty() && !parsed.heightmap_sha256.empty())
    { out_error = "heightmap_sha256 cannot be set without heightmap_file"; return false; }
    if (parsed.coordinate_system != "gltf_y_up" && parsed.coordinate_system != "sl_z_up")
    { out_error = "Unsupported coordinate_system"; return false; }
    if (parsed.license.empty() || parsed.license.size() > 256 ||
        parsed.source.empty() || parsed.source.size() > 512)
    { out_error = "license and source metadata are required"; return false; }

    constexpr double kCoordinateLimit = 1000000.0;
    constexpr double kMaxAbsSpawnYaw = 6.28318530717958647692;
    if (std::abs(spawn_yaw) > kMaxAbsSpawnYaw)
    { out_error = "spawn_yaw must be expressed in radians within [-2*pi, 2*pi]"; return false; }
    for (double v : {sx, sy, sz, ground})
    {
        if (std::abs(v) > kCoordinateLimit)
        { out_error = "Scene coordinates exceed the supported range"; return false; }
    }
    parsed.spawn = {static_cast<float>(sx), static_cast<float>(sy), static_cast<float>(sz)};
    parsed.spawn_yaw = static_cast<float>(spawn_yaw);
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


bool verifyScenePackageFileSha256(const std::string& path, const std::string& expected_hex, std::string& out_error)
{
    out_error.clear();
    if (!isSha256Hex(expected_hex)) { out_error = "Invalid expected SHA-256 digest"; return false; }
    std::ifstream input(path, std::ios::binary);
    if (!input) { out_error = "Unable to open file for SHA-256 verification"; return false; }
    Sha256 hash;
    std::array<uint8_t, 64 * 1024> buffer{};
    while (input)
    {
        input.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count > 0) hash.update(buffer.data(), static_cast<size_t>(count));
    }
    if (!input.eof()) { out_error = "Failed while reading file for SHA-256 verification"; return false; }
    std::string actual = hash.finish();
    std::string expected = expected_hex;
    std::transform(expected.begin(), expected.end(), expected.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (actual != expected) { out_error = "SHA-256 digest mismatch: " + path; return false; }
    return true;
}

bool parseSceneHeightmapCsv(const std::string& csv, HeightField& out_heightfield, std::string& out_error)
{
    out_error.clear();
    if (csv.empty() || csv.size() > 16 * 1024 * 1024)
    { out_error = "Heightmap CSV must be non-empty and no larger than 16 MiB"; return false; }

    std::istringstream input(csv);
    std::string line;
    if (!std::getline(input, line)) { out_error = "Missing heightmap header"; return false; }
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream header(line);
    unsigned long long width=0, height=0;
    double origin_x=0.0, origin_y=0.0, cell_size=0.0;
    std::string extra;
    if (!(header >> width >> height >> origin_x >> origin_y >> cell_size) || (header >> extra) ||
        width < 2 || height < 2 || width > 2048 || height > 2048 ||
        width * height > 4ULL * 1024ULL * 1024ULL ||
        !std::isfinite(origin_x) || !std::isfinite(origin_y) || !std::isfinite(cell_size) ||
        cell_size <= 0.0 || std::abs(origin_x) > 1000000.0 || std::abs(origin_y) > 1000000.0 ||
        cell_size > 100000.0)
    { out_error = "Invalid heightmap header; expected width,height,origin_x,origin_y,cell_size"; return false; }

    HeightField parsed;
    parsed.width = static_cast<uint32_t>(width);
    parsed.height = static_cast<uint32_t>(height);
    parsed.origin_x = static_cast<float>(origin_x);
    parsed.origin_y = static_cast<float>(origin_y);
    parsed.cell_size = static_cast<float>(cell_size);
    parsed.samples.reserve(static_cast<size_t>(width * height));

    while (std::getline(input, line))
    {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#') continue;
        std::replace(line.begin(), line.end(), ',', ' ');
        std::istringstream row(line);
        double value=0.0;
        while (row >> value)
        {
            if (!std::isfinite(value) || std::abs(value) > 1000000.0 ||
                parsed.samples.size() >= static_cast<size_t>(width * height))
            { out_error = "Invalid or excessive heightmap sample"; return false; }
            parsed.samples.push_back(static_cast<float>(value));
        }
        if (!row.eof()) { out_error = "Invalid heightmap CSV token"; return false; }
    }
    if (parsed.samples.size() != static_cast<size_t>(width * height))
    { out_error = "Heightmap sample count does not match width * height"; return false; }
    out_heightfield = std::move(parsed);
    return true;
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
