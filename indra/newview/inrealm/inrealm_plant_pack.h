#pragma once

#include "inrealm_sl_host_bridge.h"
#include "inrealm_scene_builder.h"

#include "llagent.h"
#include "llagentui.h"
#include "llcheckboxctrl.h"
#include "llparcel.h"
#include "llsurface.h"
#include "llviewerobject.h"
#include "llviewerobjectlist.h"
#include "llviewerparcelmgr.h"
#include "llviewerregion.h"
#include "llvolume.h"
#include "llweb.h"

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

namespace hybridworld::inrealm {
void clearInRealmPlantPackModels(InRealmSceneBuilder& builder);
void setInRealmParcelPrivateSceneCallback(std::function<void(const std::string&, int32_t)> cb);
void rezPrivateCloudSceneOverlayAsync(const std::string& scene_id, std::function<void(bool, const std::string&)> callback);
}

struct InRealmPlantCatalogEntry
{
    std::string id;
    std::string name;
    std::string biome;   // "alpine" | "coastal" | "woodland"
    std::string layer;   // "tree" | "shrub" | "grass"
    std::string glb;     // "models/pine_tree_01.glb"
    std::string thumb;   // "thumbs/pine_tree_01.webp"
    int triangles = 0;
    float min_spacing = 3.0f;
    float crown_radius = 1.5f;
    float scale_min = 0.85f;
    float scale_max = 1.20f;
    float max_tilt_deg = 4.0f;
    float sink = 0.15f;
};

struct InRealmPlantInstanceSpec
{
    std::string id;
    std::string plant_id;
    std::string name;
    std::string glb;
    std::array<float, 3> rel_pos{0.0f, 0.0f, 0.0f};
    std::array<float, 4> quat_xyzw{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
};

struct InRealmManualPlacement
{
    std::string plant_id;
    float x = 0.0f;
    float y = 0.0f;
    float scale = 1.0f;
    float yaw_deg = 0.0f;
};

class InRealmPrivatePlantPackManager
{
public:
    static InRealmPrivatePlantPackManager& instance()
    {
        static InRealmPrivatePlantPackManager inst;
        return inst;
    }

    static std::filesystem::path cacheRootDir()
    {
#ifdef _WIN32
        if (const char* local = std::getenv("LOCALAPPDATA"))
        {
            return std::filesystem::path(local) / "InRealmViewer" / "plant_pack_cache";
        }
#endif
        std::error_code ec;
        return std::filesystem::temp_directory_path(ec) / "InRealmViewer_plant_pack_cache";
    }

    static std::filesystem::path privateScenePathForAvatar(const std::string& avatar_uuid)
    {
#ifdef _WIN32
        if (const char* local = std::getenv("LOCALAPPDATA"))
        {
            return std::filesystem::path(local) / "InRealmViewer" / "private_scenes" / (avatar_uuid + ".json");
        }
#endif
        std::error_code ec;
        return std::filesystem::temp_directory_path(ec) / ("inrealm_private_" + avatar_uuid + ".json");
    }

    static bool httpGetBytes(const std::string& url, std::vector<uint8_t>& out_bytes)
    {
        out_bytes.clear();
#ifdef _WIN32
        std::wstring wurl(url.begin(), url.end());
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t host[256] = {};
        wchar_t path[1024] = {};
        uc.lpszHostName = host;
        uc.dwHostNameLength = 255;
        uc.lpszUrlPath = path;
        uc.dwUrlPathLength = 1023;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc))
        {
            return false;
        }
        HINTERNET hSession = WinHttpOpen(L"InRealmViewer/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession) return false;
        WinHttpSetTimeouts(hSession, 8000, 8000, 15000, 25000);
        HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
        if (!hConnect)
        {
            WinHttpCloseHandle(hSession);
            return false;
        }
        const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        bool ok = false;
        if (hRequest && WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hRequest, nullptr))
        {
            DWORD status = 0, sz = sizeof(status);
            WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
            if (status >= 200 && status < 300)
            {
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0)
                {
                    const size_t old_sz = out_bytes.size();
                    out_bytes.resize(old_sz + avail);
                    DWORD read = 0;
                    if (!WinHttpReadData(hRequest, out_bytes.data() + old_sz, avail, &read))
                    {
                        out_bytes.resize(old_sz);
                        break;
                    }
                    out_bytes.resize(old_sz + read);
                }
                ok = !out_bytes.empty();
            }
        }
        if (hRequest) WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return ok;
#else
        (void)url;
        return false;
#endif
    }

    static bool httpRequestJson(
        const std::string& method,
        const std::string& url,
        const std::string& body_json,
        const std::vector<std::pair<std::string, std::string>>& extra_headers,
        int& out_status,
        std::string& out_body)
    {
        out_status = 0;
        out_body.clear();
#ifdef _WIN32
        std::wstring wurl(url.begin(), url.end());
        std::wstring wmethod(method.begin(), method.end());
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof(uc);
        wchar_t host[256] = {};
        wchar_t path[1024] = {};
        uc.lpszHostName = host;
        uc.dwHostNameLength = 255;
        uc.lpszUrlPath = path;
        uc.dwUrlPathLength = 1023;
        if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) return false;

        HINTERNET hSession = WinHttpOpen(L"InRealmViewer/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!hSession) return false;
        WinHttpSetTimeouts(hSession, 8000, 8000, 15000, 25000);
        HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
        if (!hConnect) { WinHttpCloseHandle(hSession); return false; }

        const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hRequest = WinHttpOpenRequest(hConnect, wmethod.c_str(), path, nullptr, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        bool ok = false;
        if (hRequest)
        {
            std::wstring hdrs = L"Content-Type: application/json\r\n";
            for (const auto& kv : extra_headers)
            {
                std::string line = kv.first + ": " + kv.second + "\r\n";
                hdrs.append(line.begin(), line.end());
            }
            const LPVOID send_ptr = body_json.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body_json.data());
            const DWORD send_len = static_cast<DWORD>(body_json.size());
            if (WinHttpSendRequest(hRequest, hdrs.c_str(), static_cast<DWORD>(hdrs.size()),
                                   send_ptr, send_len, send_len, 0) &&
                WinHttpReceiveResponse(hRequest, nullptr))
            {
                DWORD status = 0, sz = sizeof(status);
                WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                out_status = static_cast<int>(status);
                DWORD avail = 0;
                while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0)
                {
                    const size_t old_sz = out_body.size();
                    out_body.resize(old_sz + avail);
                    DWORD read = 0;
                    if (!WinHttpReadData(hRequest, &out_body[old_sz], avail, &read))
                    {
                        out_body.resize(old_sz);
                        break;
                    }
                    out_body.resize(old_sz + read);
                }
                ok = (out_status > 0);
            }
            WinHttpCloseHandle(hRequest);
        }
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return ok;
#else
        (void)method; (void)url; (void)body_json; (void)extra_headers;
        return false;
#endif
    }

    static std::string urlEncodeSimple(const std::string& s)
    {
        std::string out;
        out.reserve(s.size() * 2);
        const char* hex = "0123456789ABCDEF";
        for (unsigned char c : s)
        {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
            {
                out.push_back(static_cast<char>(c));
            }
            else
            {
                out.push_back('%');
                out.push_back(hex[(c >> 4) & 0xF]);
                out.push_back(hex[c & 0xF]);
            }
        }
        return out;
    }

    static std::string cloudApiBase()
    {
        std::string base = hybridworld::inrealm::InRealmSlHostBridge::getInstance()->cloudApiBase();
        if (base.empty()) base = "https://inrealm2-api.onrender.com";
        while (!base.empty() && base.back() == '/') base.pop_back();
        return base;
    }

    static std::vector<std::pair<std::string, std::string>> avatarHeaders()
    {
        std::string uname;
        LLAgentUI::buildFullname(uname);
        return {
            {"X-InRealm-SL-Avatar-UUID", gAgent.getID().asString()},
            {"X-InRealm-SL-Username", uname},
        };
    }

    static bool readFileBytes(const std::filesystem::path& p, std::vector<uint8_t>& out)
    {
        std::ifstream in(p, std::ios::binary);
        if (!in.is_open()) return false;
        in.seekg(0, std::ios::end);
        const auto sz = in.tellg();
        if (sz <= 0) return false;
        in.seekg(0, std::ios::beg);
        out.resize(static_cast<size_t>(sz));
        return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
    }

    static void writeFileBytes(const std::filesystem::path& p, const std::vector<uint8_t>& bytes)
    {
        std::error_code ec;
        std::filesystem::create_directories(p.parent_path(), ec);
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (out.is_open() && !bytes.empty())
        {
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
    }

    static constexpr int kMaxTotalInstances = 60;
    static constexpr int kMaxTreeInstances = 20;

    static int defaultQtyForLayer(const std::string& layer)
    {
        if (layer == "tree") return 4;
        if (layer == "shrub") return 6;
        return 10;
    }

    bool loadCatalog(bool force_refresh = false)
    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (!force_refresh && !mCatalog.empty()) return true;

        std::vector<InRealmPlantCatalogEntry> parsed;

        // 1. Fetch custom Private Scene assets uploaded in Admin Console (7. Private Asset Library)
        {
            std::vector<uint8_t> cloud_raw;
            const std::string cloud_api = "https://inrealm2-api.onrender.com";
            if (httpGetBytes(cloud_api + "/api/v1/inrealm/public/private-assets", cloud_raw) && !cloud_raw.empty())
            {
                try
                {
                    std::string cjson(cloud_raw.begin(), cloud_raw.end());
                    auto cval = boost::json::parse(cjson);
                    if (cval.is_object() && cval.as_object().if_contains("assets") && cval.as_object().at("assets").is_array())
                    {
                        for (const auto& av : cval.as_object().at("assets").as_array())
                        {
                            if (!av.is_object()) continue;
                            const auto& ao = av.as_object();
                            InRealmPlantCatalogEntry e;
                            if (auto* v = ao.if_contains("id"); v && v->is_string()) e.id = v->as_string().c_str();
                            if (auto* v = ao.if_contains("name"); v && v->is_string()) e.name = v->as_string().c_str();
                            if (auto* v = ao.if_contains("category"); v && v->is_string()) e.biome = v->as_string().c_str();
                            if (auto* v = ao.if_contains("layer"); v && v->is_string()) e.layer = v->as_string().c_str();
                            if (auto* v = ao.if_contains("glb_url"); v && v->is_string())
                            {
                                std::string u = v->as_string().c_str();
                                e.glb = (u.rfind("http", 0) == 0) ? u : (cloud_api + u);
                            }
                            if (auto* v = ao.if_contains("thumb_url"); v && v->is_string())
                            {
                                std::string u = v->as_string().c_str();
                                if (!u.empty()) e.thumb = (u.rfind("http", 0) == 0) ? u : (cloud_api + u);
                            }
                            if (auto* v = ao.if_contains("min_spacing"); v && v->is_number()) e.min_spacing = static_cast<float>(v->to_number<double>());
                            if (auto* v = ao.if_contains("scale_min"); v && v->is_number()) e.scale_min = static_cast<float>(v->to_number<double>());
                            if (auto* v = ao.if_contains("scale_max"); v && v->is_number()) e.scale_max = static_cast<float>(v->to_number<double>());
                            if (auto* v = ao.if_contains("sink"); v && v->is_number()) e.sink = static_cast<float>(v->to_number<double>());
                            if (!e.id.empty() && !e.glb.empty())
                            {
                                parsed.push_back(std::move(e));
                            }
                        }
                    }
                }
                catch (...) {}
            }
        }

        // 2. Merge optional static plant_catalog.json entries if any
        std::vector<uint8_t> raw;
        const std::filesystem::path cache_cat = cacheRootDir() / "plant_catalog.json";
        const std::filesystem::path local_dev_cat("J:/inrealm2-workspace/p1/inrealm2-frontend/web/plant-pack/plant_catalog.json");

        if (!force_refresh && readFileBytes(local_dev_cat, raw))
        {
            // Fast local P1 dev pack
        }
        else if (!force_refresh && readFileBytes(cache_cat, raw))
        {
            // Disk cache hit
        }
        else if (httpGetBytes(mBaseUrl + "plant_catalog.json", raw))
        {
            writeFileBytes(cache_cat, raw);
        }
        else
        {
            readFileBytes(local_dev_cat, raw) || readFileBytes(cache_cat, raw);
        }

        if (!raw.empty())
        {
            try
            {
                std::string json_str(raw.begin(), raw.end());
                auto val = boost::json::parse(json_str);
                const auto& obj = val.as_object();
                if (obj.if_contains("baseUrl") && obj.at("baseUrl").is_string())
                {
                    std::string u = std::string(obj.at("baseUrl").as_string().c_str());
                    if (!u.empty())
                    {
                        if (u.back() != '/') u.push_back('/');
                        mBaseUrl = u;
                    }
                }
                if (obj.if_contains("plants") && obj.at("plants").is_array())
                {
                    for (const auto& pv : obj.at("plants").as_array())
                    {
                        if (!pv.is_object()) continue;
                        const auto& po = pv.as_object();
                        InRealmPlantCatalogEntry e;
                        if (auto* v = po.if_contains("id"); v && v->is_string()) e.id = v->as_string().c_str();
                        if (auto* v = po.if_contains("name"); v && v->is_string()) e.name = v->as_string().c_str();
                        if (auto* v = po.if_contains("biome"); v && v->is_string()) e.biome = v->as_string().c_str();
                        if (auto* v = po.if_contains("layer"); v && v->is_string()) e.layer = v->as_string().c_str();
                        if (auto* v = po.if_contains("glb"); v && v->is_string()) e.glb = v->as_string().c_str();
                        if (auto* v = po.if_contains("thumb"); v && v->is_string()) e.thumb = v->as_string().c_str();
                        if (auto* v = po.if_contains("triangles"); v && v->is_number()) e.triangles = static_cast<int>(v->to_number<double>());
                        if (auto* v = po.if_contains("minSpacing"); v && v->is_number()) e.min_spacing = static_cast<float>(v->to_number<double>());
                        if (auto* v = po.if_contains("crownRadius"); v && v->is_number()) e.crown_radius = static_cast<float>(v->to_number<double>());
                        if (auto* v = po.if_contains("maxTiltDeg"); v && v->is_number()) e.max_tilt_deg = static_cast<float>(v->to_number<double>());
                        if (auto* v = po.if_contains("sink"); v && v->is_number()) e.sink = static_cast<float>(v->to_number<double>());
                        if (auto* v = po.if_contains("scaleRange"); v && v->is_array() && v->as_array().size() >= 2)
                        {
                            e.scale_min = static_cast<float>(v->as_array()[0].to_number<double>());
                            e.scale_max = static_cast<float>(v->as_array()[1].to_number<double>());
                        }
                        if (!e.id.empty() && !e.glb.empty())
                        {
                            parsed.push_back(std::move(e));
                        }
                    }
                }
            }
            catch (...) {}
        }

        mCatalog = std::move(parsed);
        loadAvatarBindingLocked();
        return true;
    }

    std::vector<InRealmPlantCatalogEntry> catalog() const
    {
        std::lock_guard<std::mutex> lk(mMutex);
        return mCatalog;
    }

    std::string baseUrl() const
    {
        std::lock_guard<std::mutex> lk(mMutex);
        return mBaseUrl;
    }

    int getQty(const std::string& plant_id) const
    {
        std::lock_guard<std::mutex> lk(mMutex);
        auto it = mSelectedQty.find(plant_id);
        return (it != mSelectedQty.end()) ? it->second : 0;
    }

    void setQty(const std::string& plant_id, int qty)
    {
        std::lock_guard<std::mutex> lk(mMutex);
        qty = std::clamp(qty, 0, kMaxTotalInstances);
        if (qty <= 0)
        {
            mSelectedQty.erase(plant_id);
            return;
        }
        bool is_tree = false;
        for (const auto& p : mCatalog)
        {
            if (p.id == plant_id) { is_tree = (p.layer == "tree"); break; }
        }
        int other_total = 0;
        int other_trees = 0;
        for (const auto& kv : mSelectedQty)
        {
            if (kv.first == plant_id) continue;
            other_total += kv.second;
            for (const auto& p : mCatalog)
            {
                if (p.id == kv.first && p.layer == "tree") { other_trees += kv.second; break; }
            }
        }
        const int max_by_total = std::max(0, kMaxTotalInstances - other_total);
        const int max_by_tree = is_tree ? std::max(0, kMaxTreeInstances - other_trees) : kMaxTotalInstances;
        qty = std::min({qty, max_by_total, max_by_tree});
        if (qty <= 0) mSelectedQty.erase(plant_id);
        else mSelectedQty[plant_id] = qty;
    }

    void applyPreset(const std::string& biome)
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mSelectedQty.clear();
        for (const auto& p : mCatalog)
        {
            if (p.biome == biome)
            {
                mSelectedQty[p.id] = defaultQtyForLayer(p.layer);
            }
        }
    }

    std::string density() const
    {
        std::lock_guard<std::mutex> lk(mMutex);
        return mDensity;
    }
    void setDensity(const std::string& d)
    {
        std::lock_guard<std::mutex> lk(mMutex);
        if (d == "sparse" || d == "medium" || d == "dense") mDensity = d;
    }

    bool foundationPlanting() const
    {
        std::lock_guard<std::mutex> lk(mMutex);
        return mFoundationPlanting;
    }
    void setFoundationPlanting(bool v)
    {
        std::lock_guard<std::mutex> lk(mMutex);
        mFoundationPlanting = v;
    }

    uint32_t seed() const
    {
        std::lock_guard<std::mutex> lk(mMutex);
        return mSeed;
    }
    void nextSeed()
    {
        std::lock_guard<std::mutex> lk(mMutex);
        ++mSeed;
    }

    std::string boundParcelLabel()
    {
        std::lock_guard<std::mutex> lk(mMutex);
        loadAvatarBindingLocked();
        if (mBoundRegion.empty() || mBoundParcelId <= 0)
        {
            return "No parcel bound (each avatar gets one parcel free)";
        }
        return "Bound: " + mBoundRegion + " #" + std::to_string(mBoundParcelId);
    }

    bool isBoundToOtherParcel(std::string& out_bound_label)
    {
        std::lock_guard<std::mutex> lk(mMutex);
        loadAvatarBindingLocked();
        LLViewerRegion* reg = gAgent.getRegion();
        LLParcel* par = LLViewerParcelMgr::getInstance() ? LLViewerParcelMgr::getInstance()->getAgentParcel() : nullptr;
        if (!reg || !par) return false;
        if (mBoundRegion.empty() || mBoundParcelId <= 0) return false;
        const std::string cur_reg = reg->getName();
        const int32_t cur_pid = par->getLocalID();
        if (cur_reg != mBoundRegion || cur_pid != mBoundParcelId)
        {
            out_bound_label = mBoundRegion + " #" + std::to_string(mBoundParcelId);
            return true;
        }
        return false;
    }

    bool loadPlantGlbBytes(const std::string& rel_glb, std::vector<uint8_t>& out_bytes, std::string* out_local_path = nullptr) const
    {
        if (rel_glb.rfind("http://", 0) == 0 || rel_glb.rfind("https://", 0) == 0)
        {
            std::string safe_name = rel_glb;
            for (char& c : safe_name)
            {
                if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
            }
            const std::filesystem::path cached = cacheRootDir() / "cloud_assets" / (safe_name + ".glb");
            if (readFileBytes(cached, out_bytes))
            {
                if (out_local_path) *out_local_path = cached.string();
                return true;
            }
            if (httpGetBytes(rel_glb, out_bytes))
            {
                writeFileBytes(cached, out_bytes);
                if (out_local_path) *out_local_path = cached.string();
                return true;
            }
            return false;
        }
        const std::filesystem::path local_dev = std::filesystem::path("J:/inrealm2-workspace/p1/inrealm2-frontend/web/plant-pack") / rel_glb;
        if (readFileBytes(local_dev, out_bytes))
        {
            if (out_local_path) *out_local_path = local_dev.string();
            return true;
        }

        const std::filesystem::path cached = cacheRootDir() / rel_glb;
        if (readFileBytes(cached, out_bytes))
        {
            if (out_local_path) *out_local_path = cached.string();
            return true;
        }

        std::string url;
        {
            std::lock_guard<std::mutex> lk(mMutex);
            url = mBaseUrl + rel_glb;
        }
        if (httpGetBytes(url, out_bytes))
        {
            writeFileBytes(cached, out_bytes);
            if (out_local_path) *out_local_path = cached.string();
            return true;
        }
        return false;
    }

    // Main Private Scene Rez / Change Parcel (coexists seamlessly with Public Scene!)
    bool rezPrivateSceneOnCurrentParcel(bool allow_change_parcel, std::string& out_msg)
    {
        if (!loadCatalog(false))
        {
            out_msg = "Failed to load the plant catalog. Click \"Reload Catalog\" to retry.";
            return false;
        }
        LLViewerRegion* reg = gAgent.getRegion();
        LLParcel* par = LLViewerParcelMgr::getInstance() ? LLViewerParcelMgr::getInstance()->getAgentParcel() : nullptr;
        if (!reg || !par)
        {
            out_msg = "Not currently inside a valid SL parcel";
            return false;
        }
        const std::string cur_reg = reg->getName();
        const int32_t cur_pid = par->getLocalID();

        std::string bound_other;
        if (!allow_change_parcel && isBoundToOtherParcel(bound_other))
        {
            out_msg = "Your Private Scene is bound to " + bound_other + "; click \"Change Parcel\" at the top right to move it to this parcel";
            return false;
        }

        std::vector<std::pair<InRealmPlantCatalogEntry, int>> chosen;
        uint32_t cur_seed = 1;
        std::string cur_density = "medium";
        bool cur_foundation = true;
        {
            std::lock_guard<std::mutex> lk(mMutex);
            cur_seed = mSeed;
            cur_density = mDensity;
            cur_foundation = mFoundationPlanting;
            for (const auto& p : mCatalog)
            {
                auto it = mSelectedQty.find(p.id);
                if (it != mSelectedQty.end() && it->second > 0)
                {
                    chosen.emplace_back(p, it->second);
                }
            }
        }
        if (chosen.empty())
        {
            out_msg = "Check at least one plant first (or click an eco preset above)";
            return false;
        }

        auto* bridge = hybridworld::inrealm::InRealmSlHostBridge::getInstance();
        auto& builder = bridge->sceneBuilder();

        // Ensure InRealm mode is active (if Public Scene is already active, we preserve its anchor & models!)
        const LLVector3 av_pos = gAgent.getPositionAgent();
        const LLVector3 pmin = par->getAABBMin();
        const LLVector3 pmax = par->getAABBMax();
        const float cx = (pmin.mV[VX] + pmax.mV[VX]) * 0.5f;
        const float cy = (pmin.mV[VY] + pmax.mV[VY]) * 0.5f;
        const float base_z = std::max(av_pos.mV[VZ] - 0.8f, 20.0f);

        auto anchor = builder.anchorPosition();
        const bool anchor_unset = (anchor[0] == 0.0f && anchor[1] == 0.0f && anchor[2] == 0.0f);
        const bool anchor_too_far_z = std::fabs(anchor[2] - base_z) > 35.0f;
        if (anchor_unset || anchor_too_far_z)
        {
            anchor = {cx, cy, base_z};
            builder.setAnchorPosition(anchor);
        }
        bridge->enableInRealmModeManually();

        // Gather SL building/house footprints in this parcel to avoid clipping
        struct Box2D { float min_x, max_x, min_y, max_y; };
        std::vector<Box2D> houses;
        const S32 num_objs = gObjectList.getNumObjects();
        for (S32 i = 0; i < num_objs && houses.size() < 48; ++i)
        {
            LLViewerObject* obj = gObjectList.getObject(i);
            if (!obj || obj->isDead() || obj->isAvatar() || obj->isAttachment()) continue;
            if (!obj->isRootEdit()) continue;
            const LLVector3 pos = obj->getPositionAgent();
            if (pos.mV[VX] < pmin.mV[VX] || pos.mV[VX] > pmax.mV[VX] ||
                pos.mV[VY] < pmin.mV[VY] || pos.mV[VY] > pmax.mV[VY]) continue;
            const LLVector3 scl = obj->getScale();
            if (scl.mV[VX] >= 3.0f && scl.mV[VY] >= 3.0f && scl.mV[VZ] >= 2.2f)
            {
                houses.push_back({
                    pos.mV[VX] - scl.mV[VX] * 0.5f, pos.mV[VX] + scl.mV[VX] * 0.5f,
                    pos.mV[VY] - scl.mV[VY] * 0.5f, pos.mV[VY] + scl.mV[VY] * 0.5f
                });
            }
        }

        // Seeded Mulberry32 PRNG (deterministic per seed)
        uint32_t rng_state = cur_seed ? cur_seed : 1u;
        auto nextRand = [&]() -> float {
            rng_state += 0x6D2B79F5u;
            uint32_t t = rng_state;
            t = (t ^ (t >> 15)) * (t | 1u);
            t ^= t + (t ^ (t >> 7)) * (t | 61u);
            return static_cast<float>((t ^ (t >> 14)) >> 0) / 4294967296.0f;
        };

        const float spacing_mult = (cur_density == "sparse") ? 1.30f : ((cur_density == "dense") ? 0.78f : 1.0f);
        const float water_z = reg->getWaterHeight();
        const float wy_rad = builder.worldYawRad();
        const float cw = std::cos(-wy_rad);
        const float sw = std::sin(-wy_rad);

        struct PlacedPt { float x, y; std::string layer; };
        std::vector<PlacedPt> placed_all;
        std::vector<InRealmPlantInstanceSpec> instances;

        auto inHouse = [&](float x, float y, float pad) -> bool {
            for (const auto& hb : houses)
            {
                if (x >= hb.min_x - pad && x <= hb.max_x + pad &&
                    y >= hb.min_y - pad && y <= hb.max_y + pad)
                {
                    return true;
                }
            }
            return false;
        };

        auto inFoundationRing = [&](float x, float y) -> bool {
            for (const auto& hb : houses)
            {
                const bool in_outer = (x >= hb.min_x - 2.4f && x <= hb.max_x + 2.4f &&
                                       y >= hb.min_y - 2.4f && y <= hb.max_y + 2.4f);
                const bool in_inner = (x >= hb.min_x - 0.6f && x <= hb.max_x + 0.6f &&
                                       y >= hb.min_y - 0.6f && y <= hb.max_y + 0.6f);
                if (in_outer && !in_inner) return true;
            }
            return false;
        };

        // 4-layer ecological ordering: tree -> rock -> shrub -> grass
        const std::array<std::string, 4> layer_order = {"tree", "rock", "shrub", "grass"};
        int inst_seq = 0;

        for (const auto& layer_name : layer_order)
        {
            for (const auto& kv : chosen)
            {
                const auto& plant = kv.first;
                const int target_qty = kv.second;
                if (plant.layer != layer_name || target_qty <= 0) continue;

                const float inset = (layer_name == "tree") ? std::max(plant.crown_radius, 2.5f) : 0.6f;
                const float min_x = std::min(pmin.mV[VX] + inset, pmax.mV[VX] - 0.5f);
                const float max_x = std::max(pmax.mV[VX] - inset, min_x + 0.5f);
                const float min_y = std::min(pmin.mV[VY] + inset, pmax.mV[VY] - 0.5f);
                const float max_y = std::max(pmax.mV[VY] - inset, min_y + 0.5f);
                const float house_pad = (layer_name == "tree") ? 2.5f : 0.65f;
                const float min_sp = std::max(0.45f, plant.min_spacing * spacing_mult);

                int count_this = 0;
                const int max_attempts = target_qty * 45;
                for (int att = 0; att < max_attempts && count_this < target_qty; ++att)
                {
                    float wx = min_x + nextRand() * (max_x - min_x);
                    float wy = min_y + nextRand() * (max_y - min_y);

                    // Foundation planting bias for first 40% of shrubs/grass when houses exist
                    if (cur_foundation && layer_name != "tree" && !houses.empty() && att < target_qty * 12)
                    {
                        const auto& hb = houses[att % houses.size()];
                        const int side = static_cast<int>(nextRand() * 4.0f) % 4;
                        const float band = 0.85f + nextRand() * 1.4f;
                        if (side == 0) { wx = hb.min_x + nextRand() * (hb.max_x - hb.min_x); wy = hb.min_y - band; }
                        else if (side == 1) { wx = hb.min_x + nextRand() * (hb.max_x - hb.min_x); wy = hb.max_y + band; }
                        else if (side == 2) { wx = hb.min_x - band; wy = hb.min_y + nextRand() * (hb.max_y - hb.min_y); }
                        else { wx = hb.max_x + band; wy = hb.min_y + nextRand() * (hb.max_y - hb.min_y); }
                        if (wx < min_x || wx > max_x || wy < min_y || wy > max_y) continue;
                    }

                    if (inHouse(wx, wy, house_pad)) continue;

                    // Sample real surface Z (GLB island terrain near avatar altitude first, then SL terrain only when near ground)
                    float wz = base_z;
                    float glb_z = 0.0f;
                    if (builder.sampleGlbSurfaceHeight(wx, wy, glb_z) && std::fabs(glb_z - base_z) <= 35.0f)
                    {
                        wz = glb_z;
                    }
                    else
                    {
                        const float land_z = reg->getLand().resolveHeightRegion(LLVector3(wx, wy, 0.0f));
                        if (land_z > 0.1f && std::fabs(land_z - base_z) <= 20.0f) wz = land_z;
                    }

                    if (wz <= water_z + 0.55f) continue;

                    // Check Poisson spacing against already-placed plants
                    bool too_close = false;
                    for (const auto& pp : placed_all)
                    {
                        const float dx = wx - pp.x;
                        const float dy = wy - pp.y;
                        const float d2 = dx * dx + dy * dy;
                        float req = min_sp;
                        if (pp.layer == "tree" && layer_name == "shrub") req = 1.8f;
                        else if (pp.layer == "tree" && layer_name == "grass") req = 0.8f;
                        else if (pp.layer != layer_name) req = 0.4f;
                        if (d2 < req * req)
                        {
                            too_close = true;
                            break;
                        }
                    }
                    if (too_close) continue;

                    // Convert world agent pos -> anchor-relative pos (undoing scene world yaw)
                    const float rx = wx - anchor[0];
                    const float ry = wy - anchor[1];
                    const float rel_x = rx * cw - ry * sw;
                    const float rel_y = rx * sw + ry * cw;
                    const float rel_z = (wz - plant.sink) - anchor[2];

                    const float yaw = nextRand() * 6.2831853f;
                    const float tilt_rad = (plant.max_tilt_deg * 3.14159265f / 180.0f);
                    const float rx_t = (nextRand() * 2.0f - 1.0f) * tilt_rad;
                    const float ry_t = (nextRand() * 2.0f - 1.0f) * tilt_rad;
                    // Z-up quaternion from yaw + small tilt
                    const float cy_q = std::cos(yaw * 0.5f), sy_q = std::sin(yaw * 0.5f);
                    const float cp_q = std::cos(ry_t * 0.5f), sp_q = std::sin(ry_t * 0.5f);
                    const float cr_q = std::cos(rx_t * 0.5f), sr_q = std::sin(rx_t * 0.5f);
                    std::array<float, 4> quat = {
                        sr_q * cp_q * cy_q - cr_q * sp_q * sy_q,
                        cr_q * sp_q * cy_q + sr_q * cp_q * sy_q,
                        cr_q * cp_q * sy_q - sr_q * sp_q * cy_q,
                        cr_q * cp_q * cy_q + sr_q * sp_q * sy_q
                    };

                    const float s_base = plant.scale_min + nextRand() * std::max(0.01f, plant.scale_max - plant.scale_min);
                    const float s_z = s_base * (0.94f + nextRand() * 0.12f);

                    InRealmPlantInstanceSpec inst;
                    inst.id = "plantpack:" + std::to_string(++inst_seq) + ":" + plant.id;
                    inst.plant_id = plant.id;
                    inst.name = "[Plant] " + plant.name;
                    inst.glb = plant.glb;
                    inst.rel_pos = {rel_x, rel_y, rel_z};
                    inst.quat_xyzw = quat;
                    inst.scale = {s_base, s_base, s_z};
                    instances.push_back(std::move(inst));
                    placed_all.push_back({wx, wy, layer_name});
                    ++count_this;
                }
            }
        }

        if (instances.empty())
        {
            out_msg = "No suitable open ground on this parcel (it may be underwater or fully occupied by buildings)";
            return false;
        }

        // Sync to backend first so 1-Avatar-1-Parcel limit is strictly enforced server-side & visible to ALL visitors!
        {
            boost::json::object req;
            req["region_name"] = cur_reg;
            req["parcel_local_id"] = cur_pid;
            req["anchor"] = boost::json::array{anchor[0], anchor[1], anchor[2]};
            req["seed"] = static_cast<int64_t>(cur_seed);
            req["density"] = cur_density;
            req["foundation_planting"] = cur_foundation;
            req["confirm_change_parcel"] = allow_change_parcel;
            boost::json::object cnts;
            {
                std::lock_guard<std::mutex> lk(mMutex);
                for (const auto& kv : mSelectedQty) cnts[kv.first] = kv.second;
            }
            req["counts"] = std::move(cnts);
            boost::json::array jinsts;
            for (const auto& inst : instances)
            {
                boost::json::object jo;
                jo["id"] = inst.id;
                jo["plant_id"] = inst.plant_id;
                jo["name"] = inst.name;
                jo["glb"] = inst.glb;
                jo["rel_pos"] = boost::json::array{inst.rel_pos[0], inst.rel_pos[1], inst.rel_pos[2]};
                jo["quat"] = boost::json::array{inst.quat_xyzw[0], inst.quat_xyzw[1], inst.quat_xyzw[2], inst.quat_xyzw[3]};
                jo["scale"] = boost::json::array{inst.scale[0], inst.scale[1], inst.scale[2]};
                jinsts.push_back(std::move(jo));
            }
            req["instances"] = std::move(jinsts);

            int http_status = 0;
            std::string http_body;
            const std::string url = cloudApiBase() + "/api/v1/inrealm/private-scene/rez";
            if (httpRequestJson("POST", url, boost::json::serialize(req), avatarHeaders(), http_status, http_body))
            {
                if (http_status == 409)
                {
                    out_msg = "Your Private Scene is bound to another parcel; click \"Change Parcel\" at the top right to move it to this parcel";
                    try
                    {
                        auto v = boost::json::parse(http_body);
                        if (v.is_object() && v.as_object().if_contains("detail") && v.as_object().at("detail").is_object())
                        {
                            const auto& d = v.as_object().at("detail").as_object();
                            if (d.if_contains("bound_region") && d.if_contains("bound_parcel_id"))
                            {
                                std::string br = d.at("bound_region").as_string().c_str();
                                int64_t bp = d.at("bound_parcel_id").to_number<int64_t>();
                                {
                                    std::lock_guard<std::mutex> lk(mMutex);
                                    mBoundRegion = br;
                                    mBoundParcelId = static_cast<int32_t>(bp);
                                }
                                out_msg = "Your Private Scene is bound to " + br + " #" + std::to_string(bp) + "; click \"Change Parcel\" at the top right to move it";
                            }
                        }
                    }
                    catch (...) {}
                    return false;
                }
            }
        }

        // Load GLB bytes once per unique species & place all instances cleanly
        hybridworld::inrealm::clearInRealmPlantPackModels(builder);
        std::unordered_map<std::string, std::vector<uint8_t>> glb_cache;
        int loaded_ok = 0;
        for (const auto& inst : instances)
        {
            auto it = glb_cache.find(inst.plant_id);
            if (it == glb_cache.end())
            {
                std::vector<uint8_t> bytes;
                if (loadPlantGlbBytes(inst.glb, bytes))
                {
                    it = glb_cache.emplace(inst.plant_id, std::move(bytes)).first;
                }
                else
                {
                    it = glb_cache.emplace(inst.plant_id, std::vector<uint8_t>{}).first;
                }
            }
            if (it->second.empty()) continue;
            std::string err;
            if (builder.loadCloudModel(
                    inst.id,
                    inst.name,
                    "plantpack:" + inst.plant_id,
                    it->second,
                    inst.rel_pos,
                    inst.quat_xyzw,
                    inst.scale,
                    err))
            {
                ++loaded_ok;
            }
        }

        {
            std::lock_guard<std::mutex> lk(mMutex);
            mBoundRegion = cur_reg;
            mBoundParcelId = cur_pid;
            saveAvatarBindingLocked(instances);
        }

        out_msg = "Placed " + std::to_string(loaded_ok) + " plants at " + cur_reg + " #" + std::to_string(cur_pid) + " (Seed #" + std::to_string(cur_seed) + ")";
        return loaded_ok > 0;
    }

    // Build top-down Parcel Terrain + Houses + Avatar + Placed Instances JSON for Web Drag-and-Drop Map
    boost::json::object buildParcelMapJson()
    {
        boost::json::object out;
        LLViewerRegion* reg = gAgent.getRegion();
        LLParcel* par = LLViewerParcelMgr::getInstance() ? LLViewerParcelMgr::getInstance()->getAgentParcel() : nullptr;
        if (!reg || !par)
        {
            out["available"] = false;
            return out;
        }
        out["available"] = true;
        out["region"] = reg->getName();
        out["parcel_id"] = static_cast<int64_t>(par->getLocalID());

        const LLVector3 pmin = par->getAABBMin();
        const LLVector3 pmax = par->getAABBMax();
        const LLVector3 av = gAgent.getPositionAgent();
        const float water_z = reg->getWaterHeight();
        const float base_z = std::max(av.mV[VZ] - 0.8f, 20.0f);

        boost::json::object bounds;
        bounds["min_x"] = pmin.mV[VX];
        bounds["max_x"] = pmax.mV[VX];
        bounds["min_y"] = pmin.mV[VY];
        bounds["max_y"] = pmax.mV[VY];
        bounds["water_z"] = water_z;
        out["bounds"] = std::move(bounds);

        boost::json::object avatar;
        avatar["x"] = av.mV[VX];
        avatar["y"] = av.mV[VY];
        avatar["z"] = av.mV[VZ];
        out["avatar"] = std::move(avatar);

        // Sample 24x24 terrain height grid across parcel
        auto* bridge = hybridworld::inrealm::InRealmSlHostBridge::getInstance();
        auto& builder = bridge->sceneBuilder();
        const int cols = 24, rows = 24;
        const float span_x = std::max(1.0f, pmax.mV[VX] - pmin.mV[VX]);
        const float span_y = std::max(1.0f, pmax.mV[VY] - pmin.mV[VY]);
        float min_z = 1e9f, max_z = -1e9f;
        boost::json::array heights;
        for (int r = 0; r < rows; ++r)
        {
            const float wy = pmin.mV[VY] + (static_cast<float>(r) + 0.5f) / static_cast<float>(rows) * span_y;
            for (int c = 0; c < cols; ++c)
            {
                const float wx = pmin.mV[VX] + (static_cast<float>(c) + 0.5f) / static_cast<float>(cols) * span_x;
                float wz = base_z;
                float glb_z = 0.0f;
                if (builder.sampleGlbSurfaceHeight(wx, wy, glb_z) && std::fabs(glb_z - base_z) <= 35.0f)
                {
                    wz = glb_z;
                }
                else
                {
                    const float lz = reg->getLand().resolveHeightRegion(LLVector3(wx, wy, 0.0f));
                    if (lz > 0.1f && std::fabs(lz - base_z) <= 20.0f) wz = lz;
                }
                if (wz < min_z) min_z = wz;
                if (wz > max_z) max_z = wz;
                heights.push_back(std::round(wz * 100.0) / 100.0);
            }
        }
        boost::json::object terrain;
        terrain["cols"] = cols;
        terrain["rows"] = rows;
        terrain["min_z"] = min_z;
        terrain["max_z"] = max_z;
        terrain["heights"] = std::move(heights);
        out["terrain"] = std::move(terrain);

        // SL building/house footprints (full linkset AABB near avatar altitude, in region coords)
        const LLVector3 av_reg = reg->getPosRegionFromAgent(av);
        boost::json::array houses;
        const S32 num_objs = gObjectList.getNumObjects();
        for (S32 i = 0; i < num_objs && houses.size() < 64; ++i)
        {
            LLViewerObject* obj = gObjectList.getObject(i);
            if (!obj || obj->isDead() || obj->isAvatar() || obj->isAttachment()) continue;
            if (!obj->isRootEdit()) continue;
            if (obj->getRegion() != reg) continue;

            float bx_min = 1e9f, bx_max = -1e9f;
            float by_min = 1e9f, by_max = -1e9f;
            float bz_min = 1e9f, bz_max = -1e9f;
            bool any_near = false;

            auto accumPart = [&](const LLViewerObject* part) {
                if (!part || part->isDead() || part->isAvatar() || part->isAttachment()) return;
                const LLVector3 p = reg->getPosRegionFromAgent(part->getPositionAgent());
                const LLVector3 s = part->getScale();
                if (std::fabs(p.mV[VZ] - av_reg.mV[VZ]) > 40.0f) return;
                // Account for rotation on XY footprint
                const LLQuaternion q = part->getRotationRegion();
                const LLVector3 ax = LLVector3(s.mV[VX] * 0.5f, 0.0f, 0.0f) * q;
                const LLVector3 ay = LLVector3(0.0f, s.mV[VY] * 0.5f, 0.0f) * q;
                const LLVector3 az = LLVector3(0.0f, 0.0f, s.mV[VZ] * 0.5f) * q;
                const float hx = std::fabs(ax.mV[VX]) + std::fabs(ay.mV[VX]) + std::fabs(az.mV[VX]);
                const float hy = std::fabs(ax.mV[VY]) + std::fabs(ay.mV[VY]) + std::fabs(az.mV[VY]);
                const float hz = std::fabs(ax.mV[VZ]) + std::fabs(ay.mV[VZ]) + std::fabs(az.mV[VZ]);
                bx_min = std::min(bx_min, p.mV[VX] - hx);
                bx_max = std::max(bx_max, p.mV[VX] + hx);
                by_min = std::min(by_min, p.mV[VY] - hy);
                by_max = std::max(by_max, p.mV[VY] + hy);
                bz_min = std::min(bz_min, p.mV[VZ] - hz);
                bz_max = std::max(bz_max, p.mV[VZ] + hz);
                any_near = true;
            };

            accumPart(obj);
            for (const auto& child_ptr : obj->getChildren())
            {
                accumPart(child_ptr.get());
            }
            if (!any_near) continue;
            // Must overlap this parcel
            if (bx_max < pmin.mV[VX] || bx_min > pmax.mV[VX] ||
                by_max < pmin.mV[VY] || by_min > pmax.mV[VY]) continue;
            const float dx = bx_max - bx_min;
            const float dy = by_max - by_min;
            const float dz = bz_max - bz_min;
            // Skip tiny props (<2m) and giant full-sim surround megaprims (>120m)
            if (dx >= 2.0f && dy >= 2.0f && dz >= 0.25f && dx <= 120.0f && dy <= 120.0f)
            {
                boost::json::object hb;
                hb["min_x"] = std::max(bx_min, pmin.mV[VX]);
                hb["max_x"] = std::min(bx_max, pmax.mV[VX]);
                hb["min_y"] = std::max(by_min, pmin.mV[VY]);
                hb["max_y"] = std::min(by_max, pmax.mV[VY]);
                hb["kind"] = (dz >= 1.6f) ? "house" : "platform";
                houses.push_back(std::move(hb));
            }
        }
        out["houses"] = std::move(houses);

        // Current manually placed items
        boost::json::array placed;
        {
            std::lock_guard<std::mutex> lk(mMutex);
            for (const auto& mp : mLastManualPlacements)
            {
                boost::json::object jo;
                jo["plant_id"] = mp.plant_id;
                jo["x"] = mp.x;
                jo["y"] = mp.y;
                jo["scale"] = mp.scale;
                jo["yaw_deg"] = mp.yaw_deg;
                placed.push_back(std::move(jo));
            }
        }
        out["placed"] = std::move(placed);
        return out;
    }

    // Build 3D Dollhouse geometry (floors, oriented parts, and horizontal Mesh cross-section wall slices)
    boost::json::object buildDollhouseJson(float slice_offset_m = 1.3f)
    {
        boost::json::object out;
        LLViewerRegion* reg = gAgent.getRegion();
        LLParcel* par = LLViewerParcelMgr::getInstance() ? LLViewerParcelMgr::getInstance()->getAgentParcel() : nullptr;
        if (!reg || !par)
        {
            out["available"] = false;
            return out;
        }
        out["available"] = true;
        out["region"] = reg->getName();
        out["parcel_id"] = static_cast<int64_t>(par->getLocalID());

        const LLVector3 pmin = par->getAABBMin();
        const LLVector3 pmax = par->getAABBMax();
        const LLVector3 av_reg = reg->getPosRegionFromAgent(gAgent.getPositionAgent());
        const float floor_z = std::max(av_reg.mV[VZ] - 0.85f, 0.0f);
        const float clamped_offset = std::clamp(slice_offset_m, 0.25f, 12.0f);
        const float slice_z = floor_z + clamped_offset;

        boost::json::object bounds;
        bounds["min_x"] = pmin.mV[VX];
        bounds["max_x"] = pmax.mV[VX];
        bounds["min_y"] = pmin.mV[VY];
        bounds["max_y"] = pmax.mV[VY];
        bounds["floor_z"] = std::round(floor_z * 100.0) / 100.0;
        bounds["slice_z"] = std::round(slice_z * 100.0) / 100.0;
        bounds["slice_offset"] = std::round(clamped_offset * 100.0) / 100.0;
        out["bounds"] = std::move(bounds);

        boost::json::object avatar;
        avatar["x"] = std::round(av_reg.mV[VX] * 100.0) / 100.0;
        avatar["y"] = std::round(av_reg.mV[VY] * 100.0) / 100.0;
        avatar["z"] = std::round(av_reg.mV[VZ] * 100.0) / 100.0;
        out["avatar"] = std::move(avatar);

        boost::json::array parts;
        boost::json::array wall_segments;
        std::unordered_set<uint64_t> seen_seg;
        constexpr size_t kMaxParts = 420;
        constexpr size_t kMaxWallSegs = 2400;

        auto quantKey = [](float x1, float y1, float x2, float y2) -> uint64_t {
            int ix1 = static_cast<int>(std::round(x1 * 10.0f));
            int iy1 = static_cast<int>(std::round(y1 * 10.0f));
            int ix2 = static_cast<int>(std::round(x2 * 10.0f));
            int iy2 = static_cast<int>(std::round(y2 * 10.0f));
            if (ix1 > ix2 || (ix1 == ix2 && iy1 > iy2)) { std::swap(ix1, ix2); std::swap(iy1, iy2); }
            uint64_t h = 1469598103934665603ULL;
            auto mix = [&](int v) { h ^= static_cast<uint64_t>(static_cast<uint32_t>(v)); h *= 1099511628211ULL; };
            mix(ix1); mix(iy1); mix(ix2); mix(iy2);
            return h;
        };

        auto sliceVolumeAtZ = [&](const LLViewerObject* part, const LLVector3& p_reg, const LLVector3& scl, const LLQuaternion& q_reg) {
            if (wall_segments.size() >= kMaxWallSegs) return;
            const LLVolume* vol = part->getVolume();
            if (!vol) return;
            const S32 num_faces = vol->getNumVolumeFaces();
            for (S32 f = 0; f < num_faces && wall_segments.size() < kMaxWallSegs; ++f)
            {
                const LLVolumeFace& face = vol->getVolumeFace(f);
                if (!face.mPositions || !face.mIndices || face.mNumVertices <= 0 || face.mNumIndices < 3) continue;
                const S32 num_tris = face.mNumIndices / 3;
                const S32 step = (num_tris > 1200) ? (num_tris / 1200) : 1;
                for (S32 t = 0; t < num_tris && wall_segments.size() < kMaxWallSegs; t += step)
                {
                    const U16 i0 = face.mIndices[t * 3 + 0];
                    const U16 i1 = face.mIndices[t * 3 + 1];
                    const U16 i2 = face.mIndices[t * 3 + 2];
                    if (i0 >= face.mNumVertices || i1 >= face.mNumVertices || i2 >= face.mNumVertices) continue;
                    const F32* p0 = face.mPositions[i0].getF32ptr();
                    const F32* p1 = face.mPositions[i1].getF32ptr();
                    const F32* p2 = face.mPositions[i2].getF32ptr();
                    const LLVector3 v0 = (LLVector3(p0[0] * scl.mV[VX], p0[1] * scl.mV[VY], p0[2] * scl.mV[VZ]) * q_reg) + p_reg;
                    const LLVector3 v1 = (LLVector3(p1[0] * scl.mV[VX], p1[1] * scl.mV[VY], p1[2] * scl.mV[VZ]) * q_reg) + p_reg;
                    const LLVector3 v2 = (LLVector3(p2[0] * scl.mV[VX], p2[1] * scl.mV[VY], p2[2] * scl.mV[VZ]) * q_reg) + p_reg;

                    const float zmin = std::min({v0.mV[VZ], v1.mV[VZ], v2.mV[VZ]});
                    const float zmax = std::max({v0.mV[VZ], v1.mV[VZ], v2.mV[VZ]});
                    if (slice_z < zmin || slice_z > zmax || (zmax - zmin) < 0.06f) continue;

                    // Skip nearly-horizontal floor/ceiling triangles; keep vertical/angled walls
                    const LLVector3 e1 = v1 - v0;
                    const LLVector3 e2 = v2 - v0;
                    LLVector3 n = e1 % e2;
                    const float nlen = n.magVec();
                    if (nlen < 1e-5f) continue;
                    if (std::fabs(n.mV[VZ] / nlen) > 0.78f) continue;

                    LLVector3 pts[3] = {v0, v1, v2};
                    float ix[2], iy[2];
                    int found = 0;
                    for (int e = 0; e < 3 && found < 2; ++e)
                    {
                        const LLVector3& a = pts[e];
                        const LLVector3& b = pts[(e + 1) % 3];
                        const float da = a.mV[VZ] - slice_z;
                        const float db = b.mV[VZ] - slice_z;
                        if ((da <= 0.0f && db > 0.0f) || (db <= 0.0f && da > 0.0f))
                        {
                            const float alpha = da / (da - db);
                            ix[found] = a.mV[VX] + (b.mV[VX] - a.mV[VX]) * alpha;
                            iy[found] = a.mV[VY] + (b.mV[VY] - a.mV[VY]) * alpha;
                            ++found;
                        }
                    }
                    if (found == 2)
                    {
                        const float seg_len2 = (ix[1] - ix[0]) * (ix[1] - ix[0]) + (iy[1] - iy[0]) * (iy[1] - iy[0]);
                        if (seg_len2 < 0.015f) continue;
                        const uint64_t key = quantKey(ix[0], iy[0], ix[1], iy[1]);
                        if (seen_seg.insert(key).second)
                        {
                            boost::json::array seg;
                            seg.push_back(std::round(ix[0] * 100.0) / 100.0);
                            seg.push_back(std::round(iy[0] * 100.0) / 100.0);
                            seg.push_back(std::round(ix[1] * 100.0) / 100.0);
                            seg.push_back(std::round(iy[1] * 100.0) / 100.0);
                            wall_segments.push_back(std::move(seg));
                        }
                    }
                }
            }
        };

        const S32 num_objs = gObjectList.getNumObjects();
        for (S32 i = 0; i < num_objs && parts.size() < kMaxParts; ++i)
        {
            LLViewerObject* obj = gObjectList.getObject(i);
            if (!obj || obj->isDead() || obj->isAvatar() || obj->isAttachment()) continue;
            if (!obj->isRootEdit() || obj->getRegion() != reg) continue;

            auto processPart = [&](const LLViewerObject* part) {
                if (!part || part->isDead() || part->isAvatar() || part->isAttachment()) return;
                const LLVector3 p = reg->getPosRegionFromAgent(part->getPositionAgent());
                const LLVector3 s = part->getScale();
                if (std::fabs(p.mV[VZ] - av_reg.mV[VZ]) > 22.0f) return;
                if (s.mV[VX] > 120.0f || s.mV[VY] > 120.0f) return;
                if (p.mV[VX] + s.mV[VX] * 0.6f < pmin.mV[VX] || p.mV[VX] - s.mV[VX] * 0.6f > pmax.mV[VX] ||
                    p.mV[VY] + s.mV[VY] * 0.6f < pmin.mV[VY] || p.mV[VY] - s.mV[VY] * 0.6f > pmax.mV[VY]) return;

                const LLQuaternion q = part->getRotationRegion();
                const float max_xy = std::max(s.mV[VX], s.mV[VY]);
                // Slice architectural parts & large meshes to get crisp Dollhouse walls & doorways
                if (s.mV[VZ] >= 1.2f && max_xy >= 1.2f)
                {
                    sliceVolumeAtZ(part, p, s, q);
                }

                if (parts.size() >= kMaxParts) return;
                // Skip tiny micro-prims (<0.25m) to keep Dollhouse clean
                if (max_xy < 0.28f && s.mV[VZ] < 0.28f) return;

                std::string kind = "furniture";
                if (s.mV[VZ] <= 0.75f && max_xy >= 2.6f) kind = "floor";
                else if (s.mV[VZ] >= 1.6f && max_xy >= 2.2f) kind = "wall";

                float cr = 0.78f, cg = 0.74f, cb = 0.68f, ca = 1.0f;
                if (const LLTextureEntry* te = part->getTE(0))
                {
                    const LLColor4 c = te->getColor();
                    cr = c.mV[0]; cg = c.mV[1]; cb = c.mV[2]; ca = c.mV[3];
                }

                boost::json::object po;
                po["id"] = part->getID().asString();
                po["kind"] = kind;
                po["pos"] = boost::json::array{
                    std::round(p.mV[VX] * 100.0) / 100.0,
                    std::round(p.mV[VY] * 100.0) / 100.0,
                    std::round(p.mV[VZ] * 100.0) / 100.0
                };
                po["scl"] = boost::json::array{
                    std::round(s.mV[VX] * 100.0) / 100.0,
                    std::round(s.mV[VY] * 100.0) / 100.0,
                    std::round(s.mV[VZ] * 100.0) / 100.0
                };
                po["quat"] = boost::json::array{
                    std::round(q.mQ[0] * 1000.0) / 1000.0,
                    std::round(q.mQ[1] * 1000.0) / 1000.0,
                    std::round(q.mQ[2] * 1000.0) / 1000.0,
                    std::round(q.mQ[3] * 1000.0) / 1000.0
                };
                po["col"] = boost::json::array{
                    std::round(cr * 100.0) / 100.0,
                    std::round(cg * 100.0) / 100.0,
                    std::round(cb * 100.0) / 100.0,
                    std::round(ca * 100.0) / 100.0
                };
                parts.push_back(std::move(po));
            };

            processPart(obj);
            for (const auto& child_ptr : obj->getChildren())
            {
                processPart(child_ptr.get());
            }
        }

        out["parts"] = std::move(parts);
        out["wall_segments"] = std::move(wall_segments);

        // Include currently placed Private Scene plants so Home Decor can coordinate indoor & outdoor design!
        boost::json::array priv_plants;
        if (auto* bridge = hybridworld::inrealm::InRealmSlHostBridge::getInstance())
        {
            const auto& bld = bridge->sceneBuilder();
            const auto anchor = bld.anchorPosition();
            const float wy = bld.worldYawRad();
            const float cw = std::cos(wy);
            const float sw = std::sin(wy);
            for (const auto& it : bld.itemsSnapshot())
            {
                if (it.id.rfind("plantpack:", 0) != 0) continue;
                const float ax = anchor[0] + it.position[0] * cw - it.position[1] * sw;
                const float ay = anchor[1] + it.position[0] * sw + it.position[1] * cw;
                const float az = anchor[2] + it.position[2];
                const LLVector3 preg = reg->getPosRegionFromAgent(LLVector3(ax, ay, az));
                boost::json::object po;
                po["id"] = it.id;
                po["name"] = it.name;
                po["x"] = std::round(preg.mV[VX] * 100.0) / 100.0;
                po["y"] = std::round(preg.mV[VY] * 100.0) / 100.0;
                po["z"] = std::round(preg.mV[VZ] * 100.0) / 100.0;
                po["scale"] = std::round(it.scale[0] * 100.0) / 100.0;
                priv_plants.push_back(std::move(po));
            }
        }
        out["private_plants"] = std::move(priv_plants);
        return out;
    }

    // Apply exact drag-and-drop manual placements from Web Parcel Map directly into SL 3D scene!
    bool applyManualPlacements(const std::vector<InRealmManualPlacement>& items, bool allow_change_parcel, std::string& out_msg)
    {
        if (mCatalog.empty()) loadCatalog(false);
        LLViewerRegion* reg = gAgent.getRegion();
        LLParcel* par = LLViewerParcelMgr::getInstance() ? LLViewerParcelMgr::getInstance()->getAgentParcel() : nullptr;
        if (!reg || !par)
        {
            out_msg = "Not currently inside a valid SL parcel";
            return false;
        }
        const std::string cur_reg = reg->getName();
        const int32_t cur_pid = par->getLocalID();

        auto* bridge = hybridworld::inrealm::InRealmSlHostBridge::getInstance();
        auto& builder = bridge->sceneBuilder();

        if (items.empty())
        {
            {
                std::lock_guard<std::mutex> lk(mMutex);
                mLastManualPlacements.clear();
            }
            clearPrivateScene(false);
            out_msg = "Cleared all placements on the map";
            return true;
        }

        const LLVector3 av_pos = gAgent.getPositionAgent();
        const LLVector3 pmin = par->getAABBMin();
        const LLVector3 pmax = par->getAABBMax();
        const float cx = (pmin.mV[VX] + pmax.mV[VX]) * 0.5f;
        const float cy = (pmin.mV[VY] + pmax.mV[VY]) * 0.5f;
        const float base_z = std::max(av_pos.mV[VZ] - 0.8f, 20.0f);

        auto anchor = builder.anchorPosition();
        const bool anchor_unset = (anchor[0] == 0.0f && anchor[1] == 0.0f && anchor[2] == 0.0f);
        const bool anchor_too_far_z = std::fabs(anchor[2] - base_z) > 35.0f;
        if (anchor_unset || anchor_too_far_z)
        {
            anchor = {cx, cy, base_z};
            builder.setAnchorPosition(anchor);
        }
        bridge->enableInRealmModeManually();

        const float wy_rad = builder.worldYawRad();
        const float cw = std::cos(-wy_rad);
        const float sw = std::sin(-wy_rad);

        std::unordered_map<std::string, InRealmPlantCatalogEntry> by_id;
        {
            std::lock_guard<std::mutex> lk(mMutex);
            for (const auto& c : mCatalog) by_id[c.id] = c;
        }

        std::vector<InRealmPlantInstanceSpec> instances;
        std::map<std::string, int> counts_map;
        int seq = 0;
        for (const auto& mp : items)
        {
            if (seq >= 60) break;
            auto it = by_id.find(mp.plant_id);
            if (it == by_id.end()) continue;
            const auto& plant = it->second;

            float wz = base_z;
            float glb_z = 0.0f;
            if (builder.sampleGlbSurfaceHeight(mp.x, mp.y, glb_z) && std::fabs(glb_z - base_z) <= 35.0f)
            {
                wz = glb_z;
            }
            else
            {
                const float lz = reg->getLand().resolveHeightRegion(LLVector3(mp.x, mp.y, 0.0f));
                if (lz > 0.1f && std::fabs(lz - base_z) <= 20.0f) wz = lz;
            }

            const float rx = mp.x - anchor[0];
            const float ry = mp.y - anchor[1];
            const float rel_x = rx * cw - ry * sw;
            const float rel_y = rx * sw + ry * cw;
            const float rel_z = (wz - plant.sink) - anchor[2];

            const float yaw = mp.yaw_deg * 3.14159265f / 180.0f;
            std::array<float, 4> quat = {0.0f, 0.0f, std::sin(yaw * 0.5f), std::cos(yaw * 0.5f)};
            const float scl = std::clamp(mp.scale, 0.25f, 4.0f);

            InRealmPlantInstanceSpec inst;
            inst.id = "plantpack:" + std::to_string(++seq) + ":" + plant.id;
            inst.plant_id = plant.id;
            inst.name = "[Plant] " + plant.name;
            inst.glb = plant.glb;
            inst.rel_pos = {rel_x, rel_y, rel_z};
            inst.quat_xyzw = quat;
            inst.scale = {scl, scl, scl};
            instances.push_back(std::move(inst));
            counts_map[plant.id]++;
        }

        hybridworld::inrealm::clearInRealmPlantPackModels(builder);
        std::unordered_map<std::string, std::pair<std::vector<uint8_t>, std::string>> glb_cache;
        int loaded_ok = 0;
        for (const auto& inst : instances)
        {
            auto it = glb_cache.find(inst.plant_id);
            if (it == glb_cache.end())
            {
                std::vector<uint8_t> bytes;
                std::string local_path;
                if (loadPlantGlbBytes(inst.glb, bytes, &local_path))
                    it = glb_cache.emplace(inst.plant_id, std::make_pair(std::move(bytes), std::move(local_path))).first;
                else
                    it = glb_cache.emplace(inst.plant_id, std::make_pair(std::vector<uint8_t>{}, std::string{})).first;
            }
            if (it->second.first.empty()) continue;
            std::string err;
            const std::string asset_ref = !it->second.second.empty() ? it->second.second : ("plantpack:" + inst.plant_id);
            if (builder.loadCloudModel(inst.id, inst.name, asset_ref,
                                       it->second.first, inst.rel_pos, inst.quat_xyzw, inst.scale, err))
            {
                ++loaded_ok;
            }
        }

        {
            std::lock_guard<std::mutex> lk(mMutex);
            mLastManualPlacements = items;
            mSelectedQty = counts_map;
            mBoundRegion = cur_reg;
            mBoundParcelId = cur_pid;
            saveAvatarBindingLocked(instances);
        }

        out_msg = "Synced " + std::to_string(loaded_ok) + " assets to the SL 3D scene in real time at map positions";
        return loaded_ok > 0;
    }

    void clearPrivateScene(bool clear_binding)
    {
        auto* bridge = hybridworld::inrealm::InRealmSlHostBridge::getInstance();
        hybridworld::inrealm::clearInRealmPlantPackModels(bridge->sceneBuilder());
        if (clear_binding)
        {
            int st = 0;
            std::string body;
            httpRequestJson("DELETE", cloudApiBase() + "/api/v1/inrealm/private-scene/mine", "", avatarHeaders(), st, body);
            std::lock_guard<std::mutex> lk(mMutex);
            mBoundRegion.clear();
            mBoundParcelId = -1;
            const std::string av = gAgent.getID().asString();
            if (!av.empty())
            {
                std::error_code ec;
                std::filesystem::remove(privateScenePathForAvatar(av), ec);
            }
        }
    }

    // Called whenever ANY visitor enters or changes parcels: loads all Private Plant Pack scenes on that parcel!
    void syncParcelPrivateScenesForVisitor(const std::string& region_name, int32_t parcel_local_id)
    {
        if (region_name.empty() || parcel_local_id <= 0) return;
        auto* bridge = hybridworld::inrealm::InRealmSlHostBridge::getInstance();
        auto& builder = bridge->sceneBuilder();

        const std::string url = cloudApiBase() + "/api/v1/inrealm/private-scene/parcel?region_name=" +
                                urlEncodeSimple(region_name) + "&parcel_local_id=" + std::to_string(parcel_local_id);
        int status = 0;
        std::string body;
        if (!httpRequestJson("GET", url, "", {}, status, body) || status < 200 || status >= 300)
        {
            return;
        }

        try
        {
            auto parsed = boost::json::parse(body);
            if (!parsed.is_object() || !parsed.as_object().if_contains("scenes") || !parsed.as_object().at("scenes").is_array())
            {
                return;
            }
            const auto& scenes = parsed.as_object().at("scenes").as_array();
            hybridworld::inrealm::clearInRealmPlantPackModels(builder);
            if (scenes.empty()) return;

            std::unordered_map<std::string, std::vector<uint8_t>> glb_cache;
            int loaded_total = 0;
            for (const auto& sv : scenes)
            {
                if (!sv.is_object()) continue;
                const auto& so = sv.as_object();
                if (!so.if_contains("instances") || !so.at("instances").is_array()) continue;

                // If no Public Scene has set an anchor yet, adopt the Private Scene's anchor & enable InRealm mode
                auto cur_anchor = builder.anchorPosition();
                if (cur_anchor[0] == 0.0f && cur_anchor[1] == 0.0f && cur_anchor[2] == 0.0f &&
                    so.if_contains("anchor") && so.at("anchor").is_array() && so.at("anchor").as_array().size() >= 3)
                {
                    const auto& a = so.at("anchor").as_array();
                    builder.setAnchorPosition({
                        static_cast<float>(a[0].to_number<double>()),
                        static_cast<float>(a[1].to_number<double>()),
                        static_cast<float>(a[2].to_number<double>())
                    });
                }

                for (const auto& iv : so.at("instances").as_array())
                {
                    if (!iv.is_object()) continue;
                    const auto& io = iv.as_object();
                    std::string id = io.if_contains("id") && io.at("id").is_string() ? io.at("id").as_string().c_str() : "";
                    std::string pid = io.if_contains("plant_id") && io.at("plant_id").is_string() ? io.at("plant_id").as_string().c_str() : "";
                    std::string name = io.if_contains("name") && io.at("name").is_string() ? io.at("name").as_string().c_str() : pid;
                    std::string glb = io.if_contains("glb") && io.at("glb").is_string() ? io.at("glb").as_string().c_str() : "";
                    if (id.empty() || pid.empty() || glb.empty()) continue;
                    if (id.rfind("plantpack:", 0) != 0) id = "plantpack:" + id;

                    std::array<float, 3> rpos{0, 0, 0};
                    std::array<float, 4> quat{0, 0, 0, 1};
                    std::array<float, 3> scl{1, 1, 1};
                    if (io.if_contains("rel_pos") && io.at("rel_pos").is_array() && io.at("rel_pos").as_array().size() >= 3)
                    {
                        const auto& p = io.at("rel_pos").as_array();
                        rpos = {static_cast<float>(p[0].to_number<double>()), static_cast<float>(p[1].to_number<double>()), static_cast<float>(p[2].to_number<double>())};
                    }
                    if (io.if_contains("quat") && io.at("quat").is_array() && io.at("quat").as_array().size() >= 4)
                    {
                        const auto& q = io.at("quat").as_array();
                        quat = {static_cast<float>(q[0].to_number<double>()), static_cast<float>(q[1].to_number<double>()), static_cast<float>(q[2].to_number<double>()), static_cast<float>(q[3].to_number<double>())};
                    }
                    if (io.if_contains("scale") && io.at("scale").is_array() && io.at("scale").as_array().size() >= 3)
                    {
                        const auto& s = io.at("scale").as_array();
                        scl = {static_cast<float>(s[0].to_number<double>()), static_cast<float>(s[1].to_number<double>()), static_cast<float>(s[2].to_number<double>())};
                    }

                    auto it = glb_cache.find(pid);
                    if (it == glb_cache.end())
                    {
                        std::vector<uint8_t> bytes;
                        loadPlantGlbBytes(glb, bytes);
                        it = glb_cache.emplace(pid, std::move(bytes)).first;
                    }
                    if (it->second.empty()) continue;

                    std::string err;
                    if (builder.loadCloudModel(id, name, "plantpack:" + pid, it->second, rpos, quat, scl, err))
                    {
                        ++loaded_total;
                    }
                }
            }
            if (loaded_total > 0)
            {
                bridge->enableInRealmModeManually();
            }
        }
        catch (...) {}
    }

private:
    void loadAvatarBindingLocked()
    {
        const std::string av = gAgent.getID().asString();
        if (av.empty() || av == mLoadedAvatarId) return;
        mLoadedAvatarId = av;
        std::vector<uint8_t> raw;
        if (!readFileBytes(privateScenePathForAvatar(av), raw)) return;
        try
        {
            auto val = boost::json::parse(std::string(raw.begin(), raw.end()));
            const auto& o = val.as_object();
            if (auto* v = o.if_contains("region_name"); v && v->is_string()) mBoundRegion = v->as_string().c_str();
            if (auto* v = o.if_contains("parcel_local_id"); v && v->is_number()) mBoundParcelId = static_cast<int32_t>(v->to_number<int64_t>());
            if (auto* v = o.if_contains("seed"); v && v->is_number()) mSeed = static_cast<uint32_t>(v->to_number<int64_t>());
            if (auto* v = o.if_contains("density"); v && v->is_string()) mDensity = v->as_string().c_str();
            if (auto* v = o.if_contains("foundation_planting"); v && v->is_bool()) mFoundationPlanting = v->as_bool();
            if (auto* v = o.if_contains("counts"); v && v->is_object())
            {
                mSelectedQty.clear();
                for (const auto& kv : v->as_object())
                {
                    if (kv.value().is_number())
                    {
                        const int q = static_cast<int>(kv.value().to_number<double>());
                        if (q > 0) mSelectedQty[std::string(kv.key())] = q;
                    }
                }
            }
        }
        catch (...) {}
    }

    void saveAvatarBindingLocked(const std::vector<InRealmPlantInstanceSpec>& instances) const
    {
        const std::string av = gAgent.getID().asString();
        if (av.empty()) return;
        boost::json::object root;
        root["region_name"] = mBoundRegion;
        root["parcel_local_id"] = mBoundParcelId;
        root["seed"] = static_cast<int64_t>(mSeed);
        root["density"] = mDensity;
        root["foundation_planting"] = mFoundationPlanting;
        boost::json::object cnts;
        for (const auto& kv : mSelectedQty) cnts[kv.first] = kv.second;
        root["counts"] = std::move(cnts);
        root["instance_count"] = static_cast<int64_t>(instances.size());
        const std::string out = boost::json::serialize(root);
        std::vector<uint8_t> bytes(out.begin(), out.end());
        writeFileBytes(privateScenePathForAvatar(av), bytes);
    }

    mutable std::mutex mMutex;
    std::string mBaseUrl = "https://inrealm.cc/plant-pack/";
    std::vector<InRealmPlantCatalogEntry> mCatalog;
    std::vector<InRealmManualPlacement> mLastManualPlacements;
    std::map<std::string, int> mSelectedQty;
    std::string mDensity = "medium";
    bool mFoundationPlanting = true;
    uint32_t mSeed = 1;
    std::string mLoadedAvatarId;
    std::string mBoundRegion;
    int32_t mBoundParcelId = -1;
};
