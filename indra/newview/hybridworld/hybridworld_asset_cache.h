#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <istream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace hybridworld
{

// Persistent cache for HybridWorld/UVW-owned immutable content only.
// The digest callback MUST compute SHA-256 over the exact file bytes.
class HybridWorldAssetCache
{
    struct SharedState;
public:
    using Sha256File = std::function<bool(const std::filesystem::path&, std::string&)>;

    struct Usage
    {
        uint64_t bytes = 0;
        uint64_t entries = 0;
        uint64_t budget_bytes = 0;
    };

    class Lease
    {
    public:
        Lease() = default;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        ~Lease();

        explicit operator bool() const { return !mPath.empty(); }
        const std::filesystem::path& path() const { return mPath; }
        void reset();

    private:
        friend class HybridWorldAssetCache;
        Lease(std::shared_ptr<SharedState> state, std::string hash, std::filesystem::path path);
        std::shared_ptr<SharedState> mState;
        std::string mHash;
        std::filesystem::path mPath;
    };

    // The digest function is injected so storage policy is independent from
    // crypto providers. Production wiring must supply a vetted SHA-256 provider.
    HybridWorldAssetCache(std::filesystem::path root, uint64_t budget_bytes, Sha256File sha256_file);
    ~HybridWorldAssetCache();

    HybridWorldAssetCache(const HybridWorldAssetCache&) = delete;
    HybridWorldAssetCache& operator=(const HybridWorldAssetCache&) = delete;

    bool initialize(std::string& out_error);
    bool acquire(const std::string& sha256, Lease& out_lease, std::string& out_error);
    bool store(const std::string& sha256, std::istream& input, uint64_t expected_size,
               uint64_t max_size, Lease& out_lease, std::string& out_error);
    void setBudget(uint64_t budget_bytes);
    Usage getUsage() const;
    bool clearUnused(std::string& out_error);

    static bool isValidSha256(const std::string& value);

private:
    struct VerifiedFile
    {
        uint64_t size = 0;
        std::filesystem::file_time_type write_time{};
    };

    struct Entry
    {
        std::filesystem::path path;
        uint64_t size = 0;
        std::filesystem::file_time_type last_access{};
    };

    struct SharedState
    {
        std::mutex mutex;
        std::unordered_map<std::string, uint64_t> active;
    };

    std::filesystem::path pathForHash(const std::string& hash) const;
    bool verifyFile(const std::filesystem::path& path, const std::string& expected_hash,
                    uint64_t expected_size, std::string& out_error) const;
    bool scan(Usage& usage, std::unordered_map<std::string, Entry>& entries,
              std::string& out_error) const;
    bool enforceBudget(std::string& out_error);
    bool touch(const std::filesystem::path& path, std::string& out_error) const;
    void release(const std::string& hash);

    std::filesystem::path mRoot;
    std::filesystem::path mObjectRoot;
    uint64_t mBudgetBytes;
    Sha256File mSha256File;
    std::shared_ptr<SharedState> mLeaseState;
    std::unordered_map<std::string, VerifiedFile> mVerified;
    mutable std::mutex mMutex;
};

} // namespace hybridworld
