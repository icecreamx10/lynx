// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_SEMANTICS_EDITABLE_H_
#define PLATFORM_LINUX_GTK_GTK_SEMANTICS_EDITABLE_H_
#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "platform/linux/gtk/gtk_semantics_text_accessible.h"
namespace lynx::gtk {
// Edits are staged until GTK's delete+insert set_text transaction completes.
// Public reads remain authoritative source snapshots, including password masks.
class SemanticEditable {
 public:
  using Edit = clay::GtkSemanticsTextEdit;
  using Send = std::function<void(uint64_t, std::vector<Edit>,
                                  std::function<void(uint64_t)>)>;
  static constexpr unsigned kPropertyBase = 1000;
  static constexpr unsigned kRevisionProperty = 2000;
  static constexpr unsigned kPurposeProperty = 2001;
  bool active = true, in_flight = false;
  guint idle = 0;
  uint64_t revision = 0;
  std::optional<uint64_t> awaited;
  std::u16string shadow;
  std::vector<Edit> pending;
  Send send;
  std::string exported_text;
  int exported_caret = -1, exported_anchor = -1;
  bool exported_editable = false;
  uint64_t exported_revision = 0;
  static SemanticEditable* Get(gpointer widget) {
    return static_cast<SemanticEditable*>(
        g_object_get_data(G_OBJECT(widget), "lynx-semantic-editable"));
  }
  static void Deactivate(GtkWidget* widget) {
    if (auto* d = Get(widget)) {
      d->active = false;
      d->send = {};
      d->pending.clear();
      d->shadow.clear();
      if (d->idle) {
        g_source_remove(d->idle);
        d->idle = 0;
      }
    }
  }
  static void Sync(GtkWidget* widget, Send send) {
    auto* d = Get(widget);
    if (!d) {
      d = new SemanticEditable;
      g_object_set_data_full(
          G_OBJECT(widget), "lynx-semantic-editable", d,
          +[](gpointer p) { delete static_cast<SemanticEditable*>(p); });
      if (g_getenv("LYNX_GTK_TEST_EDITABLE_SIGNALS")) {
        g_signal_connect(widget, "changed", G_CALLBACK(+[](GtkEditable*, gpointer) {
          g_print("GTK4_EDITABLE_SIGNAL changed\n");
        }), nullptr);
        g_signal_connect(widget, "notify", G_CALLBACK(+[](GObject* object, GParamSpec* property, gpointer) {
          auto* text = SemanticTextData::Get(object);
          g_print("GTK4_EDITABLE_SIGNAL notify=%s password=%d\n", property->name,
                  text && text->snapshot.password);
        }), nullptr);
      }
    }
    d->send = std::move(send);
    auto* text = SemanticTextData::Get(widget);
    text->stage_selection = [widget](gsize base, gsize extent) -> std::optional<bool> {
      auto* d = Get(widget);
      if (!d || d->pending.empty()) return std::nullopt;
      if (!CanEdit(widget)) return false;
      ScalarTextOffsets offsets(d->shadow);
      auto a = offsets.ToUtf16(base), b = offsets.ToUtf16(extent);
      if (!a || !b || *a > std::numeric_limits<int>::max() ||
          *b > std::numeric_limits<int>::max()) return false;
      d->pending.push_back({static_cast<int>(*a), static_cast<int>(*b), {}, true});
      return true;
    };
    // Changes to masked text may keep the exported bullets identical. Notify a
    // separate source revision so pending async operations can invalidate indices.
    if (d->exported_revision != text->snapshot.revision) {
      d->exported_revision = text->snapshot.revision;
      g_object_notify(G_OBJECT(widget), "text-revision");
    }
    if (d->awaited && text->snapshot.revision >= *d->awaited) {
      d->in_flight = false;
      d->awaited.reset();
    }
    if (d->exported_text != text->utf8) {
      d->exported_text = text->utf8;
      g_object_notify(G_OBJECT(widget), "text");
      g_signal_emit_by_name(widget, "changed");
    }
    const auto caret = SemanticTextData::Caret(GTK_ACCESSIBLE_TEXT(widget));
    const auto anchor = ScalarTextOffsets(text->snapshot.content)
        .FromUtf16(text->snapshot.selection_base).value_or(0);
    if (d->exported_caret != static_cast<int>(caret)) {
      d->exported_caret = caret;
      g_object_notify(G_OBJECT(widget), "cursor-position");
    }
    if (d->exported_anchor != static_cast<int>(anchor)) {
      d->exported_anchor = anchor;
      g_object_notify(G_OBJECT(widget), "selection-bound");
    }
    NotifyPolicy(widget);
  }
  static bool CanEdit(GtkWidget* widget) {
    auto* d = Get(widget);
    auto* text = SemanticTextData::Get(widget);
    return d && d->active && !d->in_flight && d->send && text && text->active &&
           text->snapshot.input && !text->snapshot.read_only &&
           gtk_widget_is_sensitive(widget);
  }
  static void NotifyPolicy(GtkWidget* widget) {
    auto* d = Get(widget);
    const bool editable = CanEdit(widget);
    if (d->exported_editable != editable) {
      d->exported_editable = editable;
      g_object_notify(G_OBJECT(widget), "editable");
    }
  }
  static void Flush(GtkWidget* widget) {
    auto* d = Get(widget);
    d->idle = 0;
    if (!d->active || d->pending.empty() || !d->send) return;
    d->in_flight = true;
    NotifyPolicy(widget);
    auto weak = std::shared_ptr<GWeakRef>(new GWeakRef, [](GWeakRef* p) {
      g_weak_ref_clear(p);
      delete p;
    });
    g_weak_ref_init(weak.get(), G_OBJECT(widget));
    auto operations = std::move(d->pending);
    d->pending.clear();
    d->shadow.clear();
    d->send(d->revision, std::move(operations), [weak](uint64_t revision) {
      auto* object = g_weak_ref_get(weak.get());
      if (!object) return;
      auto* d = Get(object);
      auto* text = SemanticTextData::Get(object);
      if (d && d->active && text && text->active) {
        d->awaited = revision;
        if (text->snapshot.revision >= revision) {
          d->in_flight = false;
          d->awaited.reset();
        }
        NotifyPolicy(GTK_WIDGET(object));
      }
      g_object_unref(object);
    });
  }
  static bool Begin(GtkWidget* widget) {
    if (!CanEdit(widget)) return false;
    auto* d = Get(widget);
    if (d->pending.empty()) {
      auto* text = SemanticTextData::Get(widget);
      d->shadow = text->snapshot.content;
      d->revision = text->snapshot.revision;
    }
    return true;
  }
  static void AdoptSelection(GtkWidget* widget) {
    auto* d = Get(widget);
    auto* text = SemanticTextData::Get(widget);
    if (text->pending_selection) {
      const auto selection = *text->pending_selection;
      if (selection.revision == d->revision)
        d->pending.push_back({selection.base, selection.extent, {}, true});
      text->CancelSelection();
    }
  }
  static void Schedule(GtkWidget* widget) {
    auto* d = Get(widget);
    if (!d->idle)
      d->idle = g_idle_add_full(
          G_PRIORITY_DEFAULT_IDLE,
          +[](gpointer p) -> gboolean {
            Flush(GTK_WIDGET(p));
            return G_SOURCE_REMOVE;
          },
          g_object_ref(widget), +[](gpointer p) { g_object_unref(p); });
  }
  static void Insert(GtkEditable* object, const char* raw, int length,
                     int* position) {
    auto* widget = GTK_WIDGET(object);
    if (!position || !raw || length < 0 ||
        !g_utf8_validate(raw, length, nullptr) || !Begin(widget))
      return;
    auto* d = Get(widget);
    ScalarTextOffsets offsets(d->shadow);
    if (*position < 0 || static_cast<size_t>(*position) > offsets.characters())
      return;
    glong size = 0;
    auto* chars = g_utf8_to_utf16(raw, length, nullptr, &size, nullptr);
    if (!chars) return;
    std::u16string inserted(reinterpret_cast<char16_t*>(chars), size);
    g_free(chars);
    const auto start = *offsets.ToUtf16(*position);
    if (start > std::numeric_limits<int>::max()) return;
    AdoptSelection(widget);
    d->pending.push_back(
        {static_cast<int>(start), static_cast<int>(start), inserted});
    auto* text = SemanticTextData::Get(widget);
    auto visible = text->snapshot.password
                       ? std::u16string(ScalarTextOffsets(inserted).characters(),
                                        u'•')
                       : inserted;
    d->shadow.insert(start, visible);
    *position += ScalarTextOffsets(visible).characters();
    Schedule(widget);
  }
  static void Delete(GtkEditable* object, int first, int last) {
    auto* widget = GTK_WIDGET(object);
    if (!Begin(widget)) return;
    auto* d = Get(widget);
    ScalarTextOffsets offsets(d->shadow);
    if (last < 0) last = offsets.characters();
    if (first < 0 || last < first ||
        static_cast<size_t>(last) > offsets.characters())
      return;
    auto a = *offsets.ToUtf16(first), b = *offsets.ToUtf16(last);
    if (b > std::numeric_limits<int>::max()) return;
    AdoptSelection(widget);
    d->pending.push_back({static_cast<int>(a), static_cast<int>(b), {}});
    d->shadow.erase(a, b - a);
    Schedule(widget);
  }
  static void GetProperty(GObject* object, unsigned id, GValue* value,
                          GParamSpec* pspec) {
    auto* text = SemanticTextData::Get(object);
    if (id == kPurposeProperty) {
      g_value_set_enum(value, text && text->snapshot.password
                                  ? GTK_INPUT_PURPOSE_PASSWORD
                                  : GTK_INPUT_PURPOSE_FREE_FORM);
      return;
    }
    if (id == kRevisionProperty) {
      g_value_set_uint64(value, text ? text->snapshot.revision : 0);
      return;
    }
    const auto code = id - kPropertyBase;
    switch (code) {
      case GTK_EDITABLE_PROP_TEXT:
        g_value_set_string(value, text ? text->utf8.c_str() : "");
        break;
      case GTK_EDITABLE_PROP_CURSOR_POSITION:
        g_value_set_int(
            value,
            text ? SemanticTextData::Caret(GTK_ACCESSIBLE_TEXT(object)) : 0);
        break;
      case GTK_EDITABLE_PROP_SELECTION_BOUND:
        g_value_set_int(value,
                        text ? ScalarTextOffsets(text->snapshot.content)
                                   .FromUtf16(text->snapshot.selection_base)
                                   .value_or(0)
                             : 0);
        break;
      case GTK_EDITABLE_PROP_EDITABLE:
        g_value_set_boolean(value, CanEdit(GTK_WIDGET(object)));
        break;
      case GTK_EDITABLE_PROP_WIDTH_CHARS:
      case GTK_EDITABLE_PROP_MAX_WIDTH_CHARS:
        g_value_set_int(value, -1);
        break;
      case GTK_EDITABLE_PROP_XALIGN:
        g_value_set_float(value, 0);
        break;
      case GTK_EDITABLE_PROP_ENABLE_UNDO:
        g_value_set_boolean(value, true);
        break;
      default:
        if (auto* parent = G_OBJECT_CLASS(
                g_type_class_peek_parent(G_OBJECT_GET_CLASS(object)))) {
          parent->get_property(object, id, value, pspec);
        }
    }
  }
  static void SetProperty(GObject* object, unsigned id, const GValue* value,
                          GParamSpec* pspec) {
    if (id == kPropertyBase + GTK_EDITABLE_PROP_TEXT)
      gtk_editable_set_text(GTK_EDITABLE(object), g_value_get_string(value));
    else if (id < kPropertyBase ||
             id >= kPropertyBase + GTK_EDITABLE_NUM_PROPERTIES)
      if (auto* parent = G_OBJECT_CLASS(
              g_type_class_peek_parent(G_OBJECT_GET_CLASS(object)))) {
        parent->set_property(object, id, value, pspec);
      }
    // Source owns readonly/style/history policy; native properties cannot relax
    // it.
  }
  static void Interface(gpointer p, gpointer) {
    auto* i = static_cast<GtkEditableInterface*>(p);
    i->get_text = +[](GtkEditable* obj) -> const char* {
      auto* t = SemanticTextData::Get(obj);
      return t && t->active ? t->utf8.c_str() : "";
    };
    i->do_insert_text = Insert;
    i->do_delete_text = Delete;
    i->get_selection_bounds =
        +[](GtkEditable* obj, int* start, int* end) -> gboolean {
      auto* t = SemanticTextData::Get(obj);
      *start = *end = 0;
      if (!t || !t->active) return false;
      ScalarTextOffsets offsets(t->snapshot.content);
      *start = offsets.FromUtf16(t->snapshot.selection_base).value_or(0);
      *end = offsets.FromUtf16(t->snapshot.selection_extent).value_or(0);
      return *start != *end;
    };
    i->set_selection_bounds = +[](GtkEditable* obj, int first, int last) {
      auto* t = SemanticTextData::Get(obj);
      if (!t || !t->active) return;
      auto* d = Get(obj);
      const auto& content = d && !d->pending.empty() ? d->shadow : t->snapshot.content;
      const auto length = static_cast<int>(std::min<std::size_t>(
          ScalarTextOffsets(content).characters(),
          std::numeric_limits<int>::max()));
      if (first < 0) first = length;
      if (last < 0) last = length;
      // GtkEditable preserves anchor/caret order and clamps to the text end.
      // GtkAccessibleTextRange cannot encode a backwards selection.
      SemanticTextData::SetSelectionOffsets(
          GTK_ACCESSIBLE_TEXT(obj), std::min(first, length),
          std::min(last, length));
    };
  }
};
}  // namespace lynx::gtk
#endif
