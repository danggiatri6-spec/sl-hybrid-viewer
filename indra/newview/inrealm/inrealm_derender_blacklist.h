#pragma once

#include "lldir.h"
#include "lluuid.h"

#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class InRealmDerenderBlacklist
{
public:
    static InRealmDerenderBlacklist& instance()
    {
        static InRealmDerenderBlacklist inst;
        return inst;
    }

    bool isBlacklisted(const LLUUID& id)
    {
        if (id.isNull()) return false;
        std::lock_guard<std::mutex> lk(mMutex);
        ensureLoadedLocked();
        return mEntries.find(id.asString()) != mEntries.end();
    }

    void add(const LLUUID& id, const std::string& name)
    {
        if (id.isNull()) return;
        std::lock_guard<std::mutex> lk(mMutex);
        ensureLoadedLocked();
        std::string clean = name;
        for (char& c : clean)
        {
            if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        }
        if (clean.empty()) clean = id.asString().substr(0, 8);
        mEntries[id.asString()] = clean;
        saveLocked();
    }

    void remove(const std::string& uuid_str)
    {
        std::lock_guard<std::mutex> lk(mMutex);
        ensureLoadedLocked();
        if (mEntries.erase(uuid_str) > 0)
        {
            saveLocked();
        }
    }

    void clearAll()
    {
        std::lock_guard<std::mutex> lk(mMutex);
        ensureLoadedLocked();
        if (!mEntries.empty())
        {
            mEntries.clear();
            saveLocked();
        }
    }

    std::vector<std::pair<std::string, std::string>> snapshot()
    {
        std::lock_guard<std::mutex> lk(mMutex);
        ensureLoadedLocked();
        std::vector<std::pair<std::string, std::string>> out;
        out.reserve(mEntries.size());
        for (const auto& kv : mEntries)
        {
            out.emplace_back(kv.first, kv.second);
        }
        return out;
    }

private:
    std::string filePathLocked() const
    {
        if (!gDirUtilp) return std::string();
        return gDirUtilp->getExpandedFilename(LL_PATH_USER_SETTINGS, "inrealm_derender_blacklist.txt");
    }

    void ensureLoadedLocked()
    {
        if (mLoaded) return;
        const std::string path = filePathLocked();
        if (path.empty()) return;
        mLoaded = true;
        std::ifstream in(path);
        if (!in.is_open()) return;
        std::string line;
        while (std::getline(in, line))
        {
            if (line.empty()) continue;
            const size_t tab = line.find('\t');
            const std::string id = (tab == std::string::npos) ? line : line.substr(0, tab);
            const std::string name = (tab == std::string::npos) ? id.substr(0, 8) : line.substr(tab + 1);
            if (id.size() == 36)
            {
                mEntries[id] = name;
            }
        }
    }

    void saveLocked() const
    {
        const std::string path = filePathLocked();
        if (path.empty()) return;
        std::ofstream out(path, std::ios::trunc);
        if (!out.is_open()) return;
        for (const auto& kv : mEntries)
        {
            out << kv.first << '\t' << kv.second << '\n';
        }
    }

    std::mutex mMutex;
    bool mLoaded = false;
    std::unordered_map<std::string, std::string> mEntries;
};
