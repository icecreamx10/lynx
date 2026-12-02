// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_TEXT_OFFSETS_H_
#define PLATFORM_LINUX_GTK_GTK_TEXT_OFFSETS_H_
#include <algorithm>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>
namespace lynx::gtk {
// AT-SPI/GTK character offsets count Unicode scalars; Clay editing offsets
// count UTF-16 code units. Combining marks remain separate character offsets.
// Unpaired UTF-16 surrogates consume one replacement-character position. Text
// serialization must use the same replacement policy. Never split valid pairs.
class ScalarTextOffsets {
 public:
  explicit ScalarTextOffsets(std::u16string_view text) {
    boundaries_.push_back(0);
    for (std::size_t i = 0; i < text.size();) {
      const auto first = text[i++];
      if (first >= 0xd800 && first <= 0xdbff && i < text.size() &&
          text[i] >= 0xdc00 && text[i] <= 0xdfff)
        ++i;
      boundaries_.push_back(i);
    }
  }
  std::size_t characters() const { return boundaries_.size() - 1; }
  std::optional<std::size_t> ToUtf16(std::size_t character) const {
    if (character >= boundaries_.size()) return std::nullopt;
    return boundaries_[character];
  }
  std::optional<std::size_t> FromUtf16(std::size_t offset) const {
    auto found =
        std::lower_bound(boundaries_.begin(), boundaries_.end(), offset);
    if (found == boundaries_.end() || *found != offset) return std::nullopt;
    return static_cast<std::size_t>(found - boundaries_.begin());
  }

 private:
  std::vector<std::size_t> boundaries_;
};
}  // namespace lynx::gtk
#endif  // PLATFORM_LINUX_GTK_GTK_TEXT_OFFSETS_H_
