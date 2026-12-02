// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_SEMANTICS_TEXT_ACCESSIBLE_H_
#define PLATFORM_LINUX_GTK_GTK_SEMANTICS_TEXT_ACCESSIBLE_H_
#include <gtk/gtk.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "clay/ui/semantics/gtk_semantics_text.h"
#include "platform/linux/gtk/gtk_text_offsets.h"
namespace lynx::gtk {
class SemanticTextData {
 public:
  clay::GtkSemanticsText snapshot;
  std::string utf8;
  bool active = true;
  using SelectionComplete = std::function<void(bool, uint64_t)>;
  std::function<bool(uint64_t, int, int, SelectionComplete)> select;
  // An editor may already hold an owned text transaction with different bounds.
  std::function<std::optional<bool>(gsize, gsize)> stage_selection;
  struct PendingSelection {
    uint64_t revision;
    int base, extent;
  };
  std::optional<PendingSelection> pending_selection;
  guint selection_idle = 0;
  bool selection_in_flight = false;
  uint64_t sent_revision = 0, selection_serial = 0;
  std::u16string sent_content;
  std::optional<std::pair<bool, uint64_t>> selection_ack;
  ~SemanticTextData() { CancelSelection(); }
  void CancelSelection() {
    pending_selection.reset();
    if (selection_idle) {
      g_source_remove(selection_idle);
      selection_idle = 0;
    }
  }
  static SemanticTextData* Get(gpointer object) {
    return static_cast<SemanticTextData*>(
        g_object_get_data(G_OBJECT(object), "lynx-semantic-text"));
  }
  static void Deactivate(GtkWidget* widget) {
    if (auto* data = Get(widget)) {
      data->CancelSelection();
      data->selection_in_flight = false;
      data->selection_ack.reset();
      data->sent_content.clear();
      ++data->selection_serial;
      data->active = false;
      data->select = {};
      data->stage_selection = {};
    }
  }
  static std::string Serialize(std::u16string text) {
    for (std::size_t i = 0; i < text.size(); ++i) {
      if (text[i] == 0)
        text[i] = 0xfffd;  // D-Bus strings cannot contain NUL.
      else if (text[i] >= 0xd800 && text[i] <= 0xdbff) {
        if (i + 1 < text.size() && text[i + 1] >= 0xdc00 &&
            text[i + 1] <= 0xdfff)
          ++i;
        else
          text[i] = 0xfffd;
      } else if (text[i] >= 0xdc00 && text[i] <= 0xdfff)
        text[i] = 0xfffd;
    }
    char* raw = g_utf16_to_utf8(reinterpret_cast<const gunichar2*>(text.data()),
                                text.size(), nullptr, nullptr, nullptr);
    std::string result = raw ? raw : "";
    g_free(raw);
    return result;
  }
  static void Update(GtkWidget* widget, const clay::GtkSemanticsText& source) {
    auto* data = Get(widget);
    if (!data) {
      data = new SemanticTextData;
      g_object_set_data_full(
          G_OBJECT(widget), "lynx-semantic-text", data,
          +[](gpointer p) { delete static_cast<SemanticTextData*>(p); });
    }
    // A request in flight may account for this revision change. Hold its
    // follow-up until the UI acknowledgement and authoritative snapshot agree.
    if (!data->selection_in_flight && data->pending_selection &&
        data->pending_selection->revision != source.revision)
      data->CancelSelection();
    const bool changed = data->snapshot.content != source.content;
    const auto old_length =
        ScalarTextOffsets(data->snapshot.content).characters();
    std::size_t change_start = 0, removed_end = old_length;
    std::size_t inserted_end = ScalarTextOffsets(source.content).characters();
    if (changed && source.change) {
      const auto& change = *source.change;
      const auto& old = data->snapshot.content;
      const auto& next = source.content;
      const ScalarTextOffsets old_offsets(old), new_offsets(next);
      auto a = old_offsets.FromUtf16(change.start);
      auto b = old_offsets.FromUtf16(change.old_end);
      auto c = new_offsets.FromUtf16(change.new_end);
      auto next_start = new_offsets.FromUtf16(change.start);
      if (change.before_revision == data->snapshot.revision &&
          change.after_revision == source.revision &&
          change.start <= change.old_end && change.old_end <= old.size() &&
          change.start <= change.new_end && change.new_end <= next.size() &&
          a && b && c && next_start && *a == *next_start &&
          old.compare(0, change.start, next, 0, change.start) == 0 &&
          old.compare(change.old_end, std::u16string::npos, next,
                      change.new_end, std::u16string::npos) == 0) {
        change_start = *a; removed_end = *b; inserted_end = *c;
      }
    }
    if (changed && removed_end > change_start)
      gtk_accessible_text_update_contents(
          GTK_ACCESSIBLE_TEXT(widget),
          GTK_ACCESSIBLE_TEXT_CONTENT_CHANGE_REMOVE, change_start, removed_end);
    const auto old_caret = data->snapshot.selection_extent;
    const auto old_base = data->snapshot.selection_base;
    data->snapshot = source;
    data->utf8 = Serialize(source.content);
    data->active = true;
    if (old_caret != source.selection_extent)
      gtk_accessible_text_update_caret_position(GTK_ACCESSIBLE_TEXT(widget));
    if (old_caret != source.selection_extent || old_base != source.selection_base)
      gtk_accessible_text_update_selection_bound(GTK_ACCESSIBLE_TEXT(widget));
    if (changed && inserted_end > change_start)
      gtk_accessible_text_update_contents(
          GTK_ACCESSIBLE_TEXT(widget),
          GTK_ACCESSIBLE_TEXT_CONTENT_CHANGE_INSERT, change_start, inserted_end);
    ResumeSelection(GTK_ACCESSIBLE_TEXT(widget));
  }
  static GBytes* Contents(GtkAccessibleText* object, unsigned start,
                          unsigned end) {
    auto* data = Get(object);
    if (!data || !data->active) return g_bytes_new(nullptr, 0);
    const auto length = ScalarTextOffsets(data->snapshot.content).characters();
    start = std::min<std::size_t>(start, length);
    end = std::max<unsigned>(start, std::min<std::size_t>(end, length));
    const char* begin = g_utf8_offset_to_pointer(data->utf8.c_str(), start);
    const char* finish = g_utf8_offset_to_pointer(data->utf8.c_str(), end);
    return g_bytes_new(begin, finish - begin);
  }
  static GBytes* At(GtkAccessibleText* object, unsigned offset,
                    GtkAccessibleTextGranularity granularity, unsigned* start,
                    unsigned* end) {
    auto* data = Get(object);
    if (!data || !data->active) {
      *start = *end = 0;
      return g_bytes_new(nullptr, 0);
    }
    ScalarTextOffsets offsets(data->snapshot.content);
    const auto length = offsets.characters();
    offset = std::min<std::size_t>(offset, length);
    *start = offset;
    *end = std::min<std::size_t>(offset + 1, length);
    const auto utf16 = *offsets.ToUtf16(offset);
    if (granularity == GTK_ACCESSIBLE_TEXT_GRANULARITY_WORD ||
        granularity == GTK_ACCESSIBLE_TEXT_GRANULARITY_LINE) {
      const auto& ranges = granularity == GTK_ACCESSIBLE_TEXT_GRANULARITY_WORD
                               ? data->snapshot.words
                               : data->snapshot.lines;
      for (const auto& range : ranges)
        if (utf16 >= range.start && utf16 < range.end) {
          auto a = offsets.FromUtf16(range.start),
               b = offsets.FromUtf16(range.end);
          if (a && b) {
            *start = *a;
            *end = *b;
            break;
          }
        }
    } else if (granularity == GTK_ACCESSIBLE_TEXT_GRANULARITY_SENTENCE) {
      // Segmentation only: no PangoLayout or synthetic text geometry.
      std::vector<PangoLogAttr> attrs(length + 1);
      pango_get_log_attrs(data->utf8.c_str(), data->utf8.size(), -1,
                          pango_language_get_default(), attrs.data(),
                          attrs.size());
      while (*start > 0 && !attrs[*start].is_sentence_start) --*start;
      while (*end < length && !attrs[*end].is_sentence_end) ++*end;
    } else if (granularity == GTK_ACCESSIBLE_TEXT_GRANULARITY_PARAGRAPH) {
      while (*start > 0 && g_utf8_get_char(g_utf8_offset_to_pointer(
                               data->utf8.c_str(), *start - 1)) != '\n')
        --*start;
      while (*end < length && g_utf8_get_char(g_utf8_offset_to_pointer(
                                  data->utf8.c_str(), *end - 1)) != '\n')
        ++*end;
    }
    return Contents(object, *start, *end);
  }
  static unsigned Caret(GtkAccessibleText* object) {
    auto* data = Get(object);
    if (!data || !data->active || data->snapshot.selection_extent < 0) return 0;
    return ScalarTextOffsets(data->snapshot.content)
        .FromUtf16(data->snapshot.selection_extent)
        .value_or(0);
  }
  static gboolean Selection(GtkAccessibleText* object, gsize* n,
                            GtkAccessibleTextRange** ranges) {
    *n = 0;
    if (ranges) *ranges = nullptr;
    auto* data = Get(object);
    if (!data || !data->active || data->snapshot.selection_base < 0 ||
        data->snapshot.selection_extent < 0)
      return false;
    ScalarTextOffsets offsets(data->snapshot.content);
    auto a = offsets.FromUtf16(data->snapshot.selection_base),
         b = offsets.FromUtf16(data->snapshot.selection_extent);
    if (!a || !b || a == b) return false;
    *n = 1;
    if (ranges) {
      *ranges = g_new(GtkAccessibleTextRange, 1);
      (*ranges)[0] = {std::min(*a, *b), std::max(*a, *b) - std::min(*a, *b)};
    }
    return true;
  }
  static gboolean Extents(GtkAccessibleText* object, unsigned start,
                          unsigned end, graphene_rect_t* rect) {
    auto* data = Get(object);
    if (!data || !data->active || start > end) return false;
    ScalarTextOffsets offsets(data->snapshot.content);
    if (end == start && start <= offsets.characters() && data->snapshot.caret &&
        offsets.ToUtf16(start) == data->snapshot.caret->start) {
      const auto& caret = *data->snapshot.caret;
      if (caret.start > data->snapshot.content.size() ||
          caret.end != caret.start || !std::isfinite(caret.x) ||
          !std::isfinite(caret.y) || !std::isfinite(caret.width) ||
          !std::isfinite(caret.height) || caret.width <= 0 || caret.height <= 0)
        return false;
      graphene_rect_init(rect, caret.x, caret.y, caret.width, caret.height);
      return true;
    }
    if (start >= offsets.characters() || end > offsets.characters() ||
        end <= start)
      return false;
    auto a = offsets.ToUtf16(start), b = offsets.ToUtf16(end);
    bool first = true;
    float left = 0, top = 0, right = 0, bottom = 0;
    for (const auto& box : data->snapshot.glyphs)
      if (box.start < *b && box.end > *a && std::isfinite(box.x) &&
          std::isfinite(box.y) && std::isfinite(box.width) &&
          std::isfinite(box.height)) {
        if (first) {
          left = box.x;
          top = box.y;
          right = box.x + box.width;
          bottom = box.y + box.height;
          first = false;
        } else {
          left = std::min(left, box.x);
          top = std::min(top, box.y);
          right = std::max(right, box.x + box.width);
          bottom = std::max(bottom, box.y + box.height);
        }
      }
    if (first) return false;
    graphene_rect_init(rect, left, top, right - left, bottom - top);
    return true;
  }
  static gboolean Offset(GtkAccessibleText* object,
                         const graphene_point_t* point, unsigned* value) {
    auto* data = Get(object);
    if (!data || !data->active) return false;
    const auto caret_position = data->snapshot.caret
        ? ScalarTextOffsets(data->snapshot.content).FromUtf16(data->snapshot.caret->start)
        : std::nullopt;
    graphene_rect_t caret;
    if (caret_position && Extents(object, *caret_position, *caret_position, &caret) &&
        point->x >= caret.origin.x && point->x < caret.origin.x + caret.size.width &&
        point->y >= caret.origin.y && point->y < caret.origin.y + caret.size.height) {
      *value = *caret_position;
      return true;
    }
    std::optional<std::size_t> found;
    for (const auto& box : data->snapshot.glyphs)
      if (point->x >= box.x && point->x < box.x + box.width &&
          point->y >= box.y && point->y < box.y + box.height) {
        if (found && *found != box.start)
          return false;  // Ambiguous cluster: do not invent a caret.
        found = box.start;
      }
    if (!found) return false;
    auto scalar = ScalarTextOffsets(data->snapshot.content).FromUtf16(*found);
    if (!scalar) return false;
    *value = *scalar;
    return true;
  }
  static void ResumeSelection(GtkAccessibleText* object) {
    auto* data = Get(object);
    if (!data || !data->active || !data->selection_in_flight ||
        !data->selection_ack) return;
    const auto [accepted, revision] = *data->selection_ack;
    if (data->snapshot.revision < revision) return;
    if (data->pending_selection) {
      auto& pending = *data->pending_selection;
      const bool fresh = pending.revision == data->snapshot.revision;
      const bool own_change = accepted && pending.revision == data->sent_revision &&
          data->snapshot.revision == revision && data->snapshot.content == data->sent_content;
      if (own_change) pending.revision = revision;
      else if (!fresh) data->CancelSelection();
    }
    data->selection_in_flight = false;
    data->selection_ack.reset();
    data->sent_content.clear();
    ScheduleSelection(object);
  }
  static void ScheduleSelection(GtkAccessibleText* object) {
    auto* data = Get(object);
    if (!data || !data->active || data->selection_in_flight ||
        !data->pending_selection || data->selection_idle) return;
    auto* weak = new GWeakRef;
    g_weak_ref_init(weak, G_OBJECT(object));
    // Preserve same-callback endpoint coalescing, but submit before the next
    // physical input source can overtake this accepted selection request.
    data->selection_idle = g_idle_add_full(
        G_PRIORITY_HIGH,
        +[](gpointer p) -> gboolean {
          auto* object = g_weak_ref_get(static_cast<GWeakRef*>(p));
          if (!object) return G_SOURCE_REMOVE;
          auto* current = Get(object);
          if (current) {
            current->selection_idle = 0;
            auto pending = current->pending_selection;
            current->pending_selection.reset();
            if (current->active && current->select && pending &&
                current->snapshot.revision == pending->revision) {
              current->selection_in_flight = true;
              current->sent_revision = pending->revision;
              current->sent_content = current->snapshot.content;
              const auto serial = ++current->selection_serial;
              auto reply = std::shared_ptr<GWeakRef>(new GWeakRef, [](GWeakRef* ref) {
                g_weak_ref_clear(ref); delete ref;
              });
              g_weak_ref_init(reply.get(), G_OBJECT(object));
              const bool submitted = current->select(pending->revision, pending->base, pending->extent,
                  [reply, serial](bool accepted, uint64_t revision) {
                    auto* object = g_weak_ref_get(reply.get());
                    if (!object) return;
                    auto* data = Get(object);
                    if (data && data->active && data->selection_serial == serial) {
                      data->selection_ack = std::make_pair(accepted, revision);
                      ResumeSelection(GTK_ACCESSIBLE_TEXT(object));
                    }
                    g_object_unref(object);
                  });
              if (!submitted) {
                current->selection_in_flight = false;
                current->sent_content.clear();
                current->CancelSelection();
              }
            }
          }
          g_object_unref(object);
          return G_SOURCE_REMOVE;
        }, weak, +[](gpointer p) {
          auto* weak = static_cast<GWeakRef*>(p);
          g_weak_ref_clear(weak); delete weak;
        });
  }
  static gboolean SetSelectionOffsets(GtkAccessibleText* object, gsize base,
                                       gsize extent) {
    auto* data = Get(object);
    if (!data || !data->active || !data->snapshot.input || !data->select ||
        !gtk_widget_is_sensitive(GTK_WIDGET(object)))
      return false;
    if (data->stage_selection) {
      auto staged = data->stage_selection(base, extent);
      if (staged) return *staged;
    }
    ScalarTextOffsets offsets(data->snapshot.content);
    const auto utf16_base = offsets.ToUtf16(base);
    const auto utf16_extent = offsets.ToUtf16(extent);
    if (!utf16_base || !utf16_extent ||
        *utf16_base > std::numeric_limits<int>::max() ||
        *utf16_extent > std::numeric_limits<int>::max()) return false;
    // GTK callers may replace the selection repeatedly within one callback.
    // Submit its final endpoints as one source transaction; separate requests
    // carrying the same revision would otherwise invalidate each other. Reads
    // still expose only the authoritative snapshot, never this pending value.
    data->pending_selection = PendingSelection{
        data->snapshot.revision, static_cast<int>(*utf16_base),
        static_cast<int>(*utf16_extent)};
    ScheduleSelection(object);
    return true;
  }
  static gboolean SetSelection(GtkAccessibleText* object, gsize index, GtkAccessibleTextRange* range) {
    auto* data = Get(object);
    if (!data || !data->active || index != 0 || !range) return false;
    if (range->length > std::numeric_limits<gsize>::max() - range->start)
      return false;
    // The endpoint helper validates against either the authoritative snapshot
    // or an editor's owned pending transaction, without overflowing this sum.
    return SetSelectionOffsets(object, range->start,
                                range->start + range->length);
  }
  static void Defaults(GtkAccessibleText*, char*** names, char*** values) {
    if (names) *names = g_new0(char*, 1);
    if (values) *values = g_new0(char*, 1);
  }
  static void Interface(gpointer p, gpointer) {
    auto* iface = static_cast<GtkAccessibleTextInterface*>(p);
    iface->get_contents = Contents;
    iface->get_contents_at = At;
    iface->get_caret_position = Caret;
    iface->get_selection = Selection;
    iface->get_extents = Extents;
    iface->get_offset = Offset;
    iface->get_default_attributes = Defaults;
    iface->get_attributes = +[](GtkAccessibleText* obj, unsigned, gsize* n,
                                GtkAccessibleTextRange** ranges, char*** names,
                                char*** values) -> gboolean {
      *n = 0;
      if (ranges) *ranges = nullptr;
      Defaults(obj, names, values);
      return false;
    };
    iface->set_caret_position = +[](GtkAccessibleText* self, unsigned offset) -> gboolean {
      GtkAccessibleTextRange range{offset, 0}; return SetSelection(self, 0, &range);
    };
    iface->set_selection = SetSelection;
  }
};
}  // namespace lynx::gtk
#endif
