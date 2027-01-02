#pragma once

#include "llagent.h"
#include "llagentwearables.h"
#include "llappearancemgr.h"
#include "llavatarnamecache.h"
#include "lldir.h"
#include "llui.h"
#include "llimagepng.h"
#include "llinventorymodel.h"
#include "llinventorypanel.h"
#include "llselectmgr.h"
#include "llviewerwindow.h"
#include "llwindow.h"
#include "lltooldraganddrop.h"
#include "llviewerinventory.h"
#include "llviewerregion.h"
#include "llviewertexture.h"
#include "llviewertexturelist.h"
#include "llvoavatarself.h"
#include "llparcel.h"
#include "llviewerparcelmgr.h"
#include "../../../hybridworld/inrealm_mode/inrealm_sl_host_bridge.h"
#include "inrealm_plant_pack.h"
#include "llweb.h"

#include <boost/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <queue>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

// Lightweight embedded loopback HTTP server (127.0.0.1 only) serving the
// SL Marketplace Inventory UI + thread-safe /api/inventory and /api/action bridge.
// Starts lazily on first click -> zero idle CPU/RAM and zero CEF overhead.
class InRealmMarketplaceInventoryServer
{
public:
    static InRealmMarketplaceInventoryServer& instance()
    {
        static InRealmMarketplaceInventoryServer inst;
        return inst;
    }

    void openInBrowser()
    {
        if (!ensureStarted())
        {
            return;
        }
        const std::string base = "http://127.0.0.1:" + std::to_string(mPort);
        const std::string cdn = "https://inrealm2-api.onrender.com";
        const std::string url = base + "/?api=" + base + "&token=" + mToken + "&cdn=" + cdn;
        LLWeb::loadURLExternal(url);
    }

    void openPlantPackInBrowser()
    {
        if (!ensureStarted())
        {
            return;
        }
        const std::string base = "http://127.0.0.1:" + std::to_string(mPort);
        const std::string url = base + "/plant-pack?api=" + base + "&token=" + mToken;
        LLWeb::loadURLExternal(url);
    }

    void openDollhouseInBrowser()
    {
        if (!ensureStarted())
        {
            return;
        }
        const std::string base = "http://127.0.0.1:" + std::to_string(mPort);
        const std::string url = base + "/dollhouse?api=" + base + "&token=" + mToken;
        LLWeb::loadURLExternal(url);
    }

    std::string panelUrl()
    {
        if (!ensureStarted())
        {
            return "";
        }
        return "http://127.0.0.1:" + std::to_string(mPort) + "/panel?token=" + mToken;
    }

    bool isRunning() const { return mRunning.load(); }
    int port() const { return mPort; }

    // Called from SL main thread (via doOnIdleRepeating) to execute queued requests safely
    void pumpMainThread()
    {
        std::vector<std::shared_ptr<PendingJob>> batch;
        {
            std::lock_guard<std::mutex> lk(mJobMutex);
            while (!mJobs.empty())
            {
                batch.push_back(std::move(mJobs.front()));
                mJobs.pop();
            }
        }
        for (auto& job : batch)
        {
            if (job->kind == JobKind::GetInventory)
            {
                job->response_status = 200;
                job->response_body = buildInventoryJson();
            }
            else if (job->kind == JobKind::PostAction)
            {
                executeActionJson(job->request_body, job->response_status, job->response_body);
            }
            else if (job->kind == JobKind::GetThumb)
            {
                fetchThumbnailPng(job->thumb_uuid, job->response_status, job->response_body);
            }
            else if (job->kind == JobKind::GetPanelState)
            {
                job->response_status = 200;
                job->response_body = buildPanelStateJson();
            }
            else if (job->kind == JobKind::PostPanelCmd)
            {
                executePanelCmdJson(job->request_body, job->response_status, job->response_body);
            }
            else if (job->kind == JobKind::GetPlantPackState)
            {
                job->response_status = 200;
                job->response_body = buildPlantPackStateJson("", true);
            }
            else if (job->kind == JobKind::PostPlantPackAction)
            {
                executePlantPackActionJson(job->request_body, job->response_status, job->response_body);
            }
            else if (job->kind == JobKind::GetFurniture)
            {
                job->response_status = 200;
                job->response_body = buildFurnitureJson();
            }
            else if (job->kind == JobKind::GetDollhouseScene)
            {
                float slice_off = 1.3f;
                if (!job->request_body.empty())
                {
                    try { slice_off = std::stof(job->request_body); } catch (...) {}
                }
                job->response_status = 200;
                job->response_body = boost::json::serialize(
                    InRealmPrivatePlantPackManager::instance().buildDollhouseJson(slice_off));
            }
            {
                std::lock_guard<std::mutex> lk(job->mtx);
                job->done = true;
            }
            job->cv.notify_one();
        }
    }

    void shutdown()
    {
        if (!mRunning.exchange(false)) return;
#ifdef _WIN32
        if (mListenSocket != INVALID_SOCKET)
        {
            closesocket(mListenSocket);
            mListenSocket = INVALID_SOCKET;
        }
#endif
        if (mThread.joinable())
        {
            mThread.join();
        }
    }

private:
    enum class JobKind { GetInventory, PostAction, GetThumb, GetPanelState, PostPanelCmd, GetPlantPackState, PostPlantPackAction, GetFurniture, GetDollhouseScene };

    struct PendingJob
    {
        JobKind kind = JobKind::GetInventory;
        std::string request_body;
        std::string thumb_uuid;
        int response_status = 200;
        std::string response_body;
        std::mutex mtx;
        std::condition_variable cv;
        bool done = false;
    };

    static std::filesystem::path thumbCacheDir()
    {
#ifdef _WIN32
        if (const char* local = std::getenv("LOCALAPPDATA"))
        {
            return std::filesystem::path(local) / "InRealmViewer" / "inv_thumbs";
        }
#endif
        std::error_code ec;
        return std::filesystem::temp_directory_path(ec) / "InRealmViewer_inv_thumbs";
    }

    static bool readThumbFromDisk(const std::string& uuid_str, std::string& out_png)
    {
        if (uuid_str.size() != 36) return false;
        const auto p = thumbCacheDir() / (uuid_str + ".png");
        std::ifstream in(p, std::ios::binary);
        if (!in.is_open()) return false;
        in.seekg(0, std::ios::end);
        const auto sz = in.tellg();
        if (sz <= 0 || sz > 2 * 1024 * 1024) return false;
        in.seekg(0, std::ios::beg);
        out_png.resize(static_cast<size_t>(sz));
        return static_cast<bool>(in.read(out_png.data(), sz));
    }

    static void saveThumbToDisk(const std::string& uuid_str, const std::string& png)
    {
        if (uuid_str.size() != 36 || png.empty()) return;
        std::error_code ec;
        const auto dir = thumbCacheDir();
        std::filesystem::create_directories(dir, ec);
        std::ofstream out(dir / (uuid_str + ".png"), std::ios::binary | std::ios::trunc);
        if (out.is_open())
        {
            out.write(png.data(), static_cast<std::streamsize>(png.size()));
        }
    }

    static void fetchThumbnailPng(const std::string& uuid_str, int& out_status, std::string& out_png)
    {
        out_png.clear();
        if (readThumbFromDisk(uuid_str, out_png))
        {
            out_status = 200;
            return;
        }
        LLUUID id(uuid_str);
        if (id.isNull())
        {
            out_status = 404;
            return;
        }
        LLViewerFetchedTexture* tex = LLViewerTextureManager::getFetchedTexture(id);
        if (!tex)
        {
            out_status = 404;
            return;
        }
        tex->setBoostLevel(LLGLTexture::BOOST_UI);
        tex->forceToSaveRawImage(2, 15.f);
        LLImageRaw* raw = tex->getRawImage();
        if (!raw || raw->getWidth() <= 0 || raw->getHeight() <= 0 || raw->getDataSize() <= 0)
        {
            // Still downloading from SL asset server
            out_status = 202;
            return;
        }
        // Make a resized copy (<= 256px) so PNGs stay ~8-20KB and load instantaneously
        LLPointer<LLImageRaw> copy = new LLImageRaw(raw->getData(), raw->getWidth(), raw->getHeight(), raw->getComponents());
        const S32 max_dim = 256;
        if (copy->getWidth() > max_dim || copy->getHeight() > max_dim)
        {
            const F32 s = static_cast<F32>(max_dim) / static_cast<F32>(llmax(copy->getWidth(), copy->getHeight()));
            const S32 nw = llmax(16, static_cast<S32>(copy->getWidth() * s));
            const S32 nh = llmax(16, static_cast<S32>(copy->getHeight() * s));
            copy->scale(nw, nh);
        }
        LLPointer<LLImagePNG> png = new LLImagePNG();
        if (png->encode(copy, 0.f) && png->getData() && png->getDataSize() > 0)
        {
            out_png.assign(reinterpret_cast<const char*>(png->getData()), png->getDataSize());
            saveThumbToDisk(uuid_str, out_png);
            out_status = 200;
            return;
        }
        out_status = 404;
    }

    ~InRealmMarketplaceInventoryServer()
    {
        shutdown();
    }

    static std::string loadOrCreateToken()
    {
        if (gDirUtilp)
        {
            const std::string path = gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, "inrealm_inv_token.txt");
            if (!path.empty())
            {
                std::ifstream in(path);
                if (in.is_open())
                {
                    std::string tok;
                    std::getline(in, tok);
                    LLStringUtil::trim(tok);
                    if (tok.size() >= 16)
                    {
                        std::transform(tok.begin(), tok.end(), tok.begin(), ::tolower);
                        return tok;
                    }
                }
                const std::string fresh = generateToken();
                std::ofstream out(path, std::ios::trunc);
                if (out.is_open()) out << fresh;
                return fresh;
            }
        }
        return generateToken();
    }

    static std::string generateToken()
    {
        std::random_device rd;
        std::mt19937_64 gen(rd());
        const uint64_t a = gen();
        const uint64_t b = gen();
        char buf[33] = {};
        std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                      static_cast<unsigned long long>(a),
                      static_cast<unsigned long long>(b));
        return std::string(buf);
    }

    static std::string folderTypeLabel(LLFolderType::EType ft)
    {
        switch (ft)
        {
            case LLFolderType::FT_CLOTHING:        return "Clothing";
            case LLFolderType::FT_BODYPART:        return "Body Parts";
            case LLFolderType::FT_OBJECT:          return "Objects";
            case LLFolderType::FT_TEXTURE:         return "Textures";
            case LLFolderType::FT_SOUND:           return "Sounds";
            case LLFolderType::FT_ANIMATION:       return "Animations";
            case LLFolderType::FT_GESTURE:         return "Gestures";
            case LLFolderType::FT_NOTECARD:        return "Notecards";
            case LLFolderType::FT_LANDMARK:        return "Landmarks";
            case LLFolderType::FT_LSL_TEXT:        return "Scripts";
            case LLFolderType::FT_CALLINGCARD:     return "Calling Cards";
            case LLFolderType::FT_MY_OUTFITS:      return "Outfits";
            case LLFolderType::FT_CURRENT_OUTFIT:  return "Outfits";
            case LLFolderType::FT_INBOX:           return "Received Items";
            case LLFolderType::FT_SETTINGS:        return "Settings";
            case LLFolderType::FT_MATERIAL:        return "Materials";
            default:                               return "Objects";
        }
    }

    static std::string buildFolderPath(const LLUUID& parent_id, std::string& out_top_type)
    {
        std::vector<std::string> parts;
        LLUUID cur = parent_id;
        LLFolderType::EType resolved_ft = LLFolderType::FT_OBJECT;
        const LLUUID root_id = gInventory.getRootFolderID();
        int guard = 0;
        while (!cur.isNull() && cur != root_id && guard++ < 16)
        {
            LLViewerInventoryCategory* cat = gInventory.getCategory(cur);
            if (!cat) break;
            if (cat->getPreferredType() != LLFolderType::FT_NONE)
            {
                resolved_ft = cat->getPreferredType();
            }
            parts.push_back(cat->getName());
            cur = cat->getParentUUID();
        }
        out_top_type = folderTypeLabel(resolved_ft);
        if (parts.empty()) return out_top_type;
        std::string path;
        for (int i = static_cast<int>(parts.size()) - 1; i >= 0; --i)
        {
            if (!path.empty()) path.push_back('/');
            path += parts[i];
        }
        return path;
    }

    static std::string buildInventoryJson()
    {
        boost::json::array arr;
        const LLUUID root_id = gInventory.getRootFolderID();
        if (root_id.isNull())
        {
            return R"({"items":[]})";
        }

        LLInventoryModel::cat_array_t cats;
        LLInventoryModel::item_array_t all_items;
        gInventory.collectDescendents(root_id, cats, all_items, LLInventoryModel::EXCLUDE_TRASH);

        // Count Outfit soft-links first so smart deduplication never breaks outfits
        std::map<LLUUID, int> outfit_refs;
        const LLUUID outfits_root = gInventory.findCategoryUUIDForType(LLFolderType::FT_MY_OUTFITS);
        const LLUUID current_outfit = gInventory.findCategoryUUIDForType(LLFolderType::FT_CURRENT_OUTFIT);
        for (const auto& item : all_items)
        {
            if (!item || !item->getIsLinkType()) continue;
            const LLUUID id = item->getUUID();
            if ((!outfits_root.isNull() && gInventory.isObjectDescendentOf(id, outfits_root)) ||
                (!current_outfit.isNull() && gInventory.isObjectDescendentOf(id, current_outfit)))
            {
                outfit_refs[item->getLinkedUUID()]++;
            }
        }

        const LLUUID self_id = gAgent.getID();
        const bool av_valid = isAgentAvatarValid();
        constexpr size_t kMaxItems = 12000;

        for (const auto& item : all_items)
        {
            if (!item || item->getIsLinkType()) continue;
            // Only expose wearable/rezzable product items (Objects, Clothing, Body Parts) —
            // filters out Textures, Notecards, Landmarks, Animations, Scripts, etc. even inside Received Items!
            const LLAssetType::EType at = item->getType();
            if (at != LLAssetType::AT_OBJECT &&
                at != LLAssetType::AT_CLOTHING &&
                at != LLAssetType::AT_BODYPART)
            {
                continue;
            }
            if (arr.size() >= kMaxItems) break;

            const LLUUID item_id = item->getUUID();
            std::string folder_type;
            std::string folder_path = buildFolderPath(item->getParentUUID(), folder_type);

            std::string creator_name;
            LLAvatarName av_name;
            if (LLAvatarNameCache::get(item->getCreatorUUID(), &av_name))
            {
                creator_name = av_name.getDisplayName();
            }

            const LLUUID thumb_uuid = item->getThumbnailUUID();
            const LLUUID asset_uuid = item->getAssetUUID();
            LLUUID preview_uuid = thumb_uuid;
            if (preview_uuid.isNull() && item->getType() == LLAssetType::AT_TEXTURE && !asset_uuid.isNull())
            {
                preview_uuid = asset_uuid;
            }
            const bool has_preview = !preview_uuid.isNull();

            const LLPermissions& perms = item->getPermissions();
            boost::json::object row;
            row["item_uuid"] = item_id.asString();
            row["asset_uuid"] = asset_uuid.asString();
            if (has_preview)
            {
                row["thumbnail_uuid"] = preview_uuid.asString();
                row["preview_url"] = "http://127.0.0.1:" + std::to_string(instance().mPort) +
                                     "/api/thumb/" + preview_uuid.asString() + "?token=" + instance().mToken;
            }
            row["name"] = item->getName();
            row["asset_type"] = (at == LLAssetType::AT_OBJECT) ? "object"
                : ((at == LLAssetType::AT_CLOTHING) ? "clothing" : "bodypart");
            row["folder_type"] = folder_type;
            row["folder_path"] = folder_path;
            row["creator_uuid"] = item->getCreatorUUID().asString();
            row["creator_name"] = creator_name;
            row["is_worn"] = gAgentWearables.isWearingItem(item_id) ? true : false;
            row["is_attached"] = (av_valid && gAgentAvatarp->isWearingAttachment(item_id)) ? true : false;
            row["can_copy"] = perms.allowCopyBy(self_id) ? true : false;
            row["can_mod"] = perms.allowModifyBy(self_id) ? true : false;
            row["can_trans"] = perms.allowTransferTo(LLUUID::null) ? true : false;
            auto ref_it = outfit_refs.find(item_id);
            row["outfit_ref_count"] = (ref_it != outfit_refs.end()) ? ref_it->second : 0;
            row["created_at"] = static_cast<int64_t>(item->getCreationDate());
            arr.push_back(std::move(row));
        }

        boost::json::object resp;
        resp["items"] = std::move(arr);
        return boost::json::serialize(resp);
    }

    static std::string buildFurnitureJson()
    {
        LLInventoryModel::cat_array_t all_cats;
        LLInventoryModel::item_array_t all_items;
        const LLUUID root_id = gInventory.getRootFolderID();
        const LLUUID trash_id = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
        const LLUUID outfit_id = gInventory.findCategoryUUIDForType(LLFolderType::FT_MY_OUTFITS);
        if (root_id.notNull())
        {
            gInventory.collectDescendents(root_id, all_cats, all_items, LLInventoryModel::EXCLUDE_TRASH);
        }

        auto toLower = [](std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        };
        auto hasAny = [](const std::string& hay, std::initializer_list<const char*> kws) -> bool {
            for (const char* k : kws) { if (hay.find(k) != std::string::npos) return true; }
            return false;
        };

        const LLUUID self_id = gAgent.getID();
        boost::json::array arr;
        constexpr size_t kMaxFurn = 4000;

        for (const auto& item : all_items)
        {
            if (!item || item->getIsLinkType()) continue;
            if (item->getType() != LLAssetType::AT_OBJECT) continue;
            const LLUUID item_id = item->getUUID();
            if (!trash_id.isNull() && gInventory.isObjectDescendentOf(item_id, trash_id)) continue;
            if (!outfit_id.isNull() && gInventory.isObjectDescendentOf(item_id, outfit_id)) continue;
            if (arr.size() >= kMaxFurn) break;

            std::string folder_type;
            std::string folder_path = buildFolderPath(item->getParentUUID(), folder_type);
            const std::string combined = toLower(item->getName() + " " + folder_path);

            // Exclude wearables, HUDs, body parts, unpackers, demos
            const bool is_excluded = hasAny(combined, {
                "hud", "unpack", "unbox", "demo", "hair", "wig", "dress", "shirt", "pants", "jeans",
                "skirt", "bikini", "lingerie", "bra ", "panties", "shoes", "heels", "boots", "sneaker",
                "glasses", "eyelash", "makeup", "lipstick", "nails", "tattoo", "skin", "shape", "eyes",
                "earring", "necklace", "bracelet", "ring ", "ring)", "choker", "collar", "wings", "tail",
                "mesh head", "mesh body", "lelutka", "maitreya", "legacy", "reborn", "kupra", "ao ",
                "animation overrider", "gesture", "landmark", "wear me", "add me", "attach"
            });
            if (is_excluded) continue;

            std::string cat = "other";
            bool is_furniture = false;
            if (hasAny(combined, {"sofa", "couch", "loveseat", "armchair", "recliner", "ottoman", "coffee table", "side table", "end table", "tv ", "television", "fireplace", "bookcase", "bookshelf", "console", "lounge", "living", "沙发", "茶几", "客厅", "书架", "壁炉"}))
            {
                cat = "living"; is_furniture = true;
            }
            else if (hasAny(combined, {"bed", "mattress", "nightstand", "dresser", "wardrobe", "closet", "vanity", "pillow", "blanket", "bedroom", "crib", "床", "衣柜", "床头柜", "卧室", "梳妆台"}))
            {
                cat = "bedroom"; is_furniture = true;
            }
            else if (hasAny(combined, {"dining", "kitchen", "counter", "fridge", "refrigerator", "stove", "oven", "sink", "barstool", "stool", "cupboard", "pantry", "teapot", "coffee maker", "餐桌", "餐椅", "厨房", "橱柜", "吧台"}))
            {
                cat = "dining"; is_furniture = true;
            }
            else if (hasAny(combined, {"lamp", "chandelier", "lantern", "sconce", "pendant", "candle", "light", "lighting", "灯", "吊灯", "台灯", "落地灯", "烛台"}))
            {
                cat = "lighting"; is_furniture = true;
            }
            else if (hasAny(combined, {"rug", "carpet", "curtain", "drape", "painting", "frame", "poster", "mirror", "vase", "potted", "planter", "clock", "shelf", "statue", "sculpture", "cushion", "decor", "art ", "地毯", "窗帘", "镜子", "花瓶", "盆栽", "摆件", "挂画"}))
            {
                cat = "decor"; is_furniture = true;
            }
            else if (hasAny(combined, {"chair", "table", "desk", "cabinet", "bench", "patio", "gazebo", "pergola", "hammock", "swing", "fountain", "bath", "tub", "shower", "toilet", "furniture", "home", "house", "room", "interior", "桌", "椅", "柜", "家具", "浴缸", "庭院"}))
            {
                cat = "outdoor"; is_furniture = true;
            }

            const LLUUID preview_uuid = item->getThumbnailUUID();
            const LLPermissions& perms = item->getPermissions();
            boost::json::object row;
            row["item_uuid"] = item_id.asString();
            row["name"] = item->getName();
            row["folder_path"] = folder_path;
            row["furniture_cat"] = cat;
            row["is_furniture"] = is_furniture;
            row["can_copy"] = perms.allowCopyBy(self_id) ? true : false;
            if (!preview_uuid.isNull())
            {
                row["preview_url"] = "http://127.0.0.1:" + std::to_string(instance().mPort) +
                                     "/api/thumb/" + preview_uuid.asString() + "?token=" + instance().mToken;
            }
            arr.push_back(std::move(row));
        }

        boost::json::object resp;
        resp["items"] = std::move(arr);
        return boost::json::serialize(resp);
    }

    static void bringViewerToFront()
    {
#ifdef _WIN32
        if (gViewerWindow && gViewerWindow->getWindow())
        {
            if (HWND hwnd = static_cast<HWND>(gViewerWindow->getWindow()->getPlatformWindow()))
            {
                if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                BringWindowToTop(hwnd);
            }
        }
#endif
    }

    static void executeActionJson(const std::string& body, int& out_status, std::string& out_body)
    {
        out_status = 200;
        try
        {
            auto parsed = boost::json::parse(body);
            if (!parsed.is_object())
            {
                out_status = 400;
                out_body = R"({"ok":false,"error":"Invalid JSON"})";
                return;
            }
            const auto& o = parsed.as_object();
            const std::string action = (o.if_contains("action") && o.at("action").is_string())
                ? std::string(o.at("action").as_string().c_str()) : "";
            std::vector<LLUUID> uuids;
            if (o.if_contains("item_uuids") && o.at("item_uuids").is_array())
            {
                for (const auto& v : o.at("item_uuids").as_array())
                {
                    if (v.is_string())
                    {
                        LLUUID id(v.as_string().c_str());
                        if (!id.isNull()) uuids.push_back(id);
                    }
                }
            }
            const LLUUID trash_id = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
            int ok_count = 0;
            for (const LLUUID& id : uuids)
            {
                LLViewerInventoryItem* item = gInventory.getItem(id);
                if (!item) continue;
                if (action == "wear" || action == "attach")
                {
                    LLAppearanceMgr::instance().wearItemOnAvatar(id, true, false);
                    bringViewerToFront();
                    ++ok_count;
                }
                else if (action == "take_off")
                {
                    LLAppearanceMgr::instance().removeItemFromAvatar(id);
                    ++ok_count;
                }
                else if (action == "detach")
                {
                    LLAppearanceMgr::instance().removeItemFromAvatar(id);
                    ++ok_count;
                }
                else if (action == "open_folder")
                {
                    if (LLInventoryPanel* panel = LLInventoryPanel::getActiveInventoryPanel(true, true))
                    {
                        panel->setSelection(id, false);
                        bringViewerToFront();
                        ++ok_count;
                    }
                }
                else if (action == "trash")
                {
                    if (!trash_id.isNull())
                    {
                        gInventory.changeItemParent(item, trash_id, false);
                        ++ok_count;
                    }
                }
                else if (action == "rez" || action == "rez_at")
                {
                    if (item->getIsLinkType())
                    {
                        if (LLViewerInventoryItem* linked = gInventory.getLinkedItem(id))
                        {
                            item = linked;
                        }
                    }
                    if (item->getType() != LLAssetType::AT_OBJECT)
                    {
                        out_status = 400;
                        out_body = R"({"ok":false,"error":"Only Object items can be rezzed. Use Wear for Clothing/Skins."})";
                        return;
                    }
                    LLViewerRegion* reg = gAgent.getRegion();
                    if (reg)
                    {
                        const bool is_copyable = item->getPermissions().allowCopyBy(gAgent.getID());
                        const bool remove_item = !is_copyable;
                        LLVector3 ray_start_reg;
                        LLVector3 ray_end_reg;
                        if (action == "rez_at" && o.if_contains("x") && o.if_contains("y"))
                        {
                            const float tx = static_cast<float>(o.at("x").to_number<double>());
                            const float ty = static_cast<float>(o.at("y").to_number<double>());
                            const LLVector3 av_reg = reg->getPosRegionFromAgent(gAgent.getPositionAgent());
                            const float tz = o.if_contains("z")
                                ? static_cast<float>(o.at("z").to_number<double>())
                                : std::max(av_reg.mV[VZ] - 0.85f, 0.0f);
                            ray_start_reg.set(tx, ty, tz + 2.2f);
                            ray_end_reg.set(tx, ty, tz - 4.0f);
                        }
                        else
                        {
                            const bool av_ok = isAgentAvatarValid();
                            const LLVector3 av_pos = av_ok ? gAgentAvatarp->getPositionAgent() : gAgent.getPositionAgent();
                            const LLVector3 av_fwd = av_ok ? (LLVector3::x_axis * gAgentAvatarp->getRotation()) : gAgent.getAtAxis();
                            LLVector3 flat_fwd(av_fwd.mV[VX], av_fwd.mV[VY], 0.0f);
                            if (flat_fwd.magVecSquared() > 1e-4f) flat_fwd.normVec();
                            else flat_fwd.set(1.0f, 0.0f, 0.0f);
                            const LLVector3 col_agent = av_pos + flat_fwd * 2.2f;
                            ray_start_reg = reg->getPosRegionFromAgent(col_agent + LLVector3(0.f, 0.f, 2.5f));
                            ray_end_reg = reg->getPosRegionFromAgent(col_agent + LLVector3(0.f, 0.f, -6.0f));
                        }
                        const bool is_in_trash = gInventory.isObjectDescendentOf(
                            item->getUUID(), gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH));
                        LL_INFOS("InRealm") << "Inventory Rez: item=" << item->getName()
                                            << " uuid=" << item->getUUID()
                                            << " copy=" << (is_copyable ? 1 : 0)
                                            << " finished=" << (item->isFinished() ? 1 : 0)
                                            << " region=" << reg->getName()
                                            << " start=(" << ray_start_reg.mV[VX] << "," << ray_start_reg.mV[VY] << "," << ray_start_reg.mV[VZ] << ")"
                                            << " end=(" << ray_end_reg.mV[VX] << "," << ray_end_reg.mV[VY] << "," << ray_end_reg.mV[VZ] << ")"
                                            << LL_ENDL;
                        LLMessageSystem* msg = gMessageSystem;
                        msg->newMessageFast(_PREHASH_RezObject);
                        msg->nextBlockFast(_PREHASH_AgentData);
                        msg->addUUIDFast(_PREHASH_AgentID, gAgent.getID());
                        msg->addUUIDFast(_PREHASH_SessionID, gAgent.getSessionID());
                        msg->addUUIDFast(_PREHASH_GroupID, gAgent.getGroupID());
                        msg->nextBlockFast(_PREHASH_RezData);
                        msg->addUUIDFast(_PREHASH_FromTaskID, LLUUID::null);
                        msg->addU8Fast(_PREHASH_BypassRaycast, 0);
                        msg->addVector3Fast(_PREHASH_RayStart, ray_start_reg);
                        msg->addVector3Fast(_PREHASH_RayEnd, ray_end_reg);
                        msg->addUUIDFast(_PREHASH_RayTargetID, LLUUID::null);
                        msg->addBOOLFast(_PREHASH_RayEndIsIntersection, FALSE);
                        msg->addBOOLFast(_PREHASH_RezSelected, TRUE);
                        msg->addBOOLFast(_PREHASH_RemoveItem, remove_item ? TRUE : FALSE);
                        msg->addU32Fast(_PREHASH_ItemFlags, item->getFlags());
                        msg->addU32Fast(_PREHASH_GroupMask, item->getPermissions().getMaskGroup());
                        msg->addU32Fast(_PREHASH_EveryoneMask, item->getPermissions().getMaskEveryone());
                        msg->addU32Fast(_PREHASH_NextOwnerMask, item->getPermissions().getMaskNextOwner());
                        const LLUUID orig_folder = item->getParentUUID();
                        if (is_in_trash)
                        {
                            item->setParent(LLUUID::null);
                        }
                        msg->nextBlockFast(_PREHASH_InventoryData);
                        item->packMessage(msg);
                        msg->sendReliable(reg->getHost());
                        item->setParent(orig_folder);
                        LLSelectMgr::getInstance()->deselectAll();
                        if (action != "rez_at") bringViewerToFront();
                        ++ok_count;
                    }
                }
            }
            boost::json::object resp;
            resp["ok"] = true;
            resp["processed"] = ok_count;
            out_body = boost::json::serialize(resp);
        }
        catch (const std::exception& e)
        {
            out_status = 400;
            boost::json::object resp;
            resp["ok"] = false;
            resp["error"] = e.what();
            out_body = boost::json::serialize(resp);
        }
    }

    // Returns the current UI language code (e.g. "en", "zh", "ja") and, if it carries a
    // region suffix ("zh-CN", "pt_BR"), also its short form. Falls back to "en".
    static std::vector<std::string> htmlLanguageCodes()
    {
        std::vector<std::string> codes;
        std::string lang = LLUI::getLanguage();
        if (lang.empty()) lang = "en";
        const size_t sep = lang.find_first_of("-_");
        const std::string short_lang = (sep == std::string::npos) ? lang : lang.substr(0, sep);
        if (lang != "en") codes.push_back(lang);
        if (short_lang != "en" && short_lang != lang) codes.push_back(short_lang);
        codes.push_back("en");
        return codes;
    }

    // Builds candidate paths for "<base>[_<lang>].html": localized file first, English fallback last.
    static void appendLocalizedHtmlCandidates(std::vector<std::filesystem::path>& candidates,
                                              const std::string& base_name)
    {
        const std::vector<std::string> codes = htmlLanguageCodes();
        if (gDirUtilp)
        {
            for (const auto& code : codes)
            {
                const std::string name = (code == "en") ? (base_name + ".html") : (base_name + "_" + code + ".html");
                candidates.emplace_back(gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, name));
            }
        }
        for (const auto& code : codes)
        {
            const std::string name = (code == "en") ? (base_name + ".html") : (base_name + "_" + code + ".html");
            candidates.emplace_back("J:/sl-hybrid-viewer-bin/app_settings/" + name);
        }
        for (const auto& code : codes)
        {
            const std::string name = (code == "en") ? (base_name + ".html") : (base_name + "_" + code + ".html");
            candidates.emplace_back("J:/sl-hybrid-viewer/indra/newview/app_settings/" + name);
        }
    }

    static std::string readPlantPackHtmlFile()
    {
        std::vector<std::filesystem::path> candidates;
        appendLocalizedHtmlCandidates(candidates, "inrealm_plant_pack");
        for (const auto& p : candidates)
        {
            std::ifstream ifs(p, std::ios::binary);
            if (ifs)
            {
                std::ostringstream ss;
                ss << ifs.rdbuf();
                return ss.str();
            }
        }
        return "<html><body><h3>inrealm_plant_pack.html not found</h3></body></html>";
    }

    static std::string readDollhouseHtmlFile()
    {
        std::vector<std::filesystem::path> candidates;
        appendLocalizedHtmlCandidates(candidates, "inrealm_dollhouse");
        for (const auto& p : candidates)
        {
            std::ifstream ifs(p, std::ios::binary);
            if (ifs)
            {
                std::ostringstream ss;
                ss << ifs.rdbuf();
                return ss.str();
            }
        }
        return "<html><body><h3>inrealm_dollhouse.html not found</h3></body></html>";
    }

    static std::string buildPlantPackStateJson(const std::string& message, bool force_refresh = false)
    {
        auto& mgr = InRealmPrivatePlantPackManager::instance();
        if (force_refresh || mgr.catalog().empty())
        {
            mgr.loadCatalog(force_refresh);
        }
        boost::json::object root;
        root["baseUrl"] = mgr.baseUrl();
        root["density"] = mgr.density();
        root["foundation"] = mgr.foundationPlanting();
        root["message"] = message;
        boost::json::array arr;
        for (const auto& p : mgr.catalog())
        {
            boost::json::object item;
            item["id"] = p.id;
            item["name"] = p.name;
            item["biome"] = p.biome;
            item["layer"] = p.layer;
            item["thumb"] = p.thumb;
            item["triangles"] = p.triangles;
            item["qty"] = mgr.getQty(p.id);
            arr.push_back(std::move(item));
        }
        root["catalog"] = std::move(arr);
        root["parcel_map"] = mgr.buildParcelMapJson();
        return boost::json::serialize(root);
    }

    static void executePlantPackActionJson(const std::string& req_body, int& out_status, std::string& out_body)
    {
        out_status = 200;
        std::string msg;
        try
        {
            auto val = boost::json::parse(req_body);
            const auto& obj = val.as_object();
            const std::string action = obj.if_contains("action") && obj.at("action").is_string()
                ? std::string(obj.at("action").as_string().c_str()) : "";
            auto& mgr = InRealmPrivatePlantPackManager::instance();
            if (mgr.catalog().empty()) mgr.loadCatalog(false);

            if (action == "set_qty")
            {
                const std::string pid = obj.if_contains("plant_id") && obj.at("plant_id").is_string()
                    ? std::string(obj.at("plant_id").as_string().c_str()) : "";
                const int qty = obj.if_contains("qty") && obj.at("qty").is_int64()
                    ? static_cast<int>(obj.at("qty").as_int64()) : 0;
                mgr.setQty(pid, qty);
                msg = "Quantity updated";
            }
            else if (action == "preset")
            {
                const std::string biome = obj.if_contains("biome") && obj.at("biome").is_string()
                    ? std::string(obj.at("biome").as_string().c_str()) : "alpine";
                mgr.applyPreset(biome);
                msg = "Applied eco preset: " + biome;
            }
            else if (action == "density")
            {
                const std::string d = obj.if_contains("density") && obj.at("density").is_string()
                    ? std::string(obj.at("density").as_string().c_str()) : "medium";
                mgr.setDensity(d);
                msg = "Density switched: " + d;
            }
            else if (action == "foundation")
            {
                const bool en = obj.if_contains("enabled") && obj.at("enabled").is_bool()
                    ? obj.at("enabled").as_bool() : true;
                mgr.setFoundationPlanting(en);
                msg = en ? "Foundation planting enabled" : "Foundation planting disabled";
            }
            else if (action == "rez" || action == "change_parcel")
            {
                mgr.rezPrivateSceneOnCurrentParcel(action == "change_parcel", msg);
            }
            else if (action == "reroll")
            {
                mgr.nextSeed();
                mgr.rezPrivateSceneOnCurrentParcel(false, msg);
            }
            else if (action == "clear")
            {
                mgr.clearPrivateScene(false);
                msg = "Cleared plant placements on this parcel";
            }
            else if (action == "apply_manual")
            {
                std::vector<InRealmManualPlacement> mlist;
                if (obj.if_contains("items") && obj.at("items").is_array())
                {
                    for (const auto& iv : obj.at("items").as_array())
                    {
                        if (!iv.is_object()) continue;
                        const auto& io = iv.as_object();
                        InRealmManualPlacement mp;
                        if (auto* v = io.if_contains("plant_id"); v && v->is_string()) mp.plant_id = v->as_string().c_str();
                        if (auto* v = io.if_contains("x"); v && v->is_number()) mp.x = static_cast<float>(v->to_number<double>());
                        if (auto* v = io.if_contains("y"); v && v->is_number()) mp.y = static_cast<float>(v->to_number<double>());
                        if (auto* v = io.if_contains("scale"); v && v->is_number()) mp.scale = static_cast<float>(v->to_number<double>());
                        if (auto* v = io.if_contains("yaw_deg"); v && v->is_number()) mp.yaw_deg = static_cast<float>(v->to_number<double>());
                        if (!mp.plant_id.empty()) mlist.push_back(std::move(mp));
                    }
                }
                mgr.applyManualPlacements(mlist, true, msg);
            }
            else if (action == "save_private")
            {
                const std::string title = obj.if_contains("title") && obj.at("title").is_string()
                    ? std::string(obj.at("title").as_string().c_str()) : "";
                if (!title.empty())
                {
                    if (auto* bridge = hybridworld::inrealm::InRealmSlHostBridge::getInstance())
                    {
                        bridge->handleChatCommand("/inrealm save_private " + title, 0);
                        msg = "Saving private scene \"" + title + "\"...";
                    }
                }
                else
                {
                    msg = "Please enter a scene name";
                }
            }
        }
        catch (...)
        {
            msg = "Failed to parse the request";
        }
        out_body = buildPlantPackStateJson(msg);
    }

    static std::string readHtmlFile()
    {
        std::vector<std::filesystem::path> candidates;
        if (gDirUtilp)
        {
            candidates.emplace_back(gDirUtilp->getExpandedFilename(LL_PATH_APP_SETTINGS, "marketplace_inventory.html"));
        }
        candidates.emplace_back("J:/sl-hybrid-viewer-bin/app_settings/marketplace_inventory.html");
        candidates.emplace_back("J:/sl-hybrid-viewer/indra/newview/app_settings/marketplace_inventory.html");
        for (const auto& p : candidates)
        {
            std::ifstream in(p, std::ios::binary);
            if (in.is_open())
            {
                std::ostringstream ss;
                ss << in.rdbuf();
                std::string s = ss.str();
                if (!s.empty()) return s;
            }
        }
        return "<html><body><h2>marketplace_inventory.html not found in app_settings.</h2></body></html>";
    }

    std::string readPanelHtmlFile() const
    {
        std::vector<std::filesystem::path> candidates;
        appendLocalizedHtmlCandidates(candidates, "inrealm_panel");
        for (const auto& p : candidates)
        {
            std::ifstream in(p, std::ios::binary);
            if (in.is_open())
            {
                std::ostringstream ss;
                ss << in.rdbuf();
                std::string s = ss.str();
                if (!s.empty()) return s;
            }
        }
        return "<html><body style='background:#141312;color:#F4EEE1'><h2>inrealm_panel.html not found.</h2></body></html>";
    }

    std::string buildPanelStateJson() const
    {
        boost::json::object obj;
        obj["ok"] = true;
        std::string region_name = "unknown";
        double av_z = 20.0;
        if (LLViewerRegion* reg = gAgent.getRegion())
        {
            region_name = reg->getName();
            av_z = reg->getPosRegionFromGlobal(gAgent.getPositionGlobal()).mV[VZ];
        }
        S32 parcel_id = 0;
        if (LLParcel* cur = LLViewerParcelMgr::getInstance()->getAgentParcel())
        {
            parcel_id = cur->getLocalID();
        }
        std::string av_name;
        if (gAgent.getID().notNull())
        {
            LLAvatarName avn;
            if (LLAvatarNameCache::get(gAgent.getID(), &avn)) av_name = avn.getDisplayName();
        }
        obj["region"] = region_name;
        obj["parcel_id"] = static_cast<int64_t>(parcel_id);
        obj["avatar_z"] = av_z;
        obj["avatar_name"] = av_name;
        obj["inrealm_active"] = (hybridworld::inrealm::InRealmSlHostBridge::getInstance()->controller().mode() ==
                                 hybridworld::inrealm::ViewerRenderMode::InRealmParcelMode);
        return boost::json::serialize(obj);
    }

    void executePanelCmdJson(const std::string& body, int& out_status, std::string& out_body)
    {
        try {
            auto v = boost::json::parse(body);
            if (!v.is_object() || !v.as_object().if_contains("cmd"))
            {
                out_status = 400;
                out_body = R"({"ok":false,"error":"Missing cmd"})";
                return;
            }
            const std::string cmd = boost::json::value_to<std::string>(v.as_object().at("cmd"));
            const bool handled = hybridworld::inrealm::InRealmSlHostBridge::getInstance()->handleChatCommand(cmd, 0);
            boost::json::object resp;
            resp["ok"] = handled;
            resp["cmd"] = cmd;
            out_status = 200;
            out_body = boost::json::serialize(resp);
        } catch (...) {
            out_status = 400;
            out_body = R"({"ok":false,"error":"Invalid JSON"})";
        }
    }

    std::shared_ptr<PendingJob> dispatchToMainThread(JobKind kind, const std::string& req_body)
    {
        auto job = std::make_shared<PendingJob>();
        job->kind = kind;
        job->request_body = req_body;
        {
            std::lock_guard<std::mutex> lk(mJobMutex);
            mJobs.push(job);
        }
        std::unique_lock<std::mutex> lk(job->mtx);
        job->cv.wait_for(lk, std::chrono::seconds(8), [&]() { return job->done; });
        return job;
    }

    bool ensureStarted()
    {
        if (mRunning.load()) return true;
        if (mToken.empty()) mToken = loadOrCreateToken();
#ifdef _WIN32
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);

        SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (ls == INVALID_SOCKET) return false;
        int opt = 1;
        setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(19800);
        if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
        {
            addr.sin_port = 0; // fallback to ephemeral free port
            if (bind(ls, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
            {
                closesocket(ls);
                return false;
            }
        }
        int alen = sizeof(addr);
        if (getsockname(ls, reinterpret_cast<sockaddr*>(&addr), &alen) == 0)
        {
            mPort = ntohs(addr.sin_port);
        }
        if (listen(ls, 8) == SOCKET_ERROR)
        {
            closesocket(ls);
            return false;
        }
        mListenSocket = ls;
        mRunning.store(true);

        if (!mIdleRegistered)
        {
            mIdleRegistered = true;
            doOnIdleRepeating([]() -> bool {
                InRealmMarketplaceInventoryServer::instance().pumpMainThread();
                return false;
            });
        }

        mThread = std::thread([this]() { serverLoop(); });
        return true;
#else
        return false;
#endif
    }

    void serverLoop()
    {
#ifdef _WIN32
        while (mRunning.load())
        {
            SOCKET cs = accept(mListenSocket, nullptr, nullptr);
            if (cs == INVALID_SOCKET)
            {
                if (!mRunning.load()) break;
                continue;
            }
            handleClient(cs);
            closesocket(cs);
        }
#endif
    }

#ifdef _WIN32
    static void sendHttp(SOCKET cs, int code, const char* content_type, const std::string& body)
    {
        const char* reason = (code == 200) ? "OK" : ((code == 204) ? "No Content" : ((code == 401) ? "Unauthorized" : ((code == 404) ? "Not Found" : "Bad Request")));
        std::ostringstream hdr;
        hdr << "HTTP/1.1 " << code << " " << reason << "\r\n"
            << "Access-Control-Allow-Origin: *\r\n"
            << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
            << "Access-Control-Allow-Headers: Content-Type, Authorization\r\n"
            << "Content-Type: " << content_type << "\r\n"
            << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n";
        const std::string h = hdr.str();
        send(cs, h.data(), static_cast<int>(h.size()), 0);
        if (!body.empty())
        {
            size_t sent = 0;
            while (sent < body.size())
            {
                const int n = send(cs, body.data() + sent, static_cast<int>(body.size() - sent), 0);
                if (n <= 0) break;
                sent += static_cast<size_t>(n);
            }
        }
    }

    void handleClient(SOCKET cs)
    {
        DWORD timeout_ms = 5000;
        setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

        std::string req;
        char buf[4096];
        size_t header_end = std::string::npos;
        size_t content_length = 0;
        while (req.size() < 4 * 1024 * 1024)
        {
            const int n = recv(cs, buf, sizeof(buf), 0);
            if (n <= 0) break;
            req.append(buf, static_cast<size_t>(n));
            if (header_end == std::string::npos)
            {
                header_end = req.find("\r\n\r\n");
                if (header_end != std::string::npos)
                {
                    const std::string hdrs = req.substr(0, header_end);
                    std::istringstream ls(hdrs);
                    std::string line;
                    while (std::getline(ls, line))
                    {
                        std::string lower = line;
                        std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
                        if (lower.rfind("content-length:", 0) == 0)
                        {
                            content_length = static_cast<size_t>(std::strtoul(lower.c_str() + 15, nullptr, 10));
                        }
                    }
                }
            }
            if (header_end != std::string::npos && req.size() >= header_end + 4 + content_length)
            {
                break;
            }
        }
        if (header_end == std::string::npos) return;

        const std::string hdr_block = req.substr(0, header_end);
        const std::string body = req.substr(header_end + 4, content_length);

        std::istringstream first(hdr_block);
        std::string method, raw_path;
        first >> method >> raw_path;
        const size_t qpos = raw_path.find('?');
        const std::string path = (qpos == std::string::npos) ? raw_path : raw_path.substr(0, qpos);

        if (method == "OPTIONS")
        {
            sendHttp(cs, 204, "text/plain", "");
            return;
        }
        if (method == "GET" && (path == "/" || path == "/index.html"))
        {
            sendHttp(cs, 200, "text/html; charset=utf-8", readHtmlFile());
            return;
        }
        if (method == "GET" && path == "/panel")
        {
            sendHttp(cs, 200, "text/html; charset=utf-8", readPanelHtmlFile());
            return;
        }
        if (method == "GET" && path == "/plant-pack")
        {
            sendHttp(cs, 200, "text/html; charset=utf-8", readPlantPackHtmlFile());
            return;
        }
        if (method == "GET" && path == "/dollhouse")
        {
            sendHttp(cs, 200, "text/html; charset=utf-8", readDollhouseHtmlFile());
            return;
        }

        // Check ?token=... query param as fallback so <img src="/api/thumb/{uuid}?token=..."> works directly
        const std::string query = (qpos == std::string::npos) ? "" : raw_path.substr(qpos + 1);
        auto queryHasValidToken = [&]() -> bool {
            const std::string key = "token=" + mToken;
            return !mToken.empty() && query.find(key) != std::string::npos;
        };

        // Fast disk-cached thumbnail route (never blocks SL main thread on cache hit!)
        if (method == "GET" && path.rfind("/api/thumb/", 0) == 0)
        {
            if (!queryHasValidToken())
            {
                sendHttp(cs, 401, "application/json; charset=utf-8", R"({"error":"Unauthorized"})");
                return;
            }
            const std::string tid = path.substr(11);
            std::string cached_png;
            if (readThumbFromDisk(tid, cached_png))
            {
                sendHttp(cs, 200, "image/png", cached_png);
                return;
            }
            auto job = std::make_shared<PendingJob>();
            job->kind = JobKind::GetThumb;
            job->thumb_uuid = tid;
            {
                std::lock_guard<std::mutex> lk(mJobMutex);
                mJobs.push(job);
            }
            std::unique_lock<std::mutex> lk(job->mtx);
            job->cv.wait_for(lk, std::chrono::seconds(4), [&]() { return job->done; });
            if (job->done && job->response_status == 200 && !job->response_body.empty())
            {
                sendHttp(cs, 200, "image/png", job->response_body);
                return;
            }
            sendHttp(cs, job->done ? job->response_status : 404, "text/plain", "");
            return;
        }

        // Verify Bearer token for all other /api/* routes
        const std::string expected = "bearer " + mToken;
        bool auth_ok = false;
        std::istringstream ls(hdr_block);
        std::string line;
        while (std::getline(ls, line))
        {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string lower = line;
            std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
            if (lower.rfind("authorization:", 0) == 0)
            {
                std::string val = lower.substr(14);
                while (!val.empty() && val.front() == ' ') val.erase(val.begin());
                if (val == expected) auth_ok = true;
                break;
            }
        }
        if (!auth_ok)
        {
            sendHttp(cs, 401, "application/json; charset=utf-8", R"({"error":"Unauthorized"})");
            return;
        }

        if (method == "GET" && path == "/api/inventory")
        {
            auto job = dispatchToMainThread(JobKind::GetInventory, "");
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        if (method == "POST" && path == "/api/action")
        {
            auto job = dispatchToMainThread(JobKind::PostAction, body);
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        if (method == "GET" && path == "/api/state")
        {
            auto job = dispatchToMainThread(JobKind::GetPanelState, "");
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        if (method == "POST" && path == "/api/cmd")
        {
            auto job = dispatchToMainThread(JobKind::PostPanelCmd, body);
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        if (method == "GET" && path == "/api/plant-pack/state")
        {
            auto job = dispatchToMainThread(JobKind::GetPlantPackState, "");
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        if (method == "POST" && path == "/api/plant-pack/action")
        {
            auto job = dispatchToMainThread(JobKind::PostPlantPackAction, body);
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        if (method == "GET" && path == "/api/furniture")
        {
            auto job = dispatchToMainThread(JobKind::GetFurniture, "");
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        if (method == "GET" && path == "/api/dollhouse/scene")
        {
            std::string slice_arg;
            const size_t sp = query.find("slice=");
            if (sp != std::string::npos)
            {
                size_t ep = query.find('&', sp + 6);
                slice_arg = query.substr(sp + 6, ep == std::string::npos ? std::string::npos : ep - (sp + 6));
            }
            auto job = dispatchToMainThread(JobKind::GetDollhouseScene, slice_arg);
            if (!job->done)
            {
                sendHttp(cs, 504, "application/json; charset=utf-8", R"({"error":"Main thread timeout"})");
                return;
            }
            sendHttp(cs, job->response_status, "application/json; charset=utf-8", job->response_body);
            return;
        }
        sendHttp(cs, 404, "application/json; charset=utf-8", R"({"error":"Not found"})");
    }
#endif

    std::atomic<bool> mRunning{false};
    bool mIdleRegistered = false;
    int mPort = 19800;
    std::string mToken;
#ifdef _WIN32
    SOCKET mListenSocket = INVALID_SOCKET;
#endif
    std::thread mThread;
    std::mutex mJobMutex;
    std::queue<std::shared_ptr<PendingJob>> mJobs;
};
