/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../indra/newview/llviewerprecompiledheaders.h"
#include "inrealm_asset_loader.h"
#include "inrealm_asset_limits_policy.h"

#include "llcorehttputil.h"
#include "llimagepng.h"
#include <boost/json.hpp>
#include <openssl/evp.h>
#include <cctype>
#include <climits>
#include <cstdio>
#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>

namespace hybridworld::inrealm {

namespace {

bool computeSha256(const std::vector<uint8_t>& buf, std::string& out_hex)
{
    out_hex.clear();
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return false;
    bool ok = (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1);
    if (ok && !buf.empty())
    {
        ok = (EVP_DigestUpdate(ctx, buf.data(), buf.size()) == 1);
    }
    if (ok)
    {
        ok = (EVP_DigestFinal_ex(ctx, digest, &len) == 1) && (len == 32);
    }
    EVP_MD_CTX_free(ctx);
    if (!ok) return false;

    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < len; ++i)
    {
        oss << std::setw(2) << static_cast<int>(digest[i]);
    }
    out_hex = oss.str();
    return true;
}

} // namespace

bool InRealmAssetLoader::downloadAndVerifyGrant(
    const SignedAssetGrant& grant,
    std::vector<uint8_t>& out_bytes,
    std::string& out_error,
    std::size_t max_bytes)
{
    if (grant.url.empty() || !policy::isValidSha256Hex(grant.sha256))
    {
        out_error = "Invalid asset grant URL or SHA-256 metadata for " + grant.path;
        return false;
    }

    LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
    options->setFollowRedirects(false);
    options->setWantHeaders(true);
    options->setTimeout(60);
    options->setTransferTimeout(120);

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

    // Reject advertised Content-Length > cap as well as actual buffered body size.
    const LLSD http_headers = http_results[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_HEADERS];
    if (http_headers.isMap() && http_headers.has("content-length"))
    {
        const std::string cl = http_headers["content-length"].asString();
        if (!cl.empty())
        {
            long long advertised = -1;
            if (std::sscanf(cl.c_str(), "%lld", &advertised) == 1 && advertised >= 0
                && static_cast<unsigned long long>(advertised) > static_cast<unsigned long long>(max_bytes))
            {
                out_error = "Remote asset Content-Length exceeds download byte cap for " + grant.path;
                return false;
            }
        }
    }

    const LLSD http_raw = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW];
    if (!http_raw.isBinary())
    {
        out_error = "HTTP response body is not binary for " + grant.path;
        return false;
    }
    const LLSD::Binary& bin = http_raw.asBinary();
    if (!policy::validateDownloadSize(bin.size(), max_bytes, out_error))
    {
        out_error += " for " + grant.path;
        return false;
    }

    out_bytes.assign(bin.begin(), bin.end());
    std::string actual_sha256;
    if (!computeSha256(out_bytes, actual_sha256))
    {
        out_bytes.clear();
        out_error = "SHA-256 digest computation failed (OpenSSL EVP) for " + grant.path;
        return false;
    }

    std::string expected_sha256 = grant.sha256;
    for (char& ch : expected_sha256) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (actual_sha256 != expected_sha256)
    {
        out_bytes.clear();
        out_error = "SHA-256 mismatch for " + grant.path + ": expected " + expected_sha256 + ", got " + actual_sha256;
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
    // Validate file size and IHDR dimensions BEFORE decoding (decompression bomb guard).
    uint32_t ihdr_w = 0, ihdr_h = 0;
    if (!policy::validateHeightmapPngHeader(png_bytes, ihdr_w, ihdr_h, out_error))
    {
        return false;
    }
    if (png_bytes.size() > static_cast<size_t>(INT_MAX))
    {
        out_error = "PNG size exceeds S32 buffer limit";
        return false;
    }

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
    if (out_width != ihdr_w || out_height != ihdr_h || components < 1 || components > 4 || !src)
    {
        out_error = "Decoded heightmap dimensions/channels mismatch or invalid data";
        out_normalized_heights.clear();
        return false;
    }

    out_normalized_heights.resize(static_cast<size_t>(out_width) * out_height);
    for (size_t i = 0; i < static_cast<size_t>(out_width) * out_height; ++i)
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
    if (!policy::validateSplatmapPngHeader(png_bytes, expected_width, expected_height, out_error))
    {
        return false;
    }
    if (png_bytes.size() > static_cast<size_t>(INT_MAX))
    {
        out_error = "Splatmap PNG size exceeds S32 buffer limit";
        return false;
    }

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

    const int comps = raw->getComponents();
    const U8* src = raw->getData();
    if (raw->getWidth() != expected_width || raw->getHeight() != expected_height
        || comps < 3 || comps > 4 || !src)
    {
        out_error = "Splatmap must have RGB/RGBA channels matching heightmap dimensions";
        return false;
    }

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
    if (!policy::validateWaterJsonSize(json_bytes.size(), out_error)) return false;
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
        const boost::json::object* water_doc = &doc;
        if (const auto* ocean = doc.if_contains("ocean"); ocean && ocean->is_object())
        {
            // Scene Pack v2 nests ocean rendering parameters under "ocean".
            water_doc = &ocean->as_object();
        }
        auto read_float = [](const boost::json::object& o, const char* key, float def) -> float {
            const auto* v = o.if_contains(key);
            if (!v) return def;
            double d = def;
            if (v->is_double()) d = v->as_double();
            else if (v->is_int64()) d = static_cast<double>(v->as_int64());
            else if (v->is_uint64()) d = static_cast<double>(v->as_uint64());
            else return def;
            // Reject +/-inf or NaN or values beyond float range (e.g. 1e300).
            if (!(d == d) || d < -1e30 || d > 1e30) return std::numeric_limits<float>::quiet_NaN();
            return static_cast<float>(d);
        };
        auto to_float = [](const boost::json::value& v) -> float {
            double d = 0.0;
            if (v.is_double()) d = v.as_double();
            else if (v.is_int64()) d = static_cast<double>(v.as_int64());
            else if (v.is_uint64()) d = static_cast<double>(v.as_uint64());
            else return std::numeric_limits<float>::quiet_NaN();
            if (!(d == d) || d < -1e30 || d > 1e30) return std::numeric_limits<float>::quiet_NaN();
            return static_cast<float>(d);
        };

        // Parse into local temp first; only commit on complete validation.
        WaterLayerSpec tmp;
        tmp.scene_id = scene_id;
        tmp.anchor_position = anchor_pos;
        tmp.local_water_level_offset = read_float(
            *water_doc, "localWaterLevelMeters", read_float(*water_doc, "levelMeters", 0.0f));
        tmp.size_meters = default_size;

        if (const auto* sz = water_doc->if_contains("sizeMeters"); sz && sz->is_array() && sz->as_array().size() == 2)
        {
            const auto& arr = sz->as_array();
            tmp.size_meters = {to_float(arr[0]), to_float(arr[1])};
        }
        if (const auto* sc = water_doc->if_contains("shallowColor"); sc && sc->is_array() && sc->as_array().size() == 4)
        {
            const auto& arr = sc->as_array();
            for (int i = 0; i < 4; ++i) tmp.shallow_color[i] = to_float(arr[i]);
        }
        if (const auto* dc = water_doc->if_contains("deepColor"); dc && dc->is_array() && dc->as_array().size() == 4)
        {
            const auto& arr = dc->as_array();
            for (int i = 0; i < 4; ++i) tmp.deep_color[i] = to_float(arr[i]);
        }

        auto apply_hex_color = [](const boost::json::value& value, std::array<float, 4>& color) -> bool
        {
            if (!value.is_string()) return false;
            const std::string hex(value.as_string().c_str(), value.as_string().size());
            if (hex.size() != 7 || hex[0] != '#') return false;
            auto nibble = [](char c) -> int
            {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            for (int i = 0; i < 3; ++i)
            {
                const int hi = nibble(hex[1 + i * 2]);
                const int lo = nibble(hex[2 + i * 2]);
                if (hi < 0 || lo < 0) return false;
                color[i] = static_cast<float>(hi * 16 + lo) / 255.0f;
            }
            // Scene Pack v2 colors are RGB hex strings; retain the renderer's
            // established per-layer alpha defaults for shallow/deep water.
            return true;
        };
        if (const auto* sc = water_doc->if_contains("shallowColor"); sc && sc->is_string())
            apply_hex_color(*sc, tmp.shallow_color);
        if (const auto* dc = water_doc->if_contains("deepColor"); dc && dc->is_string())
            apply_hex_color(*dc, tmp.deep_color);
        tmp.wave_amplitude = read_float(*water_doc, "waveAmplitude", 0.12f);
        tmp.wave_frequency = read_float(*water_doc, "waveFrequency", 1.4f);
        if (const auto* fd = water_doc->if_contains("flowDirection"); fd && fd->is_array() && fd->as_array().size() == 2)
        {
            const auto& arr = fd->as_array();
            tmp.flow_direction = {to_float(arr[0]), to_float(arr[1])};
        }

        if (!policy::isFiniteInRange(tmp.local_water_level_offset, -2000.0f, 2000.0f)
            || !policy::isFiniteInRange(tmp.size_meters[0], 1.0f, 200000.0f)
            || !policy::isFiniteInRange(tmp.size_meters[1], 1.0f, 200000.0f)
            || !policy::isFiniteInRange(tmp.wave_amplitude, 0.0f, 50.0f)
            || !policy::isFiniteInRange(tmp.wave_frequency, 0.0f, 100.0f)
            || !policy::isFiniteInRange(tmp.flow_direction[0], -10.0f, 10.0f)
            || !policy::isFiniteInRange(tmp.flow_direction[1], -10.0f, 10.0f))
        {
            out_error = "water.json contains out-of-range or non-finite numeric parameter";
            return false;
        }
        for (int i = 0; i < 4; ++i)
        {
            if (!policy::isFiniteInRange(tmp.shallow_color[i], 0.0f, 1.0f)
                || !policy::isFiniteInRange(tmp.deep_color[i], 0.0f, 1.0f))
            {
                out_error = "water.json color components must be finite in [0,1]";
                return false;
            }
        }
        out_water = tmp;
        return true;
    }
    catch (const std::exception& ex)
    {
        out_error = std::string("Invalid water.json: ") + ex.what();
        return false;
    }
}

} // namespace hybridworld::inrealm
