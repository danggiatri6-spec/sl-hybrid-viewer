#include "llviewerprecompiledheaders.h"
#include "inrealm_asset_loader.h"

#include "llcorehttputil.h"
#include "llimagepng.h"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <iomanip>
#include <sstream>

namespace hybridworld::inrealm {

namespace {

std::string computeSha256(const std::vector<uint8_t>& buf)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    if (!buf.empty())
    {
        EVP_DigestUpdate(ctx, buf.data(), buf.size());
    }
    EVP_DigestFinal_ex(ctx, digest, &len);
    EVP_MD_CTX_free(ctx);

    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < len; ++i)
    {
        oss << std::setw(2) << static_cast<int>(digest[i]);
    }
    return oss.str();
}

} // namespace

bool InRealmAssetLoader::downloadAndVerifyGrant(
    const SignedAssetGrant& grant,
    std::vector<uint8_t>& out_bytes,
    std::string& out_error)
{
    if (grant.url.empty() || grant.sha256.size() != 64)
    {
        out_error = "Invalid asset grant URL or SHA-256 metadata for " + grant.path;
        return false;
    }

    LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
    options->setFollowRedirects(false);

    LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
    headers->append("Cache-Control", "no-store");

    LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
        std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmAssetFetch", LLCore::HttpRequest::DEFAULT_POLICY_ID);

    LLSD result = adapter->getAndSuspend(grant.url, options, headers);
    LLSD http_results = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS];
    LLCore::HttpStatus status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(http_results);
    if (!status)
    {
        out_error = "HTTP fetch failed (" + status.toString() + ") for " + grant.path;
        return false;
    }

    const LLSD::Binary& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
    out_bytes.assign(bin.begin(), bin.end());

    const std::string actual_sha256 = computeSha256(out_bytes);
    if (actual_sha256 != grant.sha256)
    {
        out_bytes.clear();
        out_error = "SHA-256 mismatch for " + grant.path + ": expected " + grant.sha256 + ", got " + actual_sha256;
        return false;
    }
    return true;
}

bool InRealmAssetLoader::decodeHeightmapPng(
    const std::vector<uint8_t>& png_bytes,
    uint32_t& out_width,
    uint32_t& out_height,
    std::vector<float>& out_normalized_heights,
    std::string& out_error)
{
    LLPointer<LLImagePNG> png = new LLImagePNG();
    if (!png->setData(png_bytes.data(), static_cast<U32>(png_bytes.size())) || !png->updateData())
    {
        out_error = "Invalid PNG header in heightmap";
        return false;
    }

    LLPointer<LLImageRaw> raw = new LLImageRaw();
    if (!png->decode(raw, 0.0f))
    {
        out_error = "Failed to decode heightmap PNG";
        return false;
    }

    out_width = raw->getWidth();
    out_height = raw->getHeight();
    const int components = raw->getComponents();
    const U8* src = raw->getData();
    if (out_width < 2 || out_height < 2 || !src)
    {
        out_error = "Heightmap dimensions must be at least 2x2";
        return false;
    }

    out_normalized_heights.resize(static_cast<size_t>(out_width) * out_height);
    for (uint32_t i = 0; i < out_width * out_height; ++i)
    {
        out_normalized_heights[i] = static_cast<float>(src[i * components]) / 255.0f;
    }
    return true;
}

bool InRealmAssetLoader::decodeSplatmapPng(
    const std::vector<uint8_t>& png_bytes,
    uint32_t expected_width,
    uint32_t expected_height,
    std::vector<std::array<float, 3>>& out_weights,
    std::string& out_error)
{
    LLPointer<LLImagePNG> png = new LLImagePNG();
    if (!png->setData(png_bytes.data(), static_cast<U32>(png_bytes.size())) || !png->updateData())
    {
        out_error = "Invalid PNG header in splatmap";
        return false;
    }

    LLPointer<LLImageRaw> raw = new LLImageRaw();
    if (!png->decode(raw, 0.0f))
    {
        out_error = "Failed to decode splatmap PNG";
        return false;
    }

    if (raw->getWidth() != expected_width || raw->getHeight() != expected_height || raw->getComponents() < 3)
    {
        out_error = "Splatmap must have RGB/RGBA channels matching heightmap dimensions";
        return false;
    }

    const int comps = raw->getComponents();
    const U8* src = raw->getData();
    const size_t count = static_cast<size_t>(expected_width) * expected_height;
    out_weights.resize(count);

    for (size_t i = 0; i < count; ++i)
    {
        float r = static_cast<float>(src[i * comps + 0]) / 255.0f; // Sand
        float g = static_cast<float>(src[i * comps + 1]) / 255.0f; // Grass
        float b = static_cast<float>(src[i * comps + 2]) / 255.0f; // Rock
        float sum = r + g + b;
        if (sum > 1e-5f)
        {
            out_weights[i] = {r / sum, g / sum, b / sum};
        }
        else
        {
            out_weights[i] = {0.0f, 1.0f, 0.0f};
        }
    }
    return true;
}

bool InRealmAssetLoader::parseWaterJson(
    const std::vector<uint8_t>& json_bytes,
    const std::string& scene_id,
    const std::array<float, 3>& anchor_pos,
    const std::array<float, 2>& default_size,
    WaterLayerSpec& out_water,
    std::string& out_error)
{
    try
    {
        std::string text(reinterpret_cast<const char*>(json_bytes.data()), json_bytes.size());
        nlohmann::json doc = nlohmann::json::parse(text);

        out_water.scene_id = scene_id;
        out_water.anchor_position = anchor_pos;
        out_water.local_water_level_offset = doc.value("localWaterLevelMeters", 0.0f);
        out_water.size_meters = default_size;

        if (doc.contains("sizeMeters") && doc["sizeMeters"].is_array() && doc["sizeMeters"].size() == 2)
        {
            out_water.size_meters = {doc["sizeMeters"][0].get<float>(), doc["sizeMeters"][1].get<float>()};
        }
        if (doc.contains("shallowColor") && doc["shallowColor"].is_array() && doc["shallowColor"].size() == 4)
        {
            for (int i = 0; i < 4; ++i) out_water.shallow_color[i] = doc["shallowColor"][i].get<float>();
        }
        if (doc.contains("deepColor") && doc["deepColor"].is_array() && doc["deepColor"].size() == 4)
        {
            for (int i = 0; i < 4; ++i) out_water.deep_color[i] = doc["deepColor"][i].get<float>();
        }
        out_water.wave_amplitude = doc.value("waveAmplitude", 0.12f);
        out_water.wave_frequency = doc.value("waveFrequency", 1.4f);
        if (doc.contains("flowDirection") && doc["flowDirection"].is_array() && doc["flowDirection"].size() == 2)
        {
            out_water.flow_direction = {doc["flowDirection"][0].get<float>(), doc["flowDirection"][1].get<float>()};
        }
        return true;
    }
    catch (const std::exception& ex)
    {
        out_error = std::string("Invalid water.json: ") + ex.what();
        return false;
    }
}

} // namespace hybridworld::inrealm
