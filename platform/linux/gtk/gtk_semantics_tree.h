// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_SEMANTICS_TREE_H_
#define PLATFORM_LINUX_GTK_GTK_SEMANTICS_TREE_H_

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace lynx::gtk {

// GTK-thread-owned cache for incremental semantic batches. Node is the owned
// engine update type: id and children_in_hittest_order define its topology.
// No GTK objects or engine callbacks are retained here. An explicit Reset is
// required on page reset; an empty incremental batch does not remove a tree.
template <typename Node>
class SemanticsTree {
 public:
  SemanticsTree() = default;
  SemanticsTree(const SemanticsTree&) = delete;
  SemanticsTree& operator=(const SemanticsTree&) = delete;
  ~SemanticsTree() { CheckOwner(); }

  struct Handle {
    int id;
    uint64_t generation;
    uint64_t identity;
  };
  struct Entry {
    Node data;
    std::optional<int> parent;
    uint64_t identity;
  };
  using Updates = std::unordered_map<int, Node>;

  bool Apply(const Updates& updates) {
    CheckOwner();
    if (updates.empty()) return true;
    for (const auto& [id, node] : updates)
      if (node.id != id) return false;

    // Validate against the complete prospective graph before mutating entries.
    // Iteration avoids consuming C++ stack proportional to UI nesting depth.
    struct Visit { int id; std::optional<int> parent; };
    std::vector<Visit> pending{{0, std::nullopt}}, order;
    std::unordered_set<int> reachable;
    while (!pending.empty()) {
      auto visit = pending.back();
      pending.pop_back();
      if (!reachable.insert(visit.id).second) return false;
      const Node* node = nullptr;
      auto update = updates.find(visit.id);
      if (update != updates.end()) {
        node = &update->second;
      } else {
        auto old = entries_.find(visit.id);
        if (old == entries_.end()) return false;
        node = &old->second->data;
      }
      order.push_back(visit);
      for (auto child = node->children_in_hittest_order.rbegin();
           child != node->children_in_hittest_order.rend(); ++child)
        pending.push_back({*child, visit.id});
    }
    for (const auto& visit : order) {
      auto old = entries_.find(visit.id);
      auto update = updates.find(visit.id);
      if (old == entries_.end()) {
        entries_.emplace(visit.id, std::make_unique<Entry>(
            Entry{update->second, visit.parent, ++next_identity_}));
      } else {
        if (update != updates.end()) old->second->data = update->second;
        old->second->parent = visit.parent;
      }
    }
    // Removed descendants are not retained merely because their IDs appeared
    // in an older batch. Reparented entries above keep their object identity.
    for (auto it = entries_.begin(); it != entries_.end();) {
      if (!reachable.count(it->first)) it = entries_.erase(it);
      else ++it;
    }
    return true;
  }

  const Entry* Find(int id) const {
    CheckOwner();
    auto it = entries_.find(id);
    return it == entries_.end() ? nullptr : it->second.get();
  }
  const Entry* Find(Handle handle) const {
    const auto* entry = Find(handle.id);
    return handle.generation == generation_ && entry &&
                   handle.identity == entry->identity ? entry : nullptr;
  }
  std::optional<Handle> GetHandle(int id) const {
    const auto* entry = Find(id);
    if (!entry) return std::nullopt;
    return Handle{id, generation_, entry->identity};
  }
  void Reset() {
    CheckOwner();
    entries_.clear();
    ++generation_;
  }
  std::size_t size() const { CheckOwner(); return entries_.size(); }

 private:
  void CheckOwner() const { assert(owner_ == std::this_thread::get_id()); }
  const std::thread::id owner_ = std::this_thread::get_id();
  std::unordered_map<int, std::unique_ptr<Entry>> entries_;
  uint64_t generation_ = 0;
  uint64_t next_identity_ = 0;
};
}  // namespace lynx::gtk
#endif  // PLATFORM_LINUX_GTK_GTK_SEMANTICS_TREE_H_
