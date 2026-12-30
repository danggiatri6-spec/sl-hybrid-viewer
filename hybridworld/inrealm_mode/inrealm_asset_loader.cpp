#include "llviewerprecompiledheaders.h"
#include "inrealm_asset_loader.h"

#include "llcorehttputil.h"
#include "llimagepng.h"
#include <boost/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

std::filesystem::path assetCachePathForSha256(const std::string& sha256)
{
    std::filesystem::path base_dir;
    if (const char* local_app_data = std::getenv("LOCALAPPDATA"); local_app_data && *local_app_data)
    {
        base_dir = std::filesystem::path(local_app_data) / "InRealmViewer" / "asset_cache";
    }
    else
    {
        std::error_code ec;
        base_dir = std::filesystem::temp_directory_path(ec) / "inrealm_asset_cache";
    }
    std::error_code ec;
    std::filesystem::create_directories(base_dir, ec);
    return base_dir / (sha256 + ".bin");
}

bool tryReadVerifiedCache(const std::string& sha256, std::vector<uint8_t>& out_bytes)
{
    const auto path = assetCachePathForSha256(sha256);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
    {
        return false;
    }
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs)
    {
        return false;
    }
    const std::streamsize size = ifs.tellg();
    if (size <= 0)
    {
        return false;
    }
    ifs.seekg(0, std::ios::beg);
    out_bytes.resize(static_cast<size_t>(size));
    if (!ifs.read(reinterpret_cast<char*>(out_bytes.data()), size))
    {
        out_bytes.clear();
        return false;
    }
    if (computeSha256(out_bytes) != sha256)
    {
        out_bytes.clear();
        std::filesystem::remove(path, ec);
        return false;
    }
    return true;
}

void writeVerifiedCache(const std::string& sha256, const std::vector<uint8_t>& bytes)
{
    if (bytes.empty())
    {
        return;
    }
    const auto final_path = assetCachePathForSha256(sha256);
    auto tmp_path = final_path;
    tmp_path += ".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs)
        {
            return;
        }
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!ofs.good())
        {
            return;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp_path, final_path, ec);
    if (ec)
    {
        std::filesystem::remove(tmp_path, ec);
        return;
    }

    // Cap disk asset cache at 2 GB (evict oldest files first, checked at most once per 16 writes)
    static std::atomic<uint32_t> s_write_count{0};
    if ((s_write_count.fetch_add(1) % 16u) == 0u)
    {
        constexpr uint64_t kMaxCacheBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
        const auto cache_dir = final_path.parent_path();
        struct CacheEntry {
            std::filesystem::path p;
            uint64_t sz;
            std::filesystem::file_time_type mtime;
        };
        std::vector<CacheEntry> entries;
        uint64_t total_sz = 0;
        for (const auto& de : std::filesystem::directory_iterator(cache_dir, ec))
        {
            if (ec) break;
            std::error_code fec;
            if (!de.is_regular_file(fec)) continue;
            const uint64_t fsz = de.file_size(fec);
            const auto ft = de.last_write_time(fec);
            if (!fec)
            {
                total_sz += fsz;
                entries.push_back({de.path(), fsz, ft});
            }
        }
        if (total_sz > kMaxCacheBytes && entries.size() > 1)
        {
            std::sort(entries.begin(), entries.end(), [](const CacheEntry& a, const CacheEntry& b) {
                return a.mtime < b.mtime;
            });
            for (const auto& e : entries)
            {
                if (total_sz <= (kMaxCacheBytes * 8ULL) / 10ULL) break;
                if (e.p == final_path) continue;
                std::error_code rec;
                if (std::filesystem::remove(e.p, rec) && !rec)
                {
                    total_sz = (total_sz > e.sz) ? (total_sz - e.sz) : 0;
                }
            }
        }
    }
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

    // Fast path: reuse verified SHA-256 disk cache so re-entering a scene uses zero bandwidth.
    if (tryReadVerifiedCache(grant.sha256, out_bytes))
    {
        LL_INFOS("InRealm") << "Asset cache HIT for " << grant.path
                            << " (" << out_bytes.size() << " bytes, sha=" << grant.sha256.substr(0, 12) << ")" << LL_ENDL;
        return true;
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
    writeVerifiedCache(grant.sha256, out_bytes);
    LL_INFOS("InRealm") << "Asset cached to disk for " << grant.path
                        << " (" << out_bytes.size() << " bytes, sha=" << grant.sha256.substr(0, 12) << ")" << LL_ENDL;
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

    const uint32_t src_w = static_cast<uint32_t>(raw->getWidth());
    const uint32_t src_h = static_cast<uint32_t>(raw->getHeight());
    const int comps = raw->getComponents();
    const U8* src = raw->getData();
    if (src_w == 0 || src_h == 0 || expected_width == 0 || expected_height == 0 || !src || comps < 1)
    {
        out_error = "Invalid splatmap image dimensions or buffer";
        return false;
    }

    const size_t count = static_cast<size_t>(expected_width) * expected_height;
    out_weights.resize(count);

    for (uint32_t y = 0; y < expected_height; ++y)
    {
        const uint32_t sy = (src_h == expected_height)
            ? y
            : std::min(src_h - 1, static_cast<uint32_t>((static_cast<uint64_t>(y) * src_h) / expected_height));
        for (uint32_t x = 0; x < expected_width; ++x)
        {
            const uint32_t sx = (src_w == expected_width)
                ? x
                : std::min(src_w - 1, static_cast<uint32_t>((static_cast<uint64_t>(x) * src_w) / expected_width));
            const size_t si = (static_cast<size_t>(sy) * src_w + sx) * static_cast<size_t>(comps);
            const size_t di = static_cast<size_t>(y) * expected_width + x;
            float r = static_cast<float>(src[si + 0]) / 255.0f;
            float g = (comps >= 2) ? (static_cast<float>(src[si + 1]) / 255.0f) : r;
            float b = (comps >= 3) ? (static_cast<float>(src[si + 2]) / 255.0f) : 0.0f;
            float sum = r + g + b;
            if (sum > 1e-5f)
            {
                out_weights[di] = {r / sum, g / sum, b / sum};
            }
            else
            {
                out_weights[di] = {0.0f, 1.0f, 0.0f};
            }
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
