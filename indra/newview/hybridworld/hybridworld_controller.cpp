#include "hybridworld_controller.h"
#include "hybridworld_character_controller.h"

#ifndef HYBRIDWORLD_STANDALONE
#include "../llselectmgr.h"
#include "lldate.h"
#include "llweb.h"
#include "llnotificationsutil.h"
#include "llsd.h"
#endif

// Boost.JSON is used header-only in this translation unit. Keep the implementation
// in exactly one TU and disable MSVC auto-linking to absent Boost.JSON/Container libs.
#define BOOST_JSON_NO_LIB
#define BOOST_CONTAINER_NO_LIB
#include <boost/json/src.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <cctype>
#include <limits>
#include <map>
#include <sstream>
#include <utility>

namespace hybridworld
{

namespace
{

std::string jsonEscape(const std::string& value)
{
    std::ostringstream out;
    for (unsigned char ch : value)
    {
        switch (ch)
        {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (ch < 0x20)
                {
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<unsigned int>(ch) << std::dec;
                }
                else
                {
                    out << static_cast<char>(ch);
                }
        }
    }
    return out.str();
}

std::string formEncode(const std::string& value)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size() * 3);
    for (unsigned char ch : value)
    {
        const bool unreserved = (ch >= 'A' && ch <= 'Z') ||
                                (ch >= 'a' && ch <= 'z') ||
                                (ch >= '0' && ch <= '9') ||
                                ch == '-' || ch == '_' || ch == '.' || ch == '~';
        if (unreserved)
        {
            encoded.push_back(static_cast<char>(ch));
        }
        else
        {
            encoded.push_back('%');
            encoded.push_back(hex[(ch >> 4) & 0x0F]);
            encoded.push_back(hex[ch & 0x0F]);
        }
    }
    return encoded;
}

bool finiteVector(const HWVec3& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool finiteQuaternion(const HWQuat& value)
{
    return std::isfinite(value.x) && std::isfinite(value.y) &&
           std::isfinite(value.z) && std::isfinite(value.w);
}

bool isUuid(const std::string& value)
{
    if (value.size() != 36)
    {
        return false;
    }
    for (std::size_t i = 0; i < value.size(); ++i)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (value[i] != '-')
            {
                return false;
            }
        }
        else if (!std::isxdigit(static_cast<unsigned char>(value[i])))
        {
            return false;
        }
    }
    return true;
}

bool isValidRoomKey(const std::string& value)
{
    if (value.empty() || value.size() > 64 ||
        !((value[0] >= 'a' && value[0] <= 'z') ||
          (value[0] >= '0' && value[0] <= '9')))
    {
        return false;
    }
    for (unsigned char ch : value)
    {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
              ch == '_' || ch == '-'))
        {
            return false;
        }
    }
    return true;
}

bool validCheckpointValues(const HWVec3& position, const HWQuat& rotation, const HWVec3& velocity)
{
    const float quaternion_length_sq = rotation.x * rotation.x + rotation.y * rotation.y +
                                        rotation.z * rotation.z + rotation.w * rotation.w;
    return finiteVector(position) && finiteVector(velocity) && finiteQuaternion(rotation) &&
           std::abs(position.x) <= 1000000.f && std::abs(position.y) <= 1000000.f &&
           std::abs(position.z) <= 1000000.f &&
           std::abs(velocity.x) <= 10000.f && std::abs(velocity.y) <= 10000.f &&
           std::abs(velocity.z) <= 10000.f &&
           std::abs(rotation.x) <= 1.f && std::abs(rotation.y) <= 1.f &&
           std::abs(rotation.z) <= 1.f && std::abs(rotation.w) <= 1.f &&
           quaternion_length_sq > 1e-8f;
}

bool jsonString(const boost::json::object& object, const char* key, std::string& out)
{
    const auto it = object.find(key);
    if (it == object.end() || !it->value().is_string())
    {
        return false;
    }
    out = it->value().as_string().c_str();
    return !out.empty();
}

bool jsonInteger(const boost::json::object& object, const char* key, std::int64_t& out)
{
    const auto it = object.find(key);
    if (it == object.end())
    {
        return false;
    }
    const auto& value = it->value();
    if (value.is_int64())
    {
        out = value.as_int64();
        return true;
    }
    if (value.is_uint64() && value.as_uint64() <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
    {
        out = static_cast<std::int64_t>(value.as_uint64());
        return true;
    }
    return false;
}


std::string sha256Hex(const std::string& input)
{
    static const std::uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    const auto rotr = [](std::uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); };
    std::vector<unsigned char> data(input.begin(), input.end());
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    data.push_back(0x80);
    while (data.size() % 64 != 56) data.push_back(0);
    for (int i = 7; i >= 0; --i) data.push_back(static_cast<unsigned char>(bits >> (i * 8)));
    std::uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    for (std::size_t off = 0; off < data.size(); off += 64)
    {
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i)
            w[i] = (std::uint32_t(data[off+i*4])<<24) | (std::uint32_t(data[off+i*4+1])<<16) |
                   (std::uint32_t(data[off+i*4+2])<<8) | data[off+i*4+3];
        for (int i = 16; i < 64; ++i)
        {
            const auto s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
            const auto s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        std::uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],z=h[7];
        for (int i = 0; i < 64; ++i)
        {
            const auto s1=rotr(e,6)^rotr(e,11)^rotr(e,25);
            const auto ch=(e&f)^(~e&g);
            const auto t1=z+s1+ch+k[i]+w[i];
            const auto s0=rotr(a,2)^rotr(a,13)^rotr(a,22);
            const auto maj=(a&b)^(a&c)^(b&c);
            const auto t2=s0+maj;
            z=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=z;
    }
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (std::uint32_t word : h)
        for (int shift = 28; shift >= 0; shift -= 4) out.push_back(hex[(word >> shift) & 0x0f]);
    return out;
}

bool extractJsonObjectRaw(const std::string& json, const std::string& key, std::string& raw)
{
    const std::string token = "\"" + key + "\"";
    std::size_t pos = json.find(token);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + token.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '{') return false;
    const std::size_t start = pos;
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (; pos < json.size(); ++pos)
    {
        const char ch = json[pos];
        if (in_string)
        {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') in_string = false;
            continue;
        }
        if (ch == '"') in_string = true;
        else if (ch == '{') ++depth;
        else if (ch == '}' && --depth == 0)
        {
            raw = json.substr(start, pos - start + 1);
            return true;
        }
    }
    return false;
}

bool jsonNumber(const boost::json::value& value, float& out)
{
    double number = 0.0;
    if (value.is_double())
    {
        number = value.as_double();
    }
    else if (value.is_int64())
    {
        number = static_cast<double>(value.as_int64());
    }
    else if (value.is_uint64())
    {
        number = static_cast<double>(value.as_uint64());
    }
    else
    {
        return false;
    }
    if (!std::isfinite(number) || std::abs(number) > 1000000.0)
    {
        return false;
    }
    out = static_cast<float>(number);
    return std::isfinite(out);
}

bool jsonDouble(const boost::json::value& value, double& out)
{
    if (value.is_double()) out = value.as_double();
    else if (value.is_int64()) out = static_cast<double>(value.as_int64());
    else if (value.is_uint64()) out = static_cast<double>(value.as_uint64());
    else return false;
    return std::isfinite(out) && std::abs(out) <= 1000000.0;
}

bool parseRuntimeTerrainChunk(const boost::json::value& value, HybridWorldTerrainChunk& out)
{
    if (!value.is_object()) return false;
    const auto& object = value.as_object();
    std::int64_t chunk_x = 0, chunk_y = 0, samples = 0, version = 0;
    double chunk_size = 0.0, spacing = 0.0;
    const auto size_it = object.find("chunk_world_size");
    const auto spacing_it = object.find("sample_spacing");
    const auto elevations_it = object.find("elevations");
    if (!jsonInteger(object, "chunk_x", chunk_x) ||
        !jsonInteger(object, "chunk_y", chunk_y) ||
        chunk_x < std::numeric_limits<int32_t>::min() || chunk_x > std::numeric_limits<int32_t>::max() ||
        chunk_y < std::numeric_limits<int32_t>::min() || chunk_y > std::numeric_limits<int32_t>::max() ||
        !jsonInteger(object, "samples_per_side", samples) || samples < 2 || samples > 129 ||
        size_it == object.end() || !jsonDouble(size_it->value(), chunk_size) ||
        spacing_it == object.end() || !jsonDouble(spacing_it->value(), spacing) ||
        !jsonInteger(object, "version", version) || version < 1 ||
        elevations_it == object.end() || !elevations_it->value().is_array()) return false;
    const auto& elevations = elevations_it->value().as_array();
    const std::size_t expected = static_cast<std::size_t>(samples) * static_cast<std::size_t>(samples);
    if (elevations.size() != expected) return false;
    HybridWorldTerrainChunk chunk;
    chunk.chunk_x = static_cast<int32_t>(chunk_x);
    chunk.chunk_y = static_cast<int32_t>(chunk_y);
    chunk.samples_per_side = static_cast<uint32_t>(samples);
    chunk.chunk_world_size = chunk_size;
    chunk.sample_spacing = spacing;
    chunk.version = static_cast<uint64_t>(version);
    chunk.elevations.reserve(expected);
    for (const auto& item : elevations)
    {
        double height = 0.0;
        if (!jsonDouble(item, height)) return false;
        const float converted = static_cast<float>(height);
        if (!std::isfinite(converted)) return false;
        chunk.elevations.push_back(converted);
    }
    out = std::move(chunk);
    return true;
}

bool jsonArray(const boost::json::object& object, const char* key, float* values, std::size_t count)
{
    const auto it = object.find(key);
    if (it == object.end() || !it->value().is_array())
    {
        return false;
    }
    const auto& array = it->value().as_array();
    if (array.size() != count)
    {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!jsonNumber(array[i], values[i]))
        {
            return false;
        }
    }
    return true;
}

bool jsonDateTime(const boost::json::object& object,
                  const char* key,
                  std::chrono::system_clock::time_point& out)
{
#ifdef HYBRIDWORLD_STANDALONE
    (void)object;
    (void)key;
    (void)out;
    return false;
#else
    std::string value;
    if (!jsonString(object, key, value))
    {
        return false;
    }
    LLDate date;
    if (!date.fromString(value) || date.isNull())
    {
        return false;
    }
    const auto duration = std::chrono::duration<double>(date.secondsSinceEpoch());
    out = std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(duration));
    return true;
#endif
}

bool parseCheckpoint(const boost::json::object& object, HybridWorldRuntimeCheckpoint& checkpoint)
{
    float position[3]{};
    float rotation[4]{};
    float velocity[3]{};
    const auto grounded = object.find("grounded");
    if (!jsonArray(object, "position", position, 3) ||
        !jsonArray(object, "rotation", rotation, 4) ||
        !jsonArray(object, "velocity", velocity, 3) ||
        grounded == object.end() || !grounded->value().is_bool())
    {
        return false;
    }

    checkpoint.position = {position[0], position[1], position[2]};
    checkpoint.rotation = {rotation[0], rotation[1], rotation[2], rotation[3]};
    checkpoint.velocity = {velocity[0], velocity[1], velocity[2]};
    checkpoint.grounded = grounded->value().as_bool();
    jsonDateTime(object, "checkpointed_at", checkpoint.checkpointed_at);
    checkpoint.available = true;
    return true;
}

bool parseRuntimeEntity(const boost::json::object& source, HybridWorldObject& out)
{
    std::string id;
    std::string entity_type;
    std::int64_t revision = 0;
    if (!jsonString(source, "id", id) || !isUuid(id) ||
        !jsonString(source, "entity_type", entity_type) ||
        !jsonInteger(source, "revision", revision) || revision < 1)
    {
        return false;
    }

    const auto transform_it = source.find("transform");
    if (transform_it == source.end() || !transform_it->value().is_object())
    {
        return false;
    }
    const auto& transform = transform_it->value().as_object();
    float position[3]{};
    float rotation[4]{};
    float scale[3]{};
    if (!jsonArray(transform, "position", position, 3) ||
        !jsonArray(transform, "rotation", rotation, 4) ||
        !jsonArray(transform, "scale", scale, 3))
    {
        return false;
    }

    out = {};
    out.id = std::move(id);
    out.revision = static_cast<std::uint64_t>(revision);
    out.transform.position = {position[0], position[1], position[2]};
    out.transform.rotation = {rotation[0], rotation[1], rotation[2], rotation[3]};
    out.transform.scale = {scale[0], scale[1], scale[2]};

    const float norm_sq = out.transform.rotation.x * out.transform.rotation.x +
                          out.transform.rotation.y * out.transform.rotation.y +
                          out.transform.rotation.z * out.transform.rotation.z +
                          out.transform.rotation.w * out.transform.rotation.w;
    if (!std::isfinite(norm_sq) || norm_sq < 0.000001f)
    {
        return false;
    }
    const float inverse_norm = 1.0f / std::sqrt(norm_sq);
    out.transform.rotation.x *= inverse_norm;
    out.transform.rotation.y *= inverse_norm;
    out.transform.rotation.z *= inverse_norm;
    out.transform.rotation.w *= inverse_norm;

    const auto components_it = source.find("components");
    const boost::json::object* components = nullptr;
    if (components_it != source.end() && components_it->value().is_object())
    {
        components = &components_it->value().as_object();
    }

    if (entity_type == "primitive")
    {
        out.kind = HybridWorldObjectKind::Primitive;
        std::string shape = "box";
        if (components)
        {
            jsonString(*components, "primitive_shape", shape);
            jsonString(*components, "shape", shape);
        }
        if (shape == "sphere") out.primitive_shape = HybridWorldPrimitiveShape::Sphere;
        else if (shape == "cylinder") out.primitive_shape = HybridWorldPrimitiveShape::Cylinder;
        else if (shape == "cone") out.primitive_shape = HybridWorldPrimitiveShape::Cone;
        else if (shape == "torus") out.primitive_shape = HybridWorldPrimitiveShape::Torus;
        else if (shape == "box") out.primitive_shape = HybridWorldPrimitiveShape::Box;
        else return false;
    }
    else if (entity_type == "gltf_instance")
    {
        out.kind = HybridWorldObjectKind::GltfInstance;
        if (!components || !jsonString(*components, "asset_uri", out.asset_uri) ||
            !isApprovedHybridWorldAssetUri(out.asset_uri))
        {
            return false;
        }
    }
    else
    {
        return false;
    }

    if (components)
    {
        const auto material_it = components->find("material");
        if (material_it != components->end() && material_it->value().is_object())
        {
            const auto& material_json = material_it->value().as_object();
            float base_color[4]{};
            float metallic = 0.0f;
            float roughness = 1.0f;
            float alpha_cutoff = 0.5f;
            std::string alpha_mode = "opaque";
            const auto metallic_it = material_json.find("metallic_factor");
            const auto roughness_it = material_json.find("roughness_factor");
            const auto alpha_cutoff_it = material_json.find("alpha_cutoff");
            if (!jsonArray(material_json, "base_color", base_color, 4) ||
                metallic_it == material_json.end() || !jsonNumber(metallic_it->value(), metallic) ||
                roughness_it == material_json.end() || !jsonNumber(roughness_it->value(), roughness) ||
                alpha_cutoff_it == material_json.end() || !jsonNumber(alpha_cutoff_it->value(), alpha_cutoff))
                return false;
            jsonString(material_json, "alpha_mode", alpha_mode);
            for (int i = 0; i < 4; ++i) out.material.base_color[i] = base_color[i];
            out.material.metallic_factor = metallic;
            out.material.roughness_factor = roughness;
            out.material.alpha_cutoff = alpha_cutoff;
            if (alpha_mode == "opaque") out.material.alpha_mode = HybridWorldAlphaMode::Opaque;
            else if (alpha_mode == "mask") out.material.alpha_mode = HybridWorldAlphaMode::Mask;
            else if (alpha_mode == "blend") out.material.alpha_mode = HybridWorldAlphaMode::Blend;
            else return false;
            const auto texture_it = material_json.find("base_color_texture_uri");
            if (texture_it != material_json.end() && texture_it->value().is_string())
                out.material.base_color_texture_uri = texture_it->value().as_string().c_str();
            if (!isValidHybridWorldMaterial(out.material)) return false;
        }
    }

    return isValidHybridWorldObjectTransform(out.transform);
}

std::string primitiveShapeName(HybridWorldPrimitiveShape shape)
{
    switch (shape)
    {
        case HybridWorldPrimitiveShape::Sphere: return "sphere";
        case HybridWorldPrimitiveShape::Cylinder: return "cylinder";
        case HybridWorldPrimitiveShape::Cone: return "cone";
        case HybridWorldPrimitiveShape::Torus: return "torus";
        case HybridWorldPrimitiveShape::Box:
        default: return "box";
    }
}

std::string entityTransformJson(const HybridWorldObjectTransform& transform)
{
    std::ostringstream body;
    body << std::setprecision(9)
         << "{\"position\":[" << transform.position.x << "," << transform.position.y << "," << transform.position.z << "],"
         << "\"rotation\":[" << transform.rotation.x << "," << transform.rotation.y << ","
         << transform.rotation.z << "," << transform.rotation.w << "],"
         << "\"scale\":[" << transform.scale.x << "," << transform.scale.y << "," << transform.scale.z << "]}";
    return body.str();
}

} // namespace

HybridWorldController::HybridWorldController()
    : mSceneProvider(std::make_unique<HybridWorldScene>())
    , mLocomotionProvider(std::make_unique<HybridWorldCharacterController>())
    , mSyncProvider(std::make_unique<HybridWorldSyncClient>())
    , mRuntimeWebSocket(std::make_unique<HybridWorldRuntimeWebSocketClient>())
{
}

HybridWorldController& HybridWorldController::instance()
{
    static HybridWorldController sInstance;
    return sInstance;
}

void HybridWorldController::setSceneProvider(std::unique_ptr<IWorldSceneProvider> provider)
{
    if (mState.getMode() != HybridModeState::Disabled)
    {
        exitHybridWorld();
    }
    if (mSceneProvider)
    {
        mSceneProvider->unloadScene();
    }
    mSceneProvider = provider ? std::move(provider) : std::make_unique<HybridWorldScene>();
}

void HybridWorldController::setLocomotionProvider(std::unique_ptr<ILocomotionProvider> provider)
{
    if (mState.getMode() != HybridModeState::Disabled)
    {
        exitHybridWorld();
    }
    mLocomotionProvider = provider ? std::move(provider) : std::make_unique<HybridWorldCharacterController>();
}

void HybridWorldController::setSyncProvider(std::unique_ptr<ISyncProvider> provider)
{
    if (mSyncProvider)
    {
        mSyncProvider->disconnect();
    }
    mSyncProvider = provider ? std::move(provider) : std::make_unique<HybridWorldSyncClient>();
}

bool HybridWorldController::enterHybridWorld(const std::string& scene_path,
                                             const std::string& self_avatar_id,
                                             const EntryContext& entry,
                                             std::string& out_error)
{
    HybridWorldSpaceTransform candidate_space(entry.sl_anchor, entry.world_to_sl_scale);
    if (!candidate_space.isValid())
    {
        out_error = "Invalid SL anchor transform or world scale";
        return false;
    }

    if (!mState.beginEnter())
    {
        out_error = "Cannot enter Hybrid World from current state";
        return false;
    }

    if (!mSceneProvider->loadScene(scene_path, mSettings.convert_gltf_y_up_to_z_up, out_error))
    {
        mState.fail(out_error);
        mInputRouter.setHybridModeActive(false);
        return false;
    }

    mSettings.scene_path = scene_path;
    HybridTransform resolved_spawn = entry.realm_spawn;
    float ground_z = resolved_spawn.position.z;
    auto* package_scene = dynamic_cast<HybridWorldScene*>(mSceneProvider.get());
    if (package_scene && package_scene->hasPackageGroundZ())
    {
        resolved_spawn.position = package_scene->getPackageSpawn();
        const float yaw = package_scene->getPackageSpawnYaw();
        resolved_spawn.rotation = {0.0f, 0.0f, std::sin(yaw * 0.5f), std::cos(yaw * 0.5f)};
        ground_z = package_scene->getPackageGroundZ();
    }
    HybridTransform spawn_in_sl;
    if (!candidate_space.realmToSL(resolved_spawn, spawn_in_sl))
    {
        mSceneProvider->unloadScene();
        mState.fail("Invalid InRealm spawn transform from scene package");
        out_error = "Invalid InRealm spawn transform from scene package";
        return false;
    }

    mSpaceTransform = candidate_space;
    mHasSpaceTransform = true;
    const HWQuat& q = resolved_spawn.rotation;
    const float spawn_yaw = std::atan2(2.0f * (q.w * q.z + q.x * q.y),
                                       1.0f - 2.0f * (q.y * q.y + q.z * q.z));
    const HWVec3& spawn_pos = resolved_spawn.position;
    mLocomotionProvider->reset(spawn_pos, spawn_yaw);
    if (auto* cc = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
    {
        cc->setGroundZ(ground_z);
        cc->setColliders(package_scene ? package_scene->getPackageColliders() : std::vector<AABBCollider>{});
        if (package_scene && package_scene->hasPackageHeightField())
            cc->setHeightField(package_scene->getPackageHeightField());
        else
            cc->clearHeightField();
    }
    const HybridTransform local_spawn_pose = mLocomotionProvider->getTransform();
    mState.setWorldPose(self_avatar_id, local_spawn_pose, true);
    HybridTransform presentation_spawn_pose;
    if (!mSpaceTransform.realmToSL(local_spawn_pose, presentation_spawn_pose))
    {
        mSceneProvider->unloadScene();
        mSpaceTransform = HybridWorldSpaceTransform();
        mHasSpaceTransform = false;
        mState.fail("Failed to map InRealm spawn into SL presentation coordinates");
        out_error = "Failed to map InRealm spawn into SL presentation coordinates";
        return false;
    }
    mState.setPresentationPose(self_avatar_id, presentation_spawn_pose);
    mCameraRig.reset(spawn_yaw);
    mCameraPose = mCameraRig.buildPose(local_spawn_pose);
    mHasCameraPose = true;
    mInputRouter.setHybridModeActive(true);

    if (!mState.completeEnter())
    {
        mSceneProvider->unloadScene();
        mInputRouter.setHybridModeActive(false);
        mSpaceTransform = HybridWorldSpaceTransform();
        mHasSpaceTransform = false;
        mState.fail("Failed to transition to Active state");
        out_error = "State transition failure";
        return false;
    }

#ifndef HYBRIDWORLD_STANDALONE
    // The native SL selection is not a HybridWorld selection. Clear it locally on entry.
    LLSelectMgr::getInstance()->clearSelections();
#endif

    if (isRuntimeApiConfigured() && mRuntimeAuthTokens.hasAccessToken() &&
        !mRuntimeSession.hasRuntimeBinding())
    {
        requestWorldEnter();
    }
    return true;
}

bool HybridWorldController::enterHybridWorld(const std::string& scene_path,
                                             const std::string& self_avatar_id,
                                             const HWVec3& spawn_pos,
                                             std::string& out_error)
{
    // Compatibility path: retain the historical spawn behavior, but do not
    // advertise a valid SL<->InRealm transform because this caller supplied
    // neither a distinct SL anchor nor an explicit realm-local spawn contract.
    if (!mState.beginEnter())
    {
        out_error = "Cannot enter Hybrid World from current state";
        return false;
    }

    if (!mSceneProvider->loadScene(scene_path, mSettings.convert_gltf_y_up_to_z_up, out_error))
    {
        mState.fail(out_error);
        mInputRouter.setHybridModeActive(false);
        return false;
    }

    mSettings.scene_path = scene_path;
    mSpaceTransform = HybridWorldSpaceTransform();
    mHasSpaceTransform = false;
    mLocomotionProvider->reset(spawn_pos, 0.0f);
    if (auto* cc = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
    {
        cc->setGroundZ(spawn_pos.z);
    }
    mState.setWorldPose(self_avatar_id, mLocomotionProvider->getTransform(), true);
    mInputRouter.setHybridModeActive(true);

    if (!mState.completeEnter())
    {
        mSceneProvider->unloadScene();
        mInputRouter.setHybridModeActive(false);
        mState.fail("Failed to transition to Active state");
        out_error = "State transition failure";
        return false;
    }

#ifndef HYBRIDWORLD_STANDALONE
    LLSelectMgr::getInstance()->clearSelections();
#endif
    if (isRuntimeApiConfigured() && mRuntimeAuthTokens.hasAccessToken() &&
        !mRuntimeSession.hasRuntimeBinding())
    {
        requestWorldEnter();
    }
    return true;
}

void HybridWorldController::exitHybridWorld()
{
    if (!mState.beginExit())
    {
        return;
    }

    mInputRouter.setHybridModeActive(false);
    if (mRuntimeSession.hasRuntimeBinding() && mRuntimeAuthTokens.hasAccessToken())
    {
        HWVec3 velocity{};
        if (auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
            velocity = character->getVelocity();
        const HybridTransform pose = mLocomotionProvider->getTransform();
        requestRuntimeCheckpoint(pose.position, pose.rotation, velocity, mLocomotionProvider->isGrounded());
    }
    requestWorldLeave();
    mSyncProvider->disconnect();
    disconnectRuntimeRealtime();
    mRuntimeEntitiesLoading = false;
    mRuntimeEntitySnapshotRetryAt = {};
    mPendingEntityEvents.clear();
    mOutgoingSeq = 0;
    mSceneProvider->unloadScene();
    mState.clearAvatars();
    mSpaceTransform = HybridWorldSpaceTransform();
    mHasSpaceTransform = false;
    mCameraRig.reset();
    mCameraPose = HybridWorldCameraPose{};
    mHasCameraPose = false;
    mState.completeExit();
}

void HybridWorldController::onTeleportOrRegionChange()
{
    if (mState.getMode() != HybridModeState::Disabled)
    {
        exitHybridWorld();
    }
}

void HybridWorldController::onSLDisconnect()
{
    mInputRouter.setHybridModeActive(false);
    if (mRuntimeSession.hasRuntimeBinding() && mRuntimeAuthTokens.hasAccessToken())
    {
        HWVec3 velocity{};
        if (auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
            velocity = character->getVelocity();
        const HybridTransform pose = mLocomotionProvider->getTransform();
        requestRuntimeCheckpoint(pose.position, pose.rotation, velocity, mLocomotionProvider->isGrounded());
    }
    requestWorldLeave();
    mSyncProvider->disconnect();
    disconnectRuntimeRealtime();
    mRuntimeEntitiesLoading = false;
    mRuntimeEntitySnapshotRetryAt = {};
    mPendingEntityEvents.clear();
    mOutgoingSeq = 0;
    mSceneProvider->unloadScene();
    mSpaceTransform = HybridWorldSpaceTransform();
    mHasSpaceTransform = false;
    mCameraRig.reset();
    mCameraPose = HybridWorldCameraPose{};
    mHasCameraPose = false;
    mState.resetToDisabled();
}

bool HybridWorldController::startSync(const std::string& host, uint16_t port)
{
    mOutgoingSeq = 0;
    return mSyncProvider->connectAsync(host, port);
}

void HybridWorldController::stopSync()
{
    mSyncProvider->disconnect();
}

void HybridWorldController::pollRemoteSyncStates(const std::string& self_avatar_id)
{
    auto packets = mSyncProvider->pollIncoming();
    for (const auto& pkt : packets)
    {
        if (pkt.avatar_instance_id == self_avatar_id || pkt.avatar_instance_id.empty())
        {
            continue;
        }
        if (pkt.type == "peer_remove")
        {
            mState.removeAvatar(pkt.avatar_instance_id);
            if (auto* scene = getHybridWorldScene()) scene->removeRemoteAvatarProxy(pkt.avatar_instance_id);
            continue;
        }
        AvatarWorldState existing;
        uint64_t last_seq = mState.getAvatarState(pkt.avatar_instance_id, existing) ? existing.last_sync_sequence : 0;
        std::string err;
        if (HybridWorldSyncProtocol::validatePacket(pkt, last_seq, err))
        {
            HybridTransform pose{pkt.position, pkt.rotation};
            mState.updateRemoteSyncPose(pkt.avatar_instance_id, pose, pkt.sequence, pkt.timestamp_ms);
            HybridTransform presentation_pose;
            if (mHasSpaceTransform && mSpaceTransform.realmToSL(pose, presentation_pose))
                mState.setPresentationPose(pkt.avatar_instance_id, presentation_pose);
        }
    }
}

void HybridWorldController::orbitCamera(float yaw_delta, float pitch_delta)
{
    if (!isActive()) return;
    mCameraRig.orbit(yaw_delta, pitch_delta);
}

void HybridWorldController::zoomCamera(float distance_delta)
{
    if (!isActive()) return;
    mCameraRig.zoom(distance_delta);
}

void HybridWorldController::setCameraMode(HybridWorldCameraMode mode)
{
    if (!isActive()) return;
    mCameraRig.setMode(mode);
}

void HybridWorldController::stepFrame(float dt_sec, const std::string& self_avatar_id)
{
    // Authentication and session requests continue while the user is in native SL.
    pollRuntimeApiResults();
    pollDeviceAuthorizationIfDue();

    const bool refresh_pending = std::any_of(
        mRuntimeRequestKinds.begin(), mRuntimeRequestKinds.end(),
        [](const auto& request) { return request.second == RuntimeRequestKind::RefreshToken; });
    if (!mRuntimeAuthTokens.hasAccessToken() && mRuntimeAuthTokens.hasRefreshToken() &&
        !refresh_pending && std::chrono::system_clock::now() >= mRuntimeTokenRefreshRetryAt)
    {
        refreshRuntimeAccessToken();
    }

    if (!isActive())
        return;

    if (mRuntimeRealtimeEverConnected && mRuntimeSession.hasRuntimeBinding() &&
        mRuntimeWebSocket && !mRuntimeWebSocket->isRunning() &&
        !mRuntimeWebSocket->isConnected() && !mRuntimeResumePending &&
        std::chrono::system_clock::now() >= mRuntimeResumeRetryAt)
    {
        if (requestWorldResume() == 0)
            mRuntimeResumeRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(5);
    }

    const HybridTransform pre_step_pose = mLocomotionProvider->getTransform();
    if (auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
        character->setMovementHeading(mCameraRig.getViewYaw(pre_step_pose));
    mLocomotionProvider->step(dt_sec, mInputRouter.getMovementInput());
    HybridTransform pose = mLocomotionProvider->getTransform();

    mCameraRig.setCollisionDistance(mCameraRig.getDesiredDistance());
    mCameraPose = mCameraRig.buildPose(pose);
    if (mCameraRig.getMode() == HybridWorldCameraMode::ThirdPerson)
    {
        const HWVec3 boom = mCameraPose.position - mCameraPose.focus;
        const float desired_distance = boom.length();
        HybridWorldScene* scene = getHybridWorldScene();
        if (scene && desired_distance > 0.001f)
        {
            HybridWorldRay ray;
            ray.origin = mCameraPose.focus;
            ray.direction = boom * (1.0f / desired_distance);
            HybridWorldRayHit hit;
            const float safe_distance = scene->raycast(ray, hit, desired_distance)
                ? std::max(0.0f, hit.distance - 0.20f)
                : desired_distance;
            mCameraRig.setCollisionDistance(safe_distance);
        }
        else
        {
            mCameraRig.setCollisionDistance(desired_distance);
        }
        mCameraPose = mCameraRig.buildPose(pose);
    }
    mHasCameraPose = true;
    mState.setWorldPose(self_avatar_id, pose, true);
    HybridTransform self_presentation_pose = pose;
    if (mHasSpaceTransform && mSpaceTransform.realmToSL(pose, self_presentation_pose))
        mState.setPresentationPose(self_avatar_id, self_presentation_pose);

    const std::uint64_t now_ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());

    if (mRuntimeSession.hasRuntimeBinding() && mRuntimeAuthTokens.hasAccessToken() &&
        (mRuntimeLastCheckpointMs == 0 || now_ms - mRuntimeLastCheckpointMs >= 5000))
    {
        HWVec3 velocity{};
        if (auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
            velocity = character->getVelocity();
        if (requestRuntimeCheckpoint(pose.position, pose.rotation, velocity,
                                     mLocomotionProvider->isGrounded()) != 0)
            mRuntimeLastCheckpointMs = now_ms;
    }

    pollRuntimeRealtime(self_avatar_id);

    // A failed terrain GET leaves its durable event at the head of the queue.
    // Retry that same sequence; never skip it or ACK past it.
    if (!mRuntimeTerrainChunkPending &&
        mRuntimeTerrainRetryAt != std::chrono::system_clock::time_point{} &&
        std::chrono::system_clock::now() >= mRuntimeTerrainRetryAt)
    {
        mRuntimeTerrainRetryAt = {};
        drainRuntimeEvents();
    }

    // ACK already-applied events before requesting more history. A failed ACK
    // never causes local event application to run a second time.
    if (mRuntimeSession.hasRuntimeBinding() && mRuntimeAuthTokens.hasAccessToken() &&
        !mRuntimeEventAckPending &&
        mRuntimeLocallyAppliedEventSequence > mRuntimeSession.last_applied_event_sequence &&
        std::chrono::system_clock::now() >= mRuntimeEventReplayRetryAt)
        acknowledgeRuntimeEvents(mRuntimeLocallyAppliedEventSequence);

    if (mRuntimeSnapshotRecoveryRequired && !mRuntimeSnapshotPending &&
        mRuntimeSession.hasRuntimeBinding() && mRuntimeAuthTokens.hasAccessToken() &&
        std::chrono::system_clock::now() >= mRuntimeSnapshotRetryAt)
        requestRuntimeSnapshot();

    // Replay the durable Runtime log independently of transient WebSocket delivery.
    if (mRuntimeSession.hasRuntimeBinding() && mRuntimeAuthTokens.hasAccessToken() &&
        !mRuntimeEventReplayBlocked && !mRuntimeEventReplayPending &&
        !mRuntimeTerrainChunkPending &&
        mRuntimeTerrainRetryAt == std::chrono::system_clock::time_point{} &&
        !mRuntimeEventAckPending &&
        mRuntimeLocallyAppliedEventSequence == mRuntimeSession.last_applied_event_sequence &&
        std::chrono::system_clock::now() >= mRuntimeEventReplayRetryAt)
        requestRuntimeEventReplay();

    if (!mRuntimeSession.hasRuntimeBinding() &&
        (!mRuntimeWebSocket || !mRuntimeWebSocket->isConnected()) &&
        mSyncProvider->isConnected())
    {
        pollRemoteSyncStates(self_avatar_id);
        SyncStatePacket pkt;
        pkt.protocol_version = 1;
        pkt.type = (mOutgoingSeq == 0) ? "join" : "state_update";
        pkt.world_id = mSettings.world_id;
        pkt.session_id = "sl_hybrid_sess";
        pkt.otherlife_user_id = self_avatar_id;
        pkt.avatar_instance_id = self_avatar_id;
        pkt.sequence = ++mOutgoingSeq;
        pkt.timestamp_ms = now_ms;
        pkt.position = pose.position;
        pkt.rotation = pose.rotation;
        pkt.motion_state = mLocomotionProvider->getMotionState();
        pkt.grounded = mLocomotionProvider->isGrounded();
        mSyncProvider->sendState(pkt);
    }

    // Remote poses are stored in InRealm coordinates; only the presentation
    // layer maps them back into the SL composite scene.
    mState.interpolateRemotePoses(now_ms, 100);
    for (const auto& avatar : mState.getAllAvatarStates())
    {
        if (avatar.avatar_id == self_avatar_id || !avatar.use_world_transform)
            continue;
        // Sessions without SL presence need a local, transient scene proxy.
        // It is rendered from InRealm coordinates and is not an editable object.
        if (!avatar.sl_presence_valid)
        {
            if (auto* scene = getHybridWorldScene())
                scene->updateRemoteAvatarProxy(avatar.avatar_id, avatar.presentation_transform,
                                               avatar.remote_motion_state, avatar.remote_grounded);
            continue;
        }
        HybridTransform presentation_pose = avatar.presentation_transform;
        if (mHasSpaceTransform &&
            mSpaceTransform.realmToSL(avatar.presentation_transform, presentation_pose))
            mState.setPresentationPose(avatar.avatar_id, presentation_pose);
    }
}

bool HybridWorldController::shouldRenderViewerObject(const ObjectOwnershipDescriptor& desc) const
{
    return HybridWorldRenderAdapter::shouldRenderObject(isActive(), mSettings, desc);
}

bool HybridWorldController::configureRuntimeApi(const std::string& https_origin)
{
    if (mSettings.api_base_url == https_origin && mRuntimeApi && mRuntimeApi->isConfigured())
    {
        return true;
    }

    if (mSettings.api_base_url != https_origin)
    {
        // Do not discard a live server session when changing Runtime origins.
        // Release it against the old API first; the caller can retry configuration.
        if (mRuntimeSession.hasRuntimeBinding())
        {
            requestWorldLeave();
            return false;
        }
        disconnectRuntimeRealtime();
        mRuntimeAuthTokens.clear();
        mRuntimeSession.clear();
        mRuntimeRequestKinds.clear();
        mRuntimeEntityRequestInstances.clear();
        mRuntimeEntitiesLoading = false;
        mRuntimeEntitySnapshotRetryAt = {};
        mPendingEntityEvents.clear();
        mRuntimeLeavePending = false;
        mRuntimeLeaveRequestPending = false;
        mRuntimeLeaveRetryAt = {};
    }
    if (mRuntimeApi)
    {
        mRuntimeApi->stop();
        mRuntimeApi.reset();
    }

    auto api = std::make_unique<HybridWorldRuntimeApi>(https_origin);
    if (!api->start())
    {
        mSettings.api_base_url.clear();
        return false;
    }

    mSettings.api_base_url = https_origin;
    mRuntimeApi = std::move(api);
    return true;
}

bool HybridWorldController::isRuntimeApiConfigured() const
{
    return mRuntimeApi && mRuntimeApi->isConfigured();
}

bool HybridWorldController::isRuntimeEntityEditingReady() const
{
    return isActive() && !mRuntimeLeavePending &&
           mRuntimeSession.hasRuntimeBinding() &&
           mRuntimeSession.world_id == mSettings.world_id &&
           mRuntimeSession.scene_package_id == mSettings.scene_package_id;
}

std::vector<HybridWorldRuntimeApi::Result> HybridWorldController::pollRuntimeApiResults()
{
    if (!mRuntimeApi)
    {
        return {};
    }

    auto results = mRuntimeApi->pollResults();
    for (const auto& result : results)
    {
        const auto it = mRuntimeRequestKinds.find(result.request_id);
        if (it == mRuntimeRequestKinds.end())
            continue;

        // applyRuntimeApiResult() and recovery paths may enqueue new requests,
        // which can rehash this unordered_map. Copy the kind and erase by key.
        const RuntimeRequestKind kind = it->second;
        const bool entity_request = kind == RuntimeRequestKind::ListEntities ||
                                    kind == RuntimeRequestKind::CreateEntity ||
                                    kind == RuntimeRequestKind::UpdateEntity ||
                                    kind == RuntimeRequestKind::DeleteEntity ||
                                    kind == RuntimeRequestKind::ReplayRuntimeEvents ||
                                    kind == RuntimeRequestKind::FetchRuntimeSnapshot ||
                                    kind == RuntimeRequestKind::FetchRuntimeTerrainChunk ||
                                    kind == RuntimeRequestKind::AcknowledgeRuntimeEvents;
        if (entity_request)
        {
            const auto context_it = mRuntimeEntityRequestInstances.find(result.request_id);
            const bool same_instance =
                context_it != mRuntimeEntityRequestInstances.end() &&
                context_it->second == mRuntimeSession.world_instance_id;
            if (!same_instance || !isRuntimeEntityEditingReady())
            {
                if (kind == RuntimeRequestKind::ListEntities && same_instance)
                    mRuntimeEntitiesLoading = false;
                if (kind == RuntimeRequestKind::ReplayRuntimeEvents)
                    mRuntimeEventReplayPending = false;
                if (kind == RuntimeRequestKind::FetchRuntimeSnapshot)
                {
                    mRuntimeSnapshotPending = false;
                    mRuntimeEntitiesLoading = false;
                }
                if (kind == RuntimeRequestKind::FetchRuntimeTerrainChunk)
                    mRuntimeTerrainChunkPending = false;
                if (kind == RuntimeRequestKind::AcknowledgeRuntimeEvents)
                    mRuntimeEventAckPending = false;
                mRuntimeEntityRequestInstances.erase(result.request_id);
                mRuntimeRequestKinds.erase(result.request_id);
                continue;
            }
            mRuntimeEntityRequestInstances.erase(context_it);
        }
        if (result.succeeded() || kind == RuntimeRequestKind::DeviceToken ||
            kind == RuntimeRequestKind::DeviceCode)
        {
            applyRuntimeApiResult(result, kind);
        }
        else if (kind == RuntimeRequestKind::FetchRuntimeSnapshot)
        {
            mRuntimeSnapshotPending = false;
            mRuntimeEntitiesLoading = false;
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
        }
        else if (kind == RuntimeRequestKind::FetchRuntimeTerrainChunk)
        {
            mRuntimeTerrainChunkPending = false;
            mRuntimeTerrainRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        else if (kind == RuntimeRequestKind::ReplayRuntimeEvents)
        {
            mRuntimeEventReplayPending = false;
            mRuntimeEventReplayRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        else if (kind == RuntimeRequestKind::AcknowledgeRuntimeEvents)
        {
            mRuntimeEventAckPending = false;
            mRuntimeEventReplayRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        else if (kind == RuntimeRequestKind::ResumeWorld)
        {
            mRuntimeResumePending = false;
            mRuntimeResumeRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        else if (kind == RuntimeRequestKind::LeaveWorld)
        {
            mRuntimeLeaveRequestPending = false;
            mRuntimeLeaveRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        else if (kind == RuntimeRequestKind::ListEntities)
        {
            mRuntimeEntitiesLoading = false;
            mRuntimeEntitySnapshotRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
            // The next successful full snapshot supersedes every event buffered
            // against this failed request. Replaying them could resurrect stale data.
            mPendingEntityEvents.clear();
        }
        else if (kind == RuntimeRequestKind::CreateEntity ||
                 kind == RuntimeRequestKind::UpdateEntity ||
                 kind == RuntimeRequestKind::DeleteEntity)
        {
            // The local transform/material preview may be optimistic. On any
            // rejection or transport failure, reconcile from the authoritative
            // snapshot rather than retaining divergent state.
            requestRuntimeEntityList();
        }
        else if (kind == RuntimeRequestKind::RefreshToken)
        {
            if (result.http_status == 400 || result.http_status == 401)
            {
                mRuntimeAuthTokens.clear();
                mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Expired;
                mDeviceAuthorization.error = "refresh_token_expired";
            }
            else
            {
                mRuntimeTokenRefreshRetryAt =
                    std::chrono::system_clock::now() + std::chrono::seconds(30);
            }
        }

        mRuntimeRequestKinds.erase(result.request_id);
    }

    // Leave is idempotent on the Runtime API. Retry it until the server confirms
    // release; a failed response must not strand a stale local session binding.
    if (mRuntimeLeavePending && !mRuntimeLeaveRequestPending &&
        mRuntimeApi && mRuntimeAuthTokens.hasAccessToken() &&
        isUuid(mRuntimeSession.session_id) &&
        std::chrono::system_clock::now() >= mRuntimeLeaveRetryAt)
    {
        requestWorldLeave();
    }

    // A failed/malformed snapshot must not leave optimistic local edits or stale
    // entities indefinitely. Retry with backoff while this Runtime session is active.
    if (mRuntimeEntitySnapshotRetryAt != std::chrono::system_clock::time_point{} &&
        std::chrono::system_clock::now() >= mRuntimeEntitySnapshotRetryAt &&
        !mRuntimeEntitiesLoading && isRuntimeEntityEditingReady())
    {
        requestRuntimeEntityList();
    }
    return results;
}

std::uint64_t HybridWorldController::trackRuntimeRequest(std::uint64_t request_id,
                                                          RuntimeRequestKind kind)
{
    if (request_id != 0)
    {
        mRuntimeRequestKinds.emplace(request_id, kind);
    }
    return request_id;
}

std::uint64_t HybridWorldController::trackRuntimeEntityRequest(
    std::uint64_t request_id, RuntimeRequestKind kind)
{
    if (request_id != 0)
    {
        trackRuntimeRequest(request_id, kind);
        mRuntimeEntityRequestInstances.emplace(request_id, mRuntimeSession.world_instance_id);
    }
    return request_id;
}

void HybridWorldController::applyRuntimeApiResult(const HybridWorldRuntimeApi::Result& result,
                                                   RuntimeRequestKind kind)
{
    if (kind == RuntimeRequestKind::RefreshToken)
    {
        mRuntimeTokenRefreshRetryAt =
            std::chrono::system_clock::now() + std::chrono::seconds(30);
    }

    if (kind == RuntimeRequestKind::ResumeWorld)
    {
        mRuntimeResumePending = false;
        mRuntimeResumeRetryAt =
            std::chrono::system_clock::now() + std::chrono::seconds(5);
    }

    if (kind == RuntimeRequestKind::LeaveWorld)
    {
        mRuntimeLeaveRequestPending = false;
        if (result.succeeded())
        {
            disconnectRuntimeRealtime();
            mRuntimeSession.clear();
            mRuntimeLeavePending = false;
            mRuntimeLeaveRetryAt = {};
            // If the user re-entered while the previous Leave was in flight,
            // create a fresh server session only after the old one is released.
            if (isActive() && mRuntimeAuthTokens.hasAccessToken())
            {
                requestWorldEnter();
            }
        }
        else
        {
            mRuntimeLeaveRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        return;
    }

    if (kind == RuntimeRequestKind::FetchRuntimeTerrainChunk)
    {
        mRuntimeTerrainChunkPending = false;
        boost::json::value response;
        try { response = boost::json::parse(result.body); }
        catch (const std::exception&)
        {
            mRuntimeEventReplayBlocked = true;
            return;
        }
        HybridWorldTerrainChunk chunk;
        std::string response_world_id;
        if (!response.is_object() ||
            !jsonString(response.as_object(), "world_id", response_world_id) ||
            response_world_id != mRuntimeSession.world_id ||
            !parseRuntimeTerrainChunk(response, chunk) ||
            chunk.chunk_x != mRuntimeTerrainPendingChunkX ||
            chunk.chunk_y != mRuntimeTerrainPendingChunkY ||
            chunk.version < mRuntimeTerrainExpectedVersion ||
            mRuntimeTerrainPendingSequence != mRuntimeLocallyAppliedEventSequence + 1)
        {
            mRuntimeEventReplayBlocked = true;
            return;
        }

        auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get());
        if (!character)
        {
            mRuntimeEventReplayBlocked = true;
            return;
        }
        const auto key = std::make_pair(chunk.chunk_x, chunk.chunk_y);
        const auto existing = character->runtimeTerrain().chunks().find(key);
        const bool already_current = existing != character->runtimeTerrain().chunks().end() &&
            existing->second.version >= chunk.version;
        if (!already_current && !character->upsertRuntimeTerrainChunk(chunk))
        {
            // A seam or geometry mismatch is authoritative-data corruption. Do
            // not move the durable cursor past a chunk the Viewer rejected.
            mRuntimeEventReplayBlocked = true;
            return;
        }

        mRuntimeLocallyAppliedEventSequence = mRuntimeTerrainPendingSequence;
        mPendingRuntimeEvents.erase(mRuntimeTerrainPendingSequence);
        mRuntimeTerrainPendingSequence = 0;
        mRuntimeTerrainExpectedVersion = 0;
        mRuntimeTerrainRetryAt = {};
        drainRuntimeEvents();
        if (mRuntimeLocallyAppliedEventSequence > mRuntimeSession.last_applied_event_sequence &&
            !mRuntimeEventAckPending)
            acknowledgeRuntimeEvents(mRuntimeLocallyAppliedEventSequence);
        return;
    }

    if (kind == RuntimeRequestKind::FetchRuntimeSnapshot)
    {
        mRuntimeSnapshotPending = false;
        mRuntimeEntitiesLoading = false;
        boost::json::value response;
        try { response = boost::json::parse(result.body); }
        catch (const std::exception&)
        {
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
            return;
        }
        if (!response.is_object())
        {
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
            return;
        }
        const auto& outer = response.as_object();
        std::int64_t through = 0, format = 0;
        std::string checksum, instance_id, raw_payload;
        if (!jsonInteger(outer, "through_sequence", through) || through < 0 ||
            static_cast<std::uint64_t>(through) < mRuntimeSnapshotExpectedThroughSequence ||
            !jsonInteger(outer, "snapshot_format_version", format) || format != 1 ||
            !jsonString(outer, "payload_sha256_wire", checksum) || checksum.size() != 64 ||
            !jsonString(outer, "world_instance_id", instance_id) ||
            instance_id != mRuntimeSession.world_instance_id ||
            !extractJsonObjectRaw(result.body, "snapshot_payload", raw_payload) ||
            sha256Hex(raw_payload) != checksum)
        {
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
            return;
        }

        boost::json::value parsed_payload;
        try { parsed_payload = boost::json::parse(raw_payload); }
        catch (const std::exception&)
        {
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
            return;
        }
        if (!parsed_payload.is_object())
        {
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
            return;
        }
        const auto& payload = parsed_payload.as_object();
        std::int64_t payload_through = 0, payload_format = 0;
        std::string payload_instance, payload_world;
        const auto entities_it = payload.find("entities");
        const auto terrain_it = payload.find("terrain_chunks");
        const auto audio_it = payload.find("room_audio");
        if (!jsonInteger(payload, "through_sequence", payload_through) ||
            payload_through != through ||
            !jsonInteger(payload, "format_version", payload_format) || payload_format != format ||
            !jsonString(payload, "world_instance_id", payload_instance) ||
            payload_instance != mRuntimeSession.world_instance_id ||
            !jsonString(payload, "world_id", payload_world) ||
            payload_world != mRuntimeSession.world_id ||
            entities_it == payload.end() || !entities_it->value().is_array() ||
            terrain_it == payload.end() || !terrain_it->value().is_array() ||
            (audio_it != payload.end() && !audio_it->value().is_null()))
        {
            // Room Audio restoration is still unsupported; do not ACK partial durable state.
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(30);
            return;
        }

        std::vector<HybridWorldTerrainChunk> terrain_chunks;
        terrain_chunks.reserve(terrain_it->value().as_array().size());
        for (const auto& item : terrain_it->value().as_array())
        {
            HybridWorldTerrainChunk chunk;
            if (!parseRuntimeTerrainChunk(item, chunk))
            {
                mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
                return;
            }
            terrain_chunks.push_back(std::move(chunk));
        }
        HybridWorldTerrainRuntime validated_terrain;
        if (!validated_terrain.replaceSnapshot(terrain_chunks))
        {
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
            return;
        }

        std::vector<HybridWorldObject> entities;
        entities.reserve(entities_it->value().as_array().size());
        for (const auto& item : entities_it->value().as_array())
        {
            HybridWorldObject entity;
            if (!item.is_object() || !parseRuntimeEntity(item.as_object(), entity))
            {
                mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
                return;
            }
            entities.push_back(std::move(entity));
        }

        auto* scene = getHybridWorldScene();
        auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get());
        if (!scene || !character || !scene->replaceEntitySnapshot(entities) ||
            !character->replaceRuntimeTerrainSnapshot(terrain_chunks))
        {
            mRuntimeSnapshotRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(10);
            return;
        }

        mPendingRuntimeEvents.clear();
        mRuntimeLocallyAppliedEventSequence = static_cast<std::uint64_t>(through);
        mRuntimeEventReplayBlocked = false;
        mRuntimeSnapshotRecoveryRequired = false;
        mRuntimeSnapshotExpectedThroughSequence = 0;
        mRuntimeSnapshotRetryAt = {};
        mRuntimeTerrainChunkPending = false;
        mRuntimeTerrainPendingSequence = 0;
        mRuntimeTerrainExpectedVersion = 0;
        mRuntimeTerrainRetryAt = {};
        std::vector<std::string> buffered;
        buffered.swap(mPendingEntityEvents);
        for (const auto& event_message : buffered)
            if (!enqueueRuntimeEvent(event_message)) break;
        drainRuntimeEvents();
        if (mRuntimeLocallyAppliedEventSequence > mRuntimeSession.last_applied_event_sequence)
            acknowledgeRuntimeEvents(mRuntimeLocallyAppliedEventSequence);
        else
            mRuntimeEventReplayRetryAt = std::chrono::system_clock::now();
        return;
    }

    if (kind == RuntimeRequestKind::ReplayRuntimeEvents)
    {
        mRuntimeEventReplayPending = false;
        boost::json::value replay;
        try { replay = boost::json::parse(result.body); }
        catch (const std::exception&)
        {
            mRuntimeEventReplayRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(5);
            return;
        }
        if (!replay.is_object())
        {
            mRuntimeEventReplayRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(5);
            return;
        }

        const auto& object = replay.as_object();
        const auto snapshot_required = object.find("snapshot_required");
        if (snapshot_required != object.end() && snapshot_required->value().is_bool() &&
            snapshot_required->value().as_bool())
        {
            const auto available = object.find("snapshot_available");
            const auto through_it = object.find("snapshot_through_sequence");
            std::int64_t snapshot_through = 0;
            if (through_it == object.end() ||
                !jsonInteger(object, "snapshot_through_sequence", snapshot_through) ||
                snapshot_through < 0)
            {
                mRuntimeEventReplayBlocked = true;
                return;
            }
            mRuntimeSnapshotExpectedThroughSequence = static_cast<std::uint64_t>(snapshot_through);
            mRuntimeSnapshotRecoveryRequired =
                available != object.end() && available->value().is_bool() &&
                available->value().as_bool();
            mRuntimeEventReplayBlocked = true;
            mRuntimeSnapshotRetryAt = mRuntimeSnapshotRecoveryRequired
                ? std::chrono::system_clock::now()
                : std::chrono::system_clock::time_point::max();
            if (mRuntimeSnapshotRecoveryRequired)
                requestRuntimeSnapshot();
            return;
        }

        const auto events_it = object.find("events");
        if (events_it == object.end() || !events_it->value().is_array())
        {
            mRuntimeEventReplayRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(5);
            return;
        }

        for (const auto& item : events_it->value().as_array())
        {
            if (!item.is_object())
            {
                mRuntimeEventReplayBlocked = true;
                return;
            }
            const auto& event = item.as_object();
            std::int64_t sequence = 0;
            std::string event_type;
            std::string entity_id;
            if (!jsonInteger(event, "sequence", sequence) || sequence <= 0 ||
                !jsonString(event, "event_type", event_type))
            {
                mRuntimeEventReplayBlocked = true;
                return;
            }

            const auto payload_it = event.find("payload");
            if (payload_it == event.end() || !payload_it->value().is_object())
            {
                mRuntimeEventReplayBlocked = true;
                return;
            }

            boost::json::object envelope;
            envelope["protocol_version"] = 1;
            envelope["type"] = event_type;
            envelope["world_instance_id"] = mRuntimeSession.world_instance_id;
            envelope["sequence"] = sequence;
            if (jsonString(event, "entity_id", entity_id) && !entity_id.empty())
                envelope["entity_id"] = entity_id;
            envelope["payload"] = payload_it->value();

            // HTTP replay and WebSocket delivery share one de-duplicating,
            // sequence-ordered queue. A gap waits for the missing sequence.
            if (!enqueueRuntimeEvent(boost::json::serialize(envelope)))
                return;
        }

        const auto more_it = object.find("has_more");
        mRuntimeReplayHasMore = more_it != object.end() &&
            more_it->value().is_bool() && more_it->value().as_bool();
        drainRuntimeEvents();
        if (mRuntimeLocallyAppliedEventSequence > mRuntimeSession.last_applied_event_sequence)
        {
            if (acknowledgeRuntimeEvents(mRuntimeLocallyAppliedEventSequence) == 0)
                mRuntimeEventReplayRetryAt =
                    std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        else
        {
            mRuntimeEventReplayRetryAt = std::chrono::system_clock::now() +
                (mRuntimeReplayHasMore ? std::chrono::milliseconds(100) : std::chrono::seconds(2));
        }
        return;
    }

    if (kind == RuntimeRequestKind::AcknowledgeRuntimeEvents)
    {
        mRuntimeEventAckPending = false;
        if (result.succeeded() && mPendingRuntimeAckSequence >
            mRuntimeSession.last_applied_event_sequence &&
            mPendingRuntimeAckSequence <= mRuntimeLocallyAppliedEventSequence)
        {
            mRuntimeSession.last_applied_event_sequence = mPendingRuntimeAckSequence;
            for (auto it = mPendingRuntimeEvents.begin(); it != mPendingRuntimeEvents.end() &&
                 it->first <= mRuntimeSession.last_applied_event_sequence; )
                it = mPendingRuntimeEvents.erase(it);
            mPendingRuntimeAckSequence = 0;
            mRuntimeEventReplayRetryAt = std::chrono::system_clock::now() +
                (mRuntimeReplayHasMore ? std::chrono::milliseconds(100) : std::chrono::seconds(2));
        }
        else
        {
            // Keep the pending sequence for stepFrame() to retry the ACK.
            mRuntimeEventReplayRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        return;
    }

    if (kind == RuntimeRequestKind::ListEntities)
    {
        boost::json::value list_response;
        try { list_response = boost::json::parse(result.body); }
        catch (const std::exception&)
        {
            mRuntimeEntitiesLoading = false;
            mRuntimeEntitySnapshotRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
            mPendingEntityEvents.clear();
            return;
        }
        if (!list_response.is_object())
        {
            mRuntimeEntitiesLoading = false;
            mRuntimeEntitySnapshotRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
            mPendingEntityEvents.clear();
            return;
        }
        const auto items_it = list_response.as_object().find("items");
        if (items_it == list_response.as_object().end() || !items_it->value().is_array())
        {
            mRuntimeEntitiesLoading = false;
            mRuntimeEntitySnapshotRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
            mPendingEntityEvents.clear();
            return;
        }
        std::vector<HybridWorldObject> snapshot;
        snapshot.reserve(items_it->value().as_array().size());
        bool valid_snapshot = true;
        for (const auto& item : items_it->value().as_array())
        {
            HybridWorldObject entity;
            if (!item.is_object() || !parseRuntimeEntity(item.as_object(), entity))
            {
                valid_snapshot = false;
                break;
            }
            snapshot.push_back(std::move(entity));
        }
        bool snapshot_applied = false;
        if (valid_snapshot)
        {
            if (auto* scene = getHybridWorldScene())
                snapshot_applied = scene->replaceEntitySnapshot(snapshot);
        }
#ifndef HYBRIDWORLD_STANDALONE
        else
        {
            LL_WARNS("HybridWorld") << "Rejected malformed InRealm entity snapshot; "
                                      "retaining the previous scene registry" << LL_ENDL;
        }
#endif
        mRuntimeEntitiesLoading = false;
        mRuntimeEntitySnapshotRetryAt = snapshot_applied
            ? std::chrono::system_clock::time_point{}
            : std::chrono::system_clock::now() + std::chrono::seconds(5);
        if (snapshot_applied && !mRuntimeEventReplayBlocked)
        {
            std::vector<std::string> pending;
            pending.swap(mPendingEntityEvents);
            for (const auto& event_message : pending)
                if (!enqueueRuntimeEvent(event_message)) break;
            drainRuntimeEvents();
        }
        else
        {
            mPendingEntityEvents.clear();
        }
        return;
    }

    if (kind == RuntimeRequestKind::CreateEntity ||
        kind == RuntimeRequestKind::UpdateEntity ||
        kind == RuntimeRequestKind::DeleteEntity)
    {
        boost::json::value mutation_response;
        try { mutation_response = boost::json::parse(result.body); }
        catch (const std::exception&) { requestRuntimeEntityList(); return; }
        if (!mutation_response.is_object())
        {
            requestRuntimeEntityList();
            return;
        }
        const auto entity_it = mutation_response.as_object().find("entity");
        if (entity_it == mutation_response.as_object().end() || !entity_it->value().is_object())
        {
            requestRuntimeEntityList();
            return;
        }
        const auto& entity_json = entity_it->value().as_object();
        std::string entity_id;
        std::int64_t revision = 0;
        if (kind == RuntimeRequestKind::DeleteEntity)
        {
            if (jsonString(entity_json, "id", entity_id) &&
                jsonInteger(entity_json, "revision", revision) && revision > 0)
            {
                if (auto* scene = getHybridWorldScene())
                    scene->applyEntityDeletion(entity_id, static_cast<std::uint64_t>(revision));
            }
            else
            {
                requestRuntimeEntityList();
            }
        }
        else
        {
            HybridWorldObject entity;
            if (parseRuntimeEntity(entity_json, entity))
            {
                if (auto* scene = getHybridWorldScene())
                {
                    scene->upsertEntity(entity);
                    if (kind == RuntimeRequestKind::CreateEntity)
                        scene->selectObject(entity.id);
                }
            }
            else
            {
                requestRuntimeEntityList();
            }
        }
        return;
    }

    boost::json::value parsed;
    try
    {
        parsed = boost::json::parse(result.body);
    }
    catch (const std::exception&)
    {
        return;
    }
    if (!parsed.is_object())
    {
        return;
    }
    const auto& object = parsed.as_object();

    if (kind == RuntimeRequestKind::DeviceCode)
    {
        std::string device_code;
        std::string user_code;
        std::string verification_uri;
        std::int64_t expires_in = 0;
        std::int64_t interval = 0;
        std::string expected_verification_prefix = mSettings.api_base_url;
        while (!expected_verification_prefix.empty() && expected_verification_prefix.back() == '/')
        {
            expected_verification_prefix.pop_back();
        }
        expected_verification_prefix += "/api/v1/auth/device/verify/";
        if (!jsonString(object, "device_code", device_code) ||
            !jsonString(object, "user_code", user_code) ||
            !jsonString(object, "verification_uri", verification_uri) ||
            verification_uri.compare(0, expected_verification_prefix.size(), expected_verification_prefix) != 0 ||
            verification_uri.find_first_of("?#") != std::string::npos ||
            !jsonInteger(object, "expires_in", expires_in) || expires_in <= 0 ||
            !jsonInteger(object, "interval", interval) || interval < 5 || interval > 1800)
        {
            mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Failed;
            mDeviceAuthorization.error = "invalid_device_authorization_response";
            return;
        }

        mDeviceAuthorization.clear();
        mDeviceAuthorization.device_code = std::move(device_code);
        mDeviceAuthorization.user_code = std::move(user_code);
        mDeviceAuthorization.verification_uri = std::move(verification_uri);
        mDeviceAuthorization.expires_at =
            std::chrono::system_clock::now() + std::chrono::seconds(expires_in);
        mDeviceAuthorization.poll_interval_seconds = static_cast<int>(interval);
        mDeviceAuthorization.next_poll_at =
            std::chrono::system_clock::now() + std::chrono::seconds(interval);
        mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Pending;

#ifndef HYBRIDWORLD_STANDALONE
        LLSD notification;
        notification["MESSAGE"] =
            "To sign in to InRealm, complete the authorization in your browser. "
            "Enter this one-time code: " + mDeviceAuthorization.user_code +
            "\\nThe code expires in " + std::to_string(expires_in / 60) + " minutes.";
        LLNotificationsUtil::add("GenericAlert", notification);
        LLWeb::loadURLExternal(mDeviceAuthorization.verification_uri);
#endif
        return;
    }

    if (kind == RuntimeRequestKind::DeviceToken && !result.succeeded())
    {
        std::string oauth_error;
        if (!jsonString(object, "error", oauth_error))
        {
            mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Failed;
            mDeviceAuthorization.error = "invalid_device_token_error";
            return;
        }

        mDeviceAuthorization.error = oauth_error;
        const auto now = std::chrono::system_clock::now();
        if (oauth_error == "authorization_pending")
        {
            mDeviceAuthorization.next_poll_at =
                now + std::chrono::seconds(mDeviceAuthorization.poll_interval_seconds);
        }
        else if (oauth_error == "slow_down")
        {
            mDeviceAuthorization.poll_interval_seconds =
                std::min(1800, mDeviceAuthorization.poll_interval_seconds + 5);
            mDeviceAuthorization.next_poll_at =
                now + std::chrono::seconds(mDeviceAuthorization.poll_interval_seconds);
        }
        else if (oauth_error == "access_denied")
        {
            mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Denied;
        }
        else if (oauth_error == "expired_token" || oauth_error == "invalid_grant")
        {
            mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Expired;
        }
        else
        {
            mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Failed;
        }
#ifndef HYBRIDWORLD_STANDALONE
        if (mDeviceAuthorization.status != HybridWorldDeviceAuthorizationStatus::Pending)
        {
            LLSD notification;
            notification["MESSAGE"] = "InRealm device authorization ended: " + oauth_error;
            LLNotificationsUtil::add("GenericAlert", notification);
        }
#endif
        return;
    }

    if (kind == RuntimeRequestKind::DeviceToken || kind == RuntimeRequestKind::RefreshToken)
    {
        std::string access_token;
        std::string refresh_token;
        std::string token_type;
        if (!jsonString(object, "access_token", access_token) ||
            !jsonString(object, "refresh_token", refresh_token) ||
            !jsonString(object, "token_type", token_type) || token_type != "Bearer")
        {
            return;
        }

        std::chrono::system_clock::time_point access_expiry;
        std::chrono::system_clock::time_point refresh_expiry;
        if (kind == RuntimeRequestKind::DeviceToken)
        {
            std::int64_t expires_in = 0;
            if (!jsonInteger(object, "expires_in", expires_in) || expires_in <= 0 ||
                !jsonDateTime(object, "refresh_expires_at", refresh_expiry))
            {
                return;
            }
            access_expiry = std::chrono::system_clock::now() + std::chrono::seconds(expires_in);
        }
        else if (!jsonDateTime(object, "expires_at", access_expiry) ||
                 !jsonDateTime(object, "refresh_expires_at", refresh_expiry))
        {
            return;
        }

        mRuntimeAuthTokens.access_token = std::move(access_token);
        mRuntimeAuthTokens.refresh_token = std::move(refresh_token);
        mRuntimeAuthTokens.access_expires_at = access_expiry;
        mRuntimeAuthTokens.refresh_expires_at = refresh_expiry;
        if (kind == RuntimeRequestKind::RefreshToken)
        {
            mRuntimeTokenRefreshRetryAt = {};
            mRuntimeResumeRetryAt = {};
        }
        if (kind == RuntimeRequestKind::DeviceToken)
        {
            mDeviceAuthorization.device_code.clear();
            mDeviceAuthorization.status = HybridWorldDeviceAuthorizationStatus::Authorized;
            mDeviceAuthorization.error.clear();
#ifndef HYBRIDWORLD_STANDALONE
            LLSD notification;
            notification["MESSAGE"] = "InRealm sign-in completed successfully.";
            LLNotificationsUtil::add("GenericAlert", notification);
#endif
            if (isActive() && !mRuntimeSession.hasRuntimeBinding())
            {
                requestWorldEnter();
            }
        }
        return;
    }

    if (kind == RuntimeRequestKind::EnterWorld || kind == RuntimeRequestKind::ResumeWorld)
    {
        std::string instance_id;
        std::string session_id;
        std::string ticket;
        std::string realtime_path;
        std::int64_t runtime_epoch = 0;
        std::int64_t last_ack_server_sequence = 0;
        std::chrono::system_clock::time_point ticket_expiry;
        if (!jsonString(object, "world_instance_id", instance_id) ||
            !jsonString(object, "session_id", session_id) ||
            !jsonString(object, "ws_ticket", ticket) ||
            !jsonString(object, "realtime_path", realtime_path) ||
            !jsonInteger(object, "runtime_epoch", runtime_epoch) ||
            (kind == RuntimeRequestKind::ResumeWorld &&
             (!jsonInteger(object, "last_ack_server_sequence", last_ack_server_sequence) ||
              last_ack_server_sequence < 0)) ||
            !jsonDateTime(object, "ws_ticket_expires_at", ticket_expiry))
        {
            return;
        }

        if (kind == RuntimeRequestKind::EnterWorld)
        {
            mRuntimeSession.last_applied_event_sequence = 0;
            mRuntimeLocallyAppliedEventSequence = 0;
            mPendingRuntimeEvents.clear();
            mPendingEntityEvents.clear();
            mRuntimeEventReplayPending = false;
            mRuntimeEventAckPending = false;
            mRuntimeEventReplayBlocked = false;
            mRuntimeSnapshotRecoveryRequired = false;
            mRuntimeSnapshotExpectedThroughSequence = 0;
            mRuntimeSnapshotPending = false;
            mRuntimeSnapshotRetryAt = {};
            mRuntimeTerrainChunkPending = false;
            mRuntimeTerrainPendingSequence = 0;
            mRuntimeTerrainExpectedVersion = 0;
            mRuntimeTerrainRetryAt = {};
            mRuntimeReplayHasMore = false;
            mPendingRuntimeAckSequence = 0;
            mRuntimeEventReplayRetryAt = {};
            mRuntimeSession.world_id = mSettings.world_id;
            mRuntimeSession.scene_package_id = mSettings.scene_package_id;
            mRuntimeSession.room_key = mSettings.room_key;
        }
        mRuntimeSession.world_instance_id = std::move(instance_id);
        mRuntimeSession.session_id = std::move(session_id);
        mRuntimeSession.runtime_epoch = runtime_epoch;
        if (kind == RuntimeRequestKind::ResumeWorld)
        {
            // The server ACK cursor is authoritative after process restart.
            // Never trust a stale in-memory cursor over the durable session row.
            mRuntimeSession.last_applied_event_sequence =
                static_cast<std::uint64_t>(last_ack_server_sequence);
            mRuntimeLocallyAppliedEventSequence = mRuntimeSession.last_applied_event_sequence;
            mPendingRuntimeEvents.clear();
            mPendingEntityEvents.clear();
            mRuntimeEventReplayPending = false;
            mRuntimeEventAckPending = false;
            mPendingRuntimeAckSequence = 0;
            mRuntimeEventReplayBlocked = false;
            mRuntimeSnapshotRecoveryRequired = false;
            mRuntimeSnapshotPending = false;
            mRuntimeSnapshotRetryAt = {};
            mRuntimeTerrainChunkPending = false;
            mRuntimeTerrainPendingSequence = 0;
            mRuntimeTerrainExpectedVersion = 0;
            mRuntimeTerrainRetryAt = {};
        }
        mRuntimeSession.ws_ticket = std::move(ticket);
        mRuntimeSession.ws_ticket_expires_at = ticket_expiry;
        mRuntimeSession.realtime_path = std::move(realtime_path);
        mRuntimeSession.checkpoint = {};

        const auto checkpoint = object.find("checkpoint");
        if (checkpoint != object.end() && checkpoint->value().is_object())
        {
            parseCheckpoint(checkpoint->value().as_object(), mRuntimeSession.checkpoint);
        }
        // The user may leave while the asynchronous Enter/Resume request is in
        // flight. Never establish a realtime session after the local scene has
        // already exited; explicitly release the server-side session instead.
        if (!isActive())
        {
            requestWorldLeave();
            return;
        }

        if (kind == RuntimeRequestKind::ResumeWorld && mRuntimeSession.checkpoint.available)
        {
            const auto& saved = mRuntimeSession.checkpoint;
            if (auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
            {
                character->restoreCheckpoint(
                    HybridTransform{saved.position, saved.rotation}, saved.velocity, saved.grounded);
            }
            else
            {
                const HWQuat& q = saved.rotation;
                const float yaw = std::atan2(
                    2.0f * (q.w * q.z + q.x * q.y),
                    1.0f - 2.0f * (q.y * q.y + q.z * q.z));
                mLocomotionProvider->reset(saved.position, yaw);
            }
        }
        if (connectRuntimeRealtime())
        {
            mRuntimeResumeRetryAt = {};
        }
        else if (kind == RuntimeRequestKind::ResumeWorld)
        {
            mRuntimeResumeRetryAt =
                std::chrono::system_clock::now() + std::chrono::seconds(5);
        }
        // Fetch the authoritative object set after every enter/resume. Realtime
        // entity events are buffered until this snapshot has been applied.
        requestRuntimeEntityList();
    }
}

std::uint64_t HybridWorldController::requestDeviceAuthorization()
{
    if (!mRuntimeApi || mSettings.device_client_id.empty())
    {
        return 0;
    }
    mDeviceAuthorization.clear();
    return trackRuntimeRequest(mRuntimeApi->postForm(
        "/api/v1/auth/device/code",
        "client_id=" + formEncode(mSettings.device_client_id)), RuntimeRequestKind::DeviceCode);
}

std::uint64_t HybridWorldController::pollDeviceAuthorization(const std::string& device_code)
{
    const auto now = std::chrono::system_clock::now();
    if (!mRuntimeApi || device_code.empty() || mSettings.device_client_id.empty() ||
        device_code != mDeviceAuthorization.device_code || !mDeviceAuthorization.canPoll(now))
    {
        return 0;
    }

    const std::string body =
        "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code" +
        std::string("&device_code=") + formEncode(device_code) +
        "&client_id=" + formEncode(mSettings.device_client_id);
    const std::uint64_t request_id = mRuntimeApi->postForm("/api/v1/auth/device/token", body);
    if (request_id != 0)
    {
        mDeviceAuthorization.next_poll_at =
            now + std::chrono::seconds(mDeviceAuthorization.poll_interval_seconds);
    }
    return trackRuntimeRequest(request_id, RuntimeRequestKind::DeviceToken);
}

std::uint64_t HybridWorldController::pollDeviceAuthorizationIfDue()
{
    if (!mDeviceAuthorization.canPoll())
    {
        return 0;
    }
    return pollDeviceAuthorization(mDeviceAuthorization.device_code);
}

std::uint64_t HybridWorldController::refreshRuntimeAccessToken()
{
    if (!mRuntimeApi || mRuntimeAuthTokens.refresh_token.empty())
    {
        return 0;
    }

    const std::string body =
        "{\"refresh_token\":\"" + jsonEscape(mRuntimeAuthTokens.refresh_token) + "\"}";
    return trackRuntimeRequest(mRuntimeApi->postJson("/api/v1/auth/refresh", body), RuntimeRequestKind::RefreshToken);
}

std::uint64_t HybridWorldController::requestWorldEnter()
{
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isUuid(mSettings.world_id) || !isUuid(mSettings.scene_package_id) ||
        !isValidRoomKey(mSettings.room_key))
    {
        return 0;
    }

    std::ostringstream body;
    body << "{"
         << "\"scene_package_id\":\"" << jsonEscape(mSettings.scene_package_id) << "\","
         << "\"room_key\":\"" << jsonEscape(mSettings.room_key) << "\","
         << "\"client_build\":\"sl-hybrid-viewer\","
         << "\"protocol_version\":1"
         << "}";
    return trackRuntimeRequest(mRuntimeApi->postJson(
        "/api/v1/worlds/" + mSettings.world_id + "/enter",
        body.str(),
        mRuntimeAuthTokens.access_token), RuntimeRequestKind::EnterWorld);
}

std::uint64_t HybridWorldController::requestRuntimeCheckpoint(const HWVec3& position,
                                                               const HWQuat& rotation,
                                                               const HWVec3& velocity,
                                                               bool grounded)
{
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isUuid(mRuntimeSession.session_id) ||
        !validCheckpointValues(position, rotation, velocity))
    {
        return 0;
    }

    std::ostringstream body;
    body << std::setprecision(9)
         << "{"
         << "\"position\":[" << position.x << "," << position.y << "," << position.z << "],"
         << "\"rotation\":[" << rotation.x << "," << rotation.y << "," << rotation.z << "," << rotation.w << "],"
         << "\"velocity\":[" << velocity.x << "," << velocity.y << "," << velocity.z << "],"
         << "\"grounded\":" << (grounded ? "true" : "false")
         << "}";
    return trackRuntimeRequest(mRuntimeApi->postJson(
        "/api/v1/world-sessions/" + mRuntimeSession.session_id + "/checkpoint",
        body.str(),
        mRuntimeAuthTokens.access_token), RuntimeRequestKind::Checkpoint);
}

std::uint64_t HybridWorldController::requestWorldResume()
{
    if (mRuntimeResumePending || !mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isUuid(mRuntimeSession.session_id))
    {
        return 0;
    }

    const std::uint64_t request_id = mRuntimeApi->postJson(
        "/api/v1/world-sessions/" + mRuntimeSession.session_id + "/resume",
        "{}",
        mRuntimeAuthTokens.access_token);
    if (request_id != 0)
    {
        mRuntimeResumePending = true;
        trackRuntimeRequest(request_id, RuntimeRequestKind::ResumeWorld);
    }
    return request_id;
}

std::uint64_t HybridWorldController::requestWorldLeave()
{
    disconnectRuntimeRealtime();
    if (mRuntimeLeaveRequestPending)
    {
        return 0;
    }
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isUuid(mRuntimeSession.session_id))
    {
        return 0;
    }

    mRuntimeLeavePending = true;
    const std::uint64_t request_id = trackRuntimeRequest(mRuntimeApi->postJson(
        "/api/v1/sessions/" + mRuntimeSession.session_id + "/leave",
        "{}",
        mRuntimeAuthTokens.access_token), RuntimeRequestKind::LeaveWorld);
    if (request_id != 0)
    {
        mRuntimeLeaveRequestPending = true;
    }
    else
    {
        mRuntimeLeaveRetryAt =
            std::chrono::system_clock::now() + std::chrono::seconds(5);
    }
    return request_id;
}

std::uint64_t HybridWorldController::requestRuntimeEntityList()
{
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isRuntimeEntityEditingReady() || !isUuid(mRuntimeSession.world_instance_id))
    {
        return 0;
    }
    mRuntimeEntitiesLoading = true;
    const std::uint64_t request_id = mRuntimeApi->getJson(
        "/api/v1/instances/" + mRuntimeSession.world_instance_id + "/entities",
        mRuntimeAuthTokens.access_token);
    if (request_id == 0)
    {
        mRuntimeEntitiesLoading = false;
        mRuntimeEntitySnapshotRetryAt =
            std::chrono::system_clock::now() + std::chrono::seconds(5);
        return 0;
    }
    mRuntimeEntitySnapshotRetryAt = {};
    return trackRuntimeEntityRequest(request_id, RuntimeRequestKind::ListEntities);
}

std::uint64_t HybridWorldController::requestRuntimeEventReplay()
{
    if (mRuntimeEventReplayPending || mRuntimeEventAckPending ||
        mRuntimeEventReplayBlocked || !mRuntimeApi ||
        !mRuntimeAuthTokens.hasAccessToken() || !isUuid(mRuntimeSession.session_id))
        return 0;

    const std::string path =
        "/api/v1/world-sessions/" + mRuntimeSession.session_id +
        "/events?after_sequence=" +
        std::to_string(mRuntimeSession.last_applied_event_sequence) + "&limit=100";
    const std::uint64_t request_id =
        mRuntimeApi->getJson(path, mRuntimeAuthTokens.access_token);
    if (request_id != 0)
    {
        mRuntimeEventReplayPending = true;
        trackRuntimeEntityRequest(request_id, RuntimeRequestKind::ReplayRuntimeEvents);
    }
    return request_id;
}

std::uint64_t HybridWorldController::requestRuntimeSnapshot()
{
    if (mRuntimeSnapshotPending || !mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isUuid(mRuntimeSession.session_id) || !mRuntimeSnapshotRecoveryRequired)
        return 0;
    const std::uint64_t request_id = mRuntimeApi->getJson(
        "/api/v1/world-sessions/" + mRuntimeSession.session_id + "/snapshot",
        mRuntimeAuthTokens.access_token);
    if (request_id != 0)
    {
        mRuntimeSnapshotPending = true;
        mRuntimeEntitiesLoading = true;
        trackRuntimeEntityRequest(request_id, RuntimeRequestKind::FetchRuntimeSnapshot);
    }
    return request_id;
}

std::uint64_t HybridWorldController::acknowledgeRuntimeEvents(std::uint64_t sequence)
{
    if (mRuntimeEventAckPending || !mRuntimeApi ||
        !mRuntimeAuthTokens.hasAccessToken() || !isUuid(mRuntimeSession.session_id) ||
        sequence <= mRuntimeSession.last_applied_event_sequence)
        return 0;

    const std::string body = "{\"sequence\":" + std::to_string(sequence) + "}";
    const std::uint64_t request_id = mRuntimeApi->postJson(
        "/api/v1/world-sessions/" + mRuntimeSession.session_id + "/ack",
        body, mRuntimeAuthTokens.access_token);
    if (request_id != 0)
    {
        mPendingRuntimeAckSequence = sequence;
        mRuntimeEventAckPending = true;
        trackRuntimeEntityRequest(request_id, RuntimeRequestKind::AcknowledgeRuntimeEvents);
    }
    return request_id;
}

std::uint64_t HybridWorldController::requestCreateEntity(const HybridWorldObject& object)
{
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isRuntimeEntityEditingReady() || !isUuid(mRuntimeSession.world_instance_id) ||
        !isValidHybridWorldObjectTransform(object.transform))
    {
        return 0;
    }

    std::ostringstream body;
    body << "{\"entity_type\":\""
         << (object.kind == HybridWorldObjectKind::GltfInstance ? "gltf_instance" : "primitive")
         << "\",\"transform\":" << entityTransformJson(object.transform)
         << ",\"components\":{";
    if (object.kind == HybridWorldObjectKind::GltfInstance)
    {
        if (!isApprovedHybridWorldAssetUri(object.asset_uri)) return 0;
        body << "\"asset_uri\":\"" << jsonEscape(object.asset_uri) << "\"";
    }
    else
    {
        body << "\"primitive_shape\":\"" << primitiveShapeName(object.primitive_shape) << "\"";
    }
    body << "}}";
    return trackRuntimeEntityRequest(mRuntimeApi->postJson(
        "/api/v1/instances/" + mRuntimeSession.world_instance_id + "/entities",
        body.str(), mRuntimeAuthTokens.access_token), RuntimeRequestKind::CreateEntity);
}

std::uint64_t HybridWorldController::requestUpdateEntityTransform(
    const std::string& entity_id, std::uint64_t base_revision,
    const HybridWorldObjectTransform& transform)
{
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isRuntimeEntityEditingReady() || !isUuid(mRuntimeSession.world_instance_id) || !isUuid(entity_id) ||
        base_revision == 0 || !isValidHybridWorldObjectTransform(transform))
    {
        return 0;
    }
    std::ostringstream body;
    body << "{\"base_revision\":" << base_revision
         << ",\"transform\":" << entityTransformJson(transform) << "}";
    return trackRuntimeEntityRequest(mRuntimeApi->patchJson(
        "/api/v1/instances/" + mRuntimeSession.world_instance_id + "/entities/" + entity_id,
        body.str(), mRuntimeAuthTokens.access_token), RuntimeRequestKind::UpdateEntity);
}

std::uint64_t HybridWorldController::requestUpdateEntityMaterial(
    const HybridWorldObject& object, std::uint64_t base_revision,
    const HybridWorldMaterial& material)
{
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isRuntimeEntityEditingReady() || !isUuid(mRuntimeSession.world_instance_id) || !isUuid(object.id) ||
        base_revision == 0 || !isValidHybridWorldMaterial(material))
    {
        return 0;
    }

    std::ostringstream body;
    body << std::setprecision(9)
         << "{\"base_revision\":" << base_revision << ",\"components\":{";
    if (object.kind == HybridWorldObjectKind::GltfInstance)
    {
        if (!isApprovedHybridWorldAssetUri(object.asset_uri)) return 0;
        body << "\"asset_uri\":\"" << jsonEscape(object.asset_uri) << "\",";
    }
    else
    {
        body << "\"primitive_shape\":\"" << primitiveShapeName(object.primitive_shape) << "\",";
    }
    const char* alpha_mode = material.alpha_mode == HybridWorldAlphaMode::Mask ? "mask" :
                             material.alpha_mode == HybridWorldAlphaMode::Blend ? "blend" : "opaque";
    body << "\"material\":{\"base_color\":["
         << material.base_color[0] << "," << material.base_color[1] << ","
         << material.base_color[2] << "," << material.base_color[3] << "],"
         << "\"metallic_factor\":" << material.metallic_factor << ","
         << "\"roughness_factor\":" << material.roughness_factor << ","
         << "\"alpha_mode\":\"" << alpha_mode << "\","
         << "\"alpha_cutoff\":" << material.alpha_cutoff << ","
         << "\"base_color_texture_uri\":\""
         << jsonEscape(material.base_color_texture_uri) << "\"}}";
    return trackRuntimeEntityRequest(mRuntimeApi->patchJson(
        "/api/v1/instances/" + mRuntimeSession.world_instance_id +
        "/entities/" + object.id, body.str(), mRuntimeAuthTokens.access_token),
        RuntimeRequestKind::UpdateEntity);
}

std::uint64_t HybridWorldController::requestDeleteEntity(
    const std::string& entity_id, std::uint64_t base_revision)
{
    if (!mRuntimeApi || !mRuntimeAuthTokens.hasAccessToken() ||
        !isRuntimeEntityEditingReady() || !isUuid(mRuntimeSession.world_instance_id) || !isUuid(entity_id) ||
        base_revision == 0)
    {
        return 0;
    }
    const std::string path =
        "/api/v1/instances/" + mRuntimeSession.world_instance_id +
        "/entities/" + entity_id + "?base_revision=" + std::to_string(base_revision);
    return trackRuntimeEntityRequest(mRuntimeApi->deleteResource(
        path, mRuntimeAuthTokens.access_token), RuntimeRequestKind::DeleteEntity);
}

bool HybridWorldController::connectRuntimeRealtime()
{
    if (!mRuntimeWebSocket || !mRuntimeSession.hasRealtimeTicket())
    {
        return false;
    }

    const std::string url = HybridWorldRuntimeWebSocketClient::buildWssUrl(
        mSettings.api_base_url, mRuntimeSession.realtime_path);
    if (url.empty())
    {
        return false;
    }

    if (!mRuntimeWebSocket->connectAsync(url, mRuntimeSession.ws_ticket))
    {
        return false;
    }

    // The ticket is single-use; retain no reusable copy in the session model.
    mRuntimeSession.clearRealtimeTicket();
    mRuntimeRealtimeSequence = 0;
    mRuntimeLastAvatarSendMs = 0;
    mRuntimeLastHeartbeatMs = 0;
    mRuntimeLastCheckpointMs = 0;
    mRuntimeRealtimeEverConnected = true;
    return true;
}

void HybridWorldController::disconnectRuntimeRealtime()
{
    if (mRuntimeWebSocket)
    {
        mRuntimeWebSocket->disconnect();
    }
    mRuntimeRealtimeSequence = 0;
    mRuntimeLastAvatarSendMs = 0;
    mRuntimeLastHeartbeatMs = 0;
    mRuntimeLastCheckpointMs = 0;
    mRuntimeRealtimeEverConnected = false;
    mRuntimeResumePending = false;
}

void HybridWorldController::pollRuntimeRealtime(const std::string& self_avatar_id)
{
    if (!mRuntimeWebSocket || !mRuntimeWebSocket->isConnected())
    {
        return;
    }

    const std::uint64_t now_ms = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());

    // The server lease is renewed by application-level heartbeats, not WebSocket pings.
    if (mRuntimeLastHeartbeatMs == 0 || now_ms - mRuntimeLastHeartbeatMs >= 30000)
    {
        if (mRuntimeWebSocket->sendText(
                "{\"protocol_version\":1,\"type\":\"session.heartbeat\"}"))
        {
            mRuntimeLastHeartbeatMs = now_ms;
        }
    }

    // Keep avatar state below the server's 100 Hz minimum accepted interval.
    if (mRuntimeLastAvatarSendMs == 0 || now_ms - mRuntimeLastAvatarSendMs >= 50)
    {
        AvatarWorldState self_state;
        if (mState.getAvatarState(self_avatar_id, self_state))
        {
            const HybridTransform& pose = self_state.world_transform;
            std::ostringstream message;
            message << std::setprecision(9)
                    << "{\"protocol_version\":1,\"type\":\"avatar.state\","
                    << "\"sequence\":" << ++mRuntimeRealtimeSequence << ","
                    << "\"position\":[" << pose.position.x << "," << pose.position.y << "," << pose.position.z << "],"
                    << "\"rotation\":[" << pose.rotation.x << "," << pose.rotation.y << ","
                    << pose.rotation.z << "," << pose.rotation.w << "],"
                    << "\"motion_state\":\"" << motionStateToString(mLocomotionProvider->getMotionState()) << "\","
                    << "\"grounded\":" << (mLocomotionProvider->isGrounded() ? "true" : "false")
                    << "}";
            if (mRuntimeWebSocket->sendText(message.str()))
            {
                mRuntimeLastAvatarSendMs = now_ms;
            }
        }
    }

    for (const std::string& message : mRuntimeWebSocket->pollIncoming())
    {
        boost::json::value parsed;
        try
        {
            parsed = boost::json::parse(message);
        }
        catch (const std::exception&)
        {
            continue;
        }
        if (!parsed.is_object())
        {
            continue;
        }

        const auto& envelope = parsed.as_object();
        std::int64_t protocol_version = 0;
        std::string type;
        std::string instance_id;
        std::string session_id;
        if (!jsonInteger(envelope, "protocol_version", protocol_version) || protocol_version != 1 ||
            !jsonString(envelope, "type", type) ||
            !jsonString(envelope, "world_instance_id", instance_id) ||
            instance_id != mRuntimeSession.world_instance_id)
        {
            continue;
        }

        if (type == "entity.created" || type == "entity.updated" || type == "entity.deleted")
        {
            if (mRuntimeEntitiesLoading)
            {
                // Keep the bounded pre-snapshot buffer. It is drained through
                // the same sequence-aware path after the authoritative snapshot.
                if (mPendingEntityEvents.size() >= 2048)
                {
                    mRuntimeEventReplayBlocked = true;
                    mPendingEntityEvents.clear();
                }
                else if (!mRuntimeEventReplayBlocked)
                {
                    mPendingEntityEvents.push_back(message);
                }
            }
            else
            {
                enqueueRuntimeEvent(message);
                drainRuntimeEvents();
            }
            continue;
        }

        if (!jsonString(envelope, "session_id", session_id))
            continue;

        if (type == "presence.left")
        {
            if (session_id != mRuntimeSession.session_id)
            {
                mState.removeAvatar(session_id);
                if (auto* scene = getHybridWorldScene()) scene->removeRemoteAvatarProxy(session_id);
            }
            continue;
        }

        if (type != "avatar.state" || session_id == mRuntimeSession.session_id)
        {
            continue;
        }

        const auto payload_it = envelope.find("payload");
        if (payload_it == envelope.end() || !payload_it->value().is_object())
        {
            continue;
        }
        const auto& payload = payload_it->value().as_object();
        float position[3]{};
        float rotation[4]{};
        std::int64_t sequence = 0;
        std::string motion_state_text;
        const auto grounded_it = payload.find("grounded");
        if (!jsonArray(payload, "position", position, 3) ||
            !jsonArray(payload, "rotation", rotation, 4) ||
            !jsonInteger(envelope, "sequence", sequence) || sequence <= 0 ||
            !jsonString(payload, "motion_state", motion_state_text) ||
            grounded_it == payload.end() || !grounded_it->value().is_bool())
        {
            continue;
        }
        const MotionState remote_motion_state = motionStateFromString(motion_state_text);
        const bool remote_grounded = grounded_it->value().as_bool();

        const float norm_sq = rotation[0] * rotation[0] + rotation[1] * rotation[1] +
                              rotation[2] * rotation[2] + rotation[3] * rotation[3];
        if (!std::isfinite(norm_sq) || norm_sq < 0.25f || norm_sq > 2.25f)
        {
            continue;
        }
        const float inverse_norm = 1.0f / std::sqrt(norm_sq);
        HWQuat orientation{
            rotation[0] * inverse_norm, rotation[1] * inverse_norm,
            rotation[2] * inverse_norm, rotation[3] * inverse_norm};

        std::uint64_t timestamp_ms = now_ms;
        std::chrono::system_clock::time_point event_time;
        if (jsonDateTime(envelope, "at", event_time))
        {
            timestamp_ms = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    event_time.time_since_epoch()).count());
        }

        AvatarWorldState existing;
        const std::uint64_t last_sequence =
            mState.getAvatarState(session_id, existing) ? existing.last_sync_sequence : 0;
        if (static_cast<std::uint64_t>(sequence) <= last_sequence)
        {
            continue;
        }

        mState.updateRemoteSyncPose(
            session_id,
            HybridTransform{{position[0], position[1], position[2]}, orientation},
            static_cast<std::uint64_t>(sequence),
            timestamp_ms,
            remote_motion_state,
            remote_grounded);
    }

    mState.interpolateRemotePoses(now_ms, 100);
}

bool HybridWorldController::enqueueRuntimeEvent(const std::string& message)
{
    boost::json::value parsed;
    try { parsed = boost::json::parse(message); }
    catch (const std::exception&) { mRuntimeEventReplayBlocked = true; return false; }
    if (!parsed.is_object()) { mRuntimeEventReplayBlocked = true; return false; }

    const auto& envelope = parsed.as_object();
    std::int64_t sequence = 0;
    std::string type;
    std::string instance_id;
    if (!jsonInteger(envelope, "sequence", sequence) || sequence <= 0 ||
        !jsonString(envelope, "type", type) ||
        !jsonString(envelope, "world_instance_id", instance_id) ||
        instance_id != mRuntimeSession.world_instance_id ||
        (type != "entity.created" && type != "entity.updated" && type != "entity.deleted" &&
         type != "terrain.chunk.updated"))
    {
        mRuntimeEventReplayBlocked = true;
        return false;
    }

    const std::uint64_t value = static_cast<std::uint64_t>(sequence);
    if (value <= mRuntimeLocallyAppliedEventSequence ||
        value <= mRuntimeSession.last_applied_event_sequence)
        return true; // Already applied or durably acknowledged.
    if (mPendingRuntimeEvents.find(value) != mPendingRuntimeEvents.end())
        return true; // Duplicate delivery over WebSocket + HTTP replay.
    if (mPendingRuntimeEvents.size() >= 4096)
    {
        mRuntimeEventReplayBlocked = true;
        mPendingRuntimeEvents.clear();
        return false;
    }
    mPendingRuntimeEvents.emplace(value, message);
    return true;
}

void HybridWorldController::drainRuntimeEvents()
{
    if (mRuntimeEventReplayBlocked || mRuntimeEntitiesLoading)
        return;

    while (mRuntimeLocallyAppliedEventSequence <
           std::numeric_limits<std::uint64_t>::max())
    {
        const std::uint64_t expected = mRuntimeLocallyAppliedEventSequence + 1;
        const auto it = mPendingRuntimeEvents.find(expected);
        if (it == mPendingRuntimeEvents.end())
            break; // Wait for the missing sequence; never apply later events out of order.

        boost::json::value event_value;
        try { event_value = boost::json::parse(it->second); }
        catch (const std::exception&) { mRuntimeEventReplayBlocked = true; return; }
        if (!event_value.is_object()) { mRuntimeEventReplayBlocked = true; return; }
        std::string event_type;
        if (!jsonString(event_value.as_object(), "type", event_type))
        {
            mRuntimeEventReplayBlocked = true;
            return;
        }
        if (event_type == "terrain.chunk.updated")
        {
            if (mRuntimeTerrainChunkPending)
                return;
            if (mRuntimeTerrainRetryAt != std::chrono::system_clock::time_point{} &&
                std::chrono::system_clock::now() < mRuntimeTerrainRetryAt)
                return;
            const auto payload_it = event_value.as_object().find("payload");
            if (payload_it == event_value.as_object().end() || !payload_it->value().is_object())
            {
                mRuntimeEventReplayBlocked = true;
                return;
            }
            const auto& payload = payload_it->value().as_object();
            std::int64_t chunk_x = 0, chunk_y = 0, version = 0;
            std::string event_world_id;
            const auto fetch_it = payload.find("fetch_required");
            if (!jsonString(payload, "world_id", event_world_id) ||
                event_world_id != mRuntimeSession.world_id ||
                fetch_it == payload.end() || !fetch_it->value().is_bool() ||
                !fetch_it->value().as_bool() ||
                !jsonInteger(payload, "chunk_x", chunk_x) ||
                !jsonInteger(payload, "chunk_y", chunk_y) ||
                !jsonInteger(payload, "terrain_version", version) || version < 1 ||
                chunk_x < std::numeric_limits<int32_t>::min() ||
                chunk_x > std::numeric_limits<int32_t>::max() ||
                chunk_y < std::numeric_limits<int32_t>::min() ||
                chunk_y > std::numeric_limits<int32_t>::max() ||
                !isUuid(mRuntimeSession.world_id))
            {
                mRuntimeEventReplayBlocked = true;
                return;
            }
            const std::string path = "/api/v1/worlds/" + mRuntimeSession.world_id +
                "/terrain/chunks/" + std::to_string(chunk_x) + "/" + std::to_string(chunk_y);
            const std::uint64_t request_id =
                mRuntimeApi ? mRuntimeApi->getJson(path, mRuntimeAuthTokens.access_token) : 0;
            if (request_id == 0)
            {
                mRuntimeTerrainRetryAt = std::chrono::system_clock::now() + std::chrono::seconds(5);
                return;
            }
            mRuntimeTerrainPendingSequence = expected;
            mRuntimeTerrainExpectedVersion = static_cast<std::uint64_t>(version);
            mRuntimeTerrainPendingChunkX = static_cast<int32_t>(chunk_x);
            mRuntimeTerrainPendingChunkY = static_cast<int32_t>(chunk_y);
            mRuntimeTerrainChunkPending = true;
            trackRuntimeEntityRequest(request_id, RuntimeRequestKind::FetchRuntimeTerrainChunk);
            return; // Hold this sequence until the authoritative chunk GET succeeds.
        }

        if (!applyRuntimeEntityEvent(it->second))
        {
            // Unsupported event types and malformed payloads stop the stream.
            mRuntimeEventReplayBlocked = true;
            return;
        }
        mRuntimeLocallyAppliedEventSequence = expected;
        mPendingRuntimeEvents.erase(it);
    }

    if (mRuntimeLocallyAppliedEventSequence > mRuntimeSession.last_applied_event_sequence &&
        !mRuntimeEventAckPending)
        acknowledgeRuntimeEvents(mRuntimeLocallyAppliedEventSequence);
}

bool HybridWorldController::applyRuntimeEntityEvent(const std::string& message)
{
    boost::json::value parsed;
    try { parsed = boost::json::parse(message); }
    catch (const std::exception&) { return false; }
    if (!parsed.is_object()) return false;

    const auto& envelope = parsed.as_object();
    std::string type;
    std::string instance_id;
    if (!jsonString(envelope, "type", type) ||
        !jsonString(envelope, "world_instance_id", instance_id) ||
        instance_id != mRuntimeSession.world_instance_id)
        return false;

    const auto payload_it = envelope.find("payload");
    if (payload_it == envelope.end() || !payload_it->value().is_object())
        return false;
    const auto& payload = payload_it->value().as_object();

    if (type == "entity.deleted")
    {
        std::string entity_id;
        std::int64_t revision = 0;
        if (!jsonString(envelope, "entity_id", entity_id))
            jsonString(payload, "id", entity_id);
        if (!jsonInteger(envelope, "revision", revision))
            jsonInteger(payload, "revision", revision);
        if (!isUuid(entity_id) || revision < 1)
            return false;
        if (auto* scene = getHybridWorldScene())
            return scene->applyEntityDeletion(entity_id, static_cast<std::uint64_t>(revision));
        return false;
    }

    if (type == "entity.created" || type == "entity.updated")
    {
        HybridWorldObject entity;
        if (!parseRuntimeEntity(payload, entity))
            return false;
        if (auto* scene = getHybridWorldScene())
            return scene->upsertEntity(entity);
    }
    return false;
}

} // namespace hybridworld
