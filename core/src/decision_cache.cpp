#include "lucent/decision_cache.hpp"
#include "lucent/guard_engine.hpp"
#include "lucent/scheduler.hpp"
#include "lucent/sqlite_store.hpp"
#include "lucent/text_util.hpp"

#include <algorithm>
#include <cctype>

namespace lucent {

using text::to_lower_ascii;

void DecisionCache::load_from_store(const SqliteStore& db, size_t limit) {
    clear();
    auto rows = db.list_decision_cache(limit);
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) { // newest last, as if just made
        if (it->category != GuardEngine::kUncertainCategory) put(*it, nullptr);
    }
}

void DecisionCache::clear() {
    entries_.clear();
    insertion_order_.clear();
    ++revision_;
    has_uncertain_ = false;
    has_once_ = false;
    lookups_.store(0);
    hits_.store(0);
}


std::string DecisionCache::normalize_key(const std::string& context_cluster, const std::string& target) {
    return to_lower_ascii(context_cluster) + "::" + to_lower_ascii(target);
}

std::optional<GuardEntry> DecisionCache::lookup(const std::string& context_cluster, const std::string& target) const {
    ++lookups_;
    const std::string key = normalize_key(context_cluster, target);
    if (auto it = entries_.find(key); it != entries_.end()) {
        ++hits_;
        GuardEntry res = it->second;
        if (res.source.empty()) res.source = "cache";
        return res;
    }

    const std::string wild = normalize_key("*", target);
    if (auto it = entries_.find(wild); it != entries_.end()) {
        ++hits_;
        GuardEntry res = it->second;
        if (res.source.empty()) res.source = "cache";
        return res;
    }

    return std::nullopt;
}

void DecisionCache::put(const GuardEntry& entry, SqliteStore* db) {
    const std::string key = normalize_key(entry.context_cluster, entry.target);
    if (entries_.find(key) == entries_.end()) {
        insertion_order_.push_back(key);
    }
    entries_[key] = entry;
    ++revision_;
    const bool uncertain = entry.category == GuardEngine::kUncertainCategory;
    has_uncertain_ = has_uncertain_ || uncertain;
    has_once_ = has_once_ || !entry.once.empty();
    if (db && db->is_open() && !uncertain) {
        GuardEntry norm = entry;
        norm.context_cluster = to_lower_ascii(entry.context_cluster);
        norm.target = to_lower_ascii(entry.target);
        db->upsert_decision_cache(norm);
    }
}

std::string DecisionCache::page_of(const std::string& target) {
    return target.find("://") == std::string::npos ? target : target.substr(0, target.find(' '));
}

void DecisionCache::pin_allow(const std::string& context_cluster, const std::string& target, const std::string& source, float confidence, SqliteStore* db, const std::string& once) {
    if (target.empty()) return;
    GuardEntry pin{context_cluster.empty() ? "general" : context_cluster, target, GuardVerdict::Allow, confidence, source, "on_task_override", true, once};
    put(pin, db);
    if (const std::string page = page_of(target); page != target) {
        pin.target = page;
        put(pin, db);
    }
}

void DecisionCache::expire_once(const ActiveSession& session, const std::string& day_bucket, SqliteStore* db) {
    if (!has_once_) return;
    const std::string block = GuardEngine::once_scope(session, day_bucket), day = GuardEngine::once_scope(ActiveSession{}, day_bucket);
    has_once_ = false;
    std::vector<GuardEntry> over;
    for (const auto& [key, e] : entries_) {
        if (e.once.empty()) continue;
        if (e.once == block || e.once == day) has_once_ = true;
        else over.push_back(e);
    }
    for (const auto& e : over) remove(e.context_cluster, e.target, db);
}

void DecisionCache::forget_uncertain() {
    if (!has_uncertain_) return;
    const auto unclear = [&](const std::string& key) { return entries_.at(key).category == GuardEngine::kUncertainCategory; };
    std::erase_if(insertion_order_, unclear);
    std::erase_if(entries_, [](const auto& kv) { return kv.second.category == GuardEngine::kUncertainCategory; });
    has_uncertain_ = false;
    ++revision_;
}

void DecisionCache::forget_context(const std::string& context_cluster, SqliteStore* db) {
    const std::string ctx = to_lower_ascii(context_cluster);
    const auto stale = [&](const GuardEntry& e) { return !e.pinned && to_lower_ascii(e.context_cluster) == ctx; };
    std::erase_if(insertion_order_, [&](const std::string& key) { return stale(entries_.at(key)); });
    std::erase_if(entries_, [&](const auto& kv) { return stale(kv.second); });
    ++revision_;
    if (db && db->is_open()) db->delete_decisions_for(ctx);
}

void DecisionCache::remove(const std::string& context_cluster, const std::string& target, SqliteStore* db) {
    const std::string key = normalize_key(context_cluster, target);
    entries_.erase(key);
    ++revision_;
    insertion_order_.erase(std::remove(insertion_order_.begin(), insertion_order_.end(), key), insertion_order_.end());
    if (db && db->is_open()) {
        db->delete_decision_cache_entry(to_lower_ascii(context_cluster), to_lower_ascii(target));
    }
}

std::vector<GuardEntry> DecisionCache::list_entries(size_t max_count) const {
    std::vector<GuardEntry> out;
    out.reserve(std::min(max_count, insertion_order_.size()));
    for (auto it = insertion_order_.rbegin(); it != insertion_order_.rend() && out.size() < max_count; ++it) {
        if (auto found = entries_.find(*it); found != entries_.end()) {
            out.push_back(found->second);
        }
    }
    return out;
}

int DecisionCache::hit_rate_percent() const noexcept {
    const uint64_t l = lookups_.load();
    if (l == 0) return 0;
    return static_cast<int>((hits_.load() * 100) / l);
}

} // namespace lucent
