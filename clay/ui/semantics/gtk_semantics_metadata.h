// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef CLAY_UI_SEMANTICS_GTK_SEMANTICS_METADATA_H_
#define CLAY_UI_SEMANTICS_GTK_SEMANTICS_METADATA_H_
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include "clay/ui/semantics/gtk_semantics_text.h"
namespace clay {
// Owned GTK-host additions. Frontend attributes retain existing Lynx meanings:
// status/value are spoken strings, not an invented checked/disabled protocol.
struct GtkSemanticsMetadata {
  enum class Role { kGroup, kText, kImage, kButton, kLink, kHeading,
                    kSwitch, kCheckbox, kProgressBar, kTextInput };
  Role role = Role::kGroup;
  bool disabled = false;
  bool selected = false;
  bool focusable = false, focused = false;
  std::u16string role_description;
  std::u16string status;
  std::u16string value;
  bool operator==(const GtkSemanticsMetadata& other) const {
    return role == other.role && disabled == other.disabled &&
           selected == other.selected && focusable == other.focusable &&
           focused == other.focused && role_description == other.role_description &&
           status == other.status && value == other.value;
  }
};
inline GtkSemanticsMetadata ParseGtkSemanticsTraits(std::string traits,
                                                   bool heading) {
  GtkSemanticsMetadata result;
  std::transform(traits.begin(), traits.end(), traits.begin(),
                 [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; });
  std::size_t start = 0;
  while (start <= traits.size()) {
    const auto end = traits.find(',', start);
    auto token = traits.substr(start, end == std::string::npos ? end : end - start);
    auto first = token.find_first_not_of(" \t\r\n");
    auto last = token.find_last_not_of(" \t\r\n");
    token = first == std::string::npos ? "" : token.substr(first, last - first + 1);
    using Role = GtkSemanticsMetadata::Role;
    if (token == "none") result.role = Role::kGroup;
    else if (token == "text") result.role = Role::kText;
    else if (token == "image") result.role = Role::kImage;
    else if (token == "button") result.role = Role::kButton;
    else if (token == "link") result.role = Role::kLink;
    else if (token == "header") result.role = Role::kHeading;
    else if (token == "disabled") result.disabled = true;
    else if (token == "selected") result.selected = true;
    if (end == std::string::npos) break;
    start = end + 1;
  }
  if (heading) result.role = GtkSemanticsMetadata::Role::kHeading;
  return result;
}
inline bool GtkSemanticsActionAllowed(uint64_t expected, uint64_t actual,
                                     int supported, int requested, bool disabled) {
  // A single current supported action, never an old node or combined bitmask.
  return expected != 0 && expected == actual && !disabled && requested > 0 &&
         (requested & (requested - 1)) == 0 && (supported & requested) == requested;
}
}  // namespace clay
#endif
