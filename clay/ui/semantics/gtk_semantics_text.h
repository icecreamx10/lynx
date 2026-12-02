// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef CLAY_UI_SEMANTICS_GTK_SEMANTICS_TEXT_H_
#define CLAY_UI_SEMANTICS_GTK_SEMANTICS_TEXT_H_
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
namespace clay {
struct GtkSemanticsTextEdit {
  int start = 0, end = 0;  // UTF16 positions in the preceding operation's result.
  std::u16string text;
  bool selection = false;  // Set anchor/start and caret/end; text stays unchanged.
};
// Owned UI-runner snapshot. UTF-16 indices and widget-local rectangles come
// from the actual painted paragraph. No renderer, paragraph or view is
// retained.
struct GtkSemanticsText {
  struct Box {
    std::size_t start = 0, end = 0;
    float x = 0, y = 0, width = 0, height = 0;
    bool operator==(const Box& other) const {
      return start == other.start && end == other.end && x == other.x &&
             y == other.y && width == other.width && height == other.height;
    }
  };
  struct Range {
    std::size_t start = 0, end = 0;
    bool operator==(const Range& other) const {
      return start == other.start && end == other.end;
    }
  };
  // Provenance from one actual non-composing replacement. Positions only:
  // password text must never enter this owned notification metadata.
  struct Change {
    uint64_t before_revision = 0, after_revision = 0;
    std::size_t start = 0, old_end = 0, new_end = 0;
    bool operator==(const Change& other) const {
      return before_revision == other.before_revision &&
             after_revision == other.after_revision && start == other.start &&
             old_end == other.old_end && new_end == other.new_end;
    }
  };
  std::optional<Change> change;
  bool valid = false;
  bool input = false, password = false, read_only = true, multiline = false;
  uint64_t revision = 0;
  std::u16string content;
  std::vector<Box> glyphs;
  // Current collapsed end/newline caret, captured from RenderEditable paint
  // in local space. This does not synthesize geometry for inactive positions.
  std::optional<Box> caret;
  std::vector<Range> lines, words;
  int selection_base = -1, selection_extent = -1;
  bool operator==(const GtkSemanticsText& other) const {
    return change == other.change && valid == other.valid && input == other.input && password == other.password &&
           read_only == other.read_only && multiline == other.multiline && revision == other.revision && content == other.content &&
           glyphs == other.glyphs && caret == other.caret && lines == other.lines &&
           words == other.words && selection_base == other.selection_base &&
           selection_extent == other.selection_extent;
  }
};
}  // namespace clay
#endif
