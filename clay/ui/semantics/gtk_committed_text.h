// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef CLAY_UI_SEMANTICS_GTK_COMMITTED_TEXT_H_
#define CLAY_UI_SEMANTICS_GTK_COMMITTED_TEXT_H_
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
namespace clay {
// GTK text interfaces expose committed buffer indices. Clay keeps preedit in
// TextEditingValue and in its painted paragraph. Translate indices, not layout.
class GtkCommittedText {
 public:
  static std::optional<GtkCommittedText> Create(std::u16string_view text,
                                               int first, int last) {
    if (first < 0 || last < first || static_cast<size_t>(last) > text.size())
      return std::nullopt;
    auto boundary = [&](size_t i) {
      return i == 0 || i == text.size() ||
             !(text[i - 1] >= 0xd800 && text[i - 1] <= 0xdbff &&
               text[i] >= 0xdc00 && text[i] <= 0xdfff);
    };
    if (!boundary(first) || !boundary(last)) return std::nullopt;
    return GtkCommittedText(text.size(), first, last);
  }
  size_t Map(size_t index) const {
    index = std::min(index, size_);
    return index <= first_ ? index : first_ + (index > last_ ? index - last_ : 0);
  }
  int Selection(int index) const {
    return index < 0 || static_cast<size_t>(index) > size_
               ? -1 : static_cast<int>(Map(index));
  }
  std::u16string Content(std::u16string visible) const {
    visible.erase(first_, last_ - first_);
    return visible;
  }
 private:
  GtkCommittedText(size_t size, size_t first, size_t last)
      : size_(size), first_(first), last_(last) {}
  size_t size_, first_, last_;
};
}  // namespace clay
#endif
