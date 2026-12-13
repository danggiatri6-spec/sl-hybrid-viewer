#include "llviewerprecompiledheaders.h"
#include "inrealm_asset_loader.h"

#include "llcorehttputil.h"
#include "llimagepng.h"
#include <boost/json.hpp>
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

    LLCore::HttpRequest::ptr_t http_request = std::make_shared<LLCore::HttpRequest>();
    LLSD result = adapter->getRawAndSuspend(http_request, grant.url, options, headers);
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
    const S32 png_size = static_cast<S32>(png_bytes.size());
    U8* png_buf = png->allocateData(png_size);
    if (!png_buf || png_size <= 0)
    {
        out_error = "Failed to allocate PNG buffer";
        return false;
    }
    std::memcpy(png_buf, png_bytes.data(), static_cast<size_t>(png_size));
    if (!png->updateData())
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
    const S32 png_size = static_cast<S32>(png_bytes.size());
    U8* png_buf = png->allocateData(png_size);
    if (!png_buf || png_size <= 0)
    {
        out_error = "Failed to allocate PNG buffer";
        return false;
    }
    std::memcpy(png_buf, png_bytes.data(), static_cast<size_t>(png_size));
    if (!png->updateData())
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
        boost::json::value parsed = boost::json::parse(text);
        if (!parsed.is_object())
        {
            out_error = "Invalid water.json: expected JSON object";
            return false;
        }
        const auto& doc = parsed.as_object();
        auto read_float = [](const boost::json::object& o, const char* key, float def) -> float {
            const auto* v = o.if_contains(key);
            if (!v) return def;
            if (v->is_double()) return static_cast<float>(v->as_double());
            if (v->is_int64()) return static_cast<float>(v->as_int64());
            if (v->is_uint64()) return static_cast<float>(v->as_uint64());
            return def;
        };
        auto to_float = [](const boost::json::value& v) -> float {
            if (v.is_double()) return static_cast<float>(v.as_double());
            if (v.is_int64()) return static_cast<float>(v.as_int64());
            if (v.is_uint64()) return static_cast<float>(v.as_uint64());
            return 0.0f;
        };

        out_water.scene_id = scene_id;
        out_water.anchor_position = anchor_pos;
        out_water.local_water_level_offset = read_float(doc, "localWaterLevelMeters", 0.0f);
        out_water.size_meters = default_size;

        if (const auto* sz = doc.if_contains("sizeMeters"); sz && sz->is_array() && sz->as_array().size() == 2)
        {
            const auto& arr = sz->as_array();
            out_water.size_meters = {to_float(arr[0]), to_float(arr[1])};
        }
        if (const auto* sc = doc.if_contains("shallowColor"); sc && sc->is_array() && sc->as_array().size() == 4)
        {
            const auto& arr = sc->as_array();
            for (int i = 0; i < 4; ++i) out_water.shallow_color[i] = to_float(arr[i]);
        }
        if (const auto* dc = doc.if_contains("deepColor"); dc && dc->is_array() && dc->as_array().size() == 4)
        {
            const auto& arr = dc->as_array();
            for (int i = 0; i < 4; ++i) out_water.deep_color[i] = to_float(arr[i]);
        }
        out_water.wave_amplitude = read_float(doc, "waveAmplitude", 0.12f);
        out_water.wave_frequency = read_float(doc, "waveFrequency", 1.4f);
        if (const auto* fd = doc.if_contains("flowDirection"); fd && fd->is_array() && fd->as_array().size() == 2)
        {
            const auto& arr = fd->as_array();
            out_water.flow_direction = {to_float(arr[0]), to_float(arr[1])};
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
