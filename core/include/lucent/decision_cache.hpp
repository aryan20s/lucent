#pragma once

#include "lucent/types.hpp"

#include <atomic>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace lucent {

class SqliteStore;

class DecisionCache {
public:
    DecisionCache() = default;

    // Loads persisted decisions from SQLite (zero hardcoded fake entries!)
    void load_from_store(const SqliteStore& db, size_t limit = 512);
    void clear();

    // Tier 1 exact context cache -> wildcard cache lookup
    std::optional<GuardEntry> lookup(const std::string& context_cluster, const std::string& target) const;

    // Stores a decision in memory (and optionally persists to SQLite)
    void put(const GuardEntry& entry, SqliteStore* db = nullptr);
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
    mutable std::atomic<uint64_t> lookups_{0};
    mutable std::atomic<uint64_t> hits_{0};
};

} // namespace lucent
