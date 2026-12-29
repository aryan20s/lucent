#pragma once

#include "lucent/types.hpp"

#include <atomic>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace lucent {

class SqliteStore;
struct ActiveSession;

class DecisionCache {
public:
    DecisionCache() = default;

    // Loads persisted decisions from SQLite (zero hardcoded fake entries!)
    // approved appeals first, then the newest verdicts.
    void load_from_store(const SqliteStore& db, size_t limit = 4000);
    void clear();

    // Tier 1 exact context cache -> wildcard cache lookup
    std::optional<GuardEntry> lookup(const std::string& context_cluster, const std::string& target) const;

    // Stores a decision in memory (and optionally persists to SQLite). An unclear one is never persisted.
    void put(const GuardEntry& entry, SqliteStore* db = nullptr);
    // Allows `target` for good, or for `once` (GuardEngine::once_scope). A page is allowed by its address,
    // whatever its title says later.
    void pin_allow(const std::string& context_cluster, const std::string& target, const std::string& source, float confidence, SqliteStore* db, const std::string& once = "");
    // Drops what was allowed once, in a block that is over or on a day that is.
    void expire_once(const ActiveSession& session, const std::string& day_bucket, SqliteStore* db);
    // Unclear verdicts last as long as the block they were made in.
    void forget_uncertain();
    // The task's description changed, so it is judged again. What an appeal allowed stays.
    void forget_context(const std::string& context_cluster, SqliteStore* db = nullptr);
    // Of "https://a.example/b Title", the address; anything else is returned whole.
    static std::string page_of(const std::string& target);
    uint64_t revision() const noexcept { return revision_; } // changes with the entries
    void remove(const std::string& context_cluster, const std::string& target, SqliteStore* db = nullptr);

    std::vector<GuardEntry> list_entries(size_t max_count = 64) const;

    size_t size() const noexcept { return entries_.size(); }
    uint64_t lookups() const noexcept { return lookups_.load(); }
    uint64_t hits() const noexcept { return hits_.load(); }
    int hit_rate_percent() const noexcept;

    static std::string normalize_key(const std::string& context_cluster, const std::string& target);

private:
    std::unordered_map<std::string, GuardEntry> entries_;
    std::vector<std::string> insertion_order_;
    uint64_t revision_ = 0;
    bool has_uncertain_ = false;
    bool has_once_ = false;
    mutable std::atomic<uint64_t> lookups_{0};
    mutable std::atomic<uint64_t> hits_{0};
};

} // namespace lucent
