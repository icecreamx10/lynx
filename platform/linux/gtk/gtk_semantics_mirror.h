// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_SEMANTICS_MIRROR_H_
#define PLATFORM_LINUX_GTK_GTK_SEMANTICS_MIRROR_H_

#include <gtk/gtk.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "base/include/string/string_utils.h"
#include "platform/linux/gtk/gtk_semantics_tree.h"
#include "platform/linux/gtk/gtk_semantics_editable.h"
#include "platform/linux/gtk/gtk_semantics_text_accessible.h"
#include "clay/ui/semantics/gtk_semantics_metadata.h"

namespace lynx::gtk {
// Non-painting, non-targetable native mirror of owned engine metadata.
// Names, roles and spoken status/value retain the existing Lynx attribute contract.
class SemanticsMirror {
  struct Node {
    GtkWidget parent;
    float x, y, width, height;
    SemanticsMirror* owner;
    int id;
    uint64_t generation, source_identity;
    bool focusable, source_focused;
    bool platform_valid, reported_focusable, reported_focused;
  };
  struct Owned { GtkWidget* widget; uint64_t identity, source_identity; GtkAccessibleRole role; bool text; bool input; bool password; };
  struct ActionSpec { const char* name; int bit; };
  static constexpr ActionSpec actions_[] = {
      {"lynx.activate", 1}, {"lynx.long-press", 2},
      {"lynx.scroll-left", 4}, {"lynx.scroll-right", 8},
      {"lynx.scroll-up", 16}, {"lynx.scroll-down", 32},
      {"lynx.show-on-screen", 64}};
  static void DetachFromParent(GtkWidget* widget) {
    if (auto* parent = gtk_widget_get_parent(widget)) {
      if (GTK_IS_FIXED(parent)) {
        gtk_fixed_remove(GTK_FIXED(parent), widget);
      } else {
        gtk_widget_unparent(widget);
      }
    }
  }
  static void Release(GtkWidget* widget) {
    SemanticEditable::Deactivate(widget);
    SemanticTextData::Deactivate(widget);
    reinterpret_cast<Node*>(widget)->owner = nullptr;
    DetachFromParent(widget);
    g_object_unref(widget);
  }
  static GtkAccessibleRole NativeRole(clay::GtkSemanticsMetadata::Role role) {
    using Role = clay::GtkSemanticsMetadata::Role;
    switch (role) {
      case Role::kButton: return GTK_ACCESSIBLE_ROLE_BUTTON;
      case Role::kImage: return GTK_ACCESSIBLE_ROLE_IMG;
      case Role::kText: return GTK_ACCESSIBLE_ROLE_LABEL;
      case Role::kTextInput: return GTK_ACCESSIBLE_ROLE_TEXT_BOX;
      case Role::kLink: return GTK_ACCESSIBLE_ROLE_LINK;
      case Role::kHeading: return GTK_ACCESSIBLE_ROLE_HEADING;
      case Role::kCheckbox: return GTK_ACCESSIBLE_ROLE_CHECKBOX;
      case Role::kSwitch: return GTK_ACCESSIBLE_ROLE_SWITCH;
      case Role::kProgressBar: return GTK_ACCESSIBLE_ROLE_PROGRESS_BAR;
      default: return GTK_ACCESSIBLE_ROLE_GROUP;
    }
  }
  static GType NodeType(bool text = false, bool input = false) {
    if (input) {
      static const GType type=[] {
        auto type=g_type_register_static_simple(NodeType(true),"LynxGtkSemanticInputNode",sizeof(GtkWidgetClass),
            +[](gpointer k,gpointer) {
              auto* c=G_OBJECT_CLASS(k);c->get_property=SemanticEditable::GetProperty;c->set_property=SemanticEditable::SetProperty;
              gtk_editable_install_properties(c,SemanticEditable::kPropertyBase);
              g_object_class_install_property(c,SemanticEditable::kRevisionProperty,
                  g_param_spec_uint64("text-revision","Text revision","Authoritative source text revision",
                    0,G_MAXUINT64,0,GParamFlags(G_PARAM_READABLE|G_PARAM_EXPLICIT_NOTIFY|G_PARAM_STATIC_STRINGS)));
              g_object_class_install_property(c,SemanticEditable::kPurposeProperty,
                  g_param_spec_enum("input-purpose","Input purpose","Source input purpose",
                    GTK_TYPE_INPUT_PURPOSE,GTK_INPUT_PURPOSE_FREE_FORM,
                    GParamFlags(G_PARAM_READABLE|G_PARAM_STATIC_STRINGS)));
            },sizeof(Node),nullptr,GTypeFlags(0));
        static const GInterfaceInfo info{SemanticEditable::Interface,nullptr,nullptr};
        g_type_add_interface_static(type,GTK_TYPE_EDITABLE,&info);return type;
      }();return type;
    }
    if (text) {
      static const GType type = [] {
        auto type = g_type_register_static_simple(NodeType(false), "LynxGtkSemanticTextNode",
            sizeof(GtkWidgetClass), nullptr, sizeof(Node), nullptr, GTypeFlags(0));
        static const GInterfaceInfo info{SemanticTextData::Interface, nullptr, nullptr};
        g_type_add_interface_static(type, GTK_TYPE_ACCESSIBLE_TEXT, &info);
        return type;
      }();
      return type;
    }
    static const GType type = [] {
      auto type = g_type_register_static_simple(
        GTK_TYPE_WIDGET, "LynxGtkSemanticNode", sizeof(GtkWidgetClass),
        +[](gpointer klass, gpointer) {
          auto* widget = GTK_WIDGET_CLASS(klass);
          gtk_widget_class_set_accessible_role(widget, GTK_ACCESSIBLE_ROLE_GROUP);
          for (const auto& action : actions_)
            gtk_widget_class_install_action(widget, action.name, nullptr,
                +[](GtkWidget* widget, const char* name, GVariant*) {
                  auto* node = reinterpret_cast<Node*>(widget);
                  if (!node->owner || !node->owner->dispatch_) return;
                  auto found = node->owner->nodes_.find(node->id);
                  if (found == node->owner->nodes_.end() ||
                      found->second.widget != widget || !gtk_widget_is_sensitive(widget)) return;
                  for (const auto& spec : actions_)
                    if (std::strcmp(name, spec.name) == 0)
                      node->owner->dispatch_(node->generation, node->id,
                                            node->source_identity, spec.bit);
                });
          widget->measure = +[](GtkWidget*, GtkOrientation, int, int* minimum,
                                int* natural, int* min_base, int* nat_base) {
            *minimum = *natural = 0;
            *min_base = *nat_base = -1;
          };
          widget->size_allocate = +[](GtkWidget* self, int, int, int) {
            auto* parent = reinterpret_cast<Node*>(self);
            for (auto* child = gtk_widget_get_first_child(self); child;
                 child = gtk_widget_get_next_sibling(child)) {
              auto* node = reinterpret_cast<Node*>(child);
              const graphene_point_t offset{node->x - parent->x,
                                            node->y - parent->y};
              // A custom layout still must measure children before allocating.
              // Bounds come from Clay; the non-painting proxy requests no space.
              int minimum = 0, natural = 0;
              gtk_widget_measure(child, GTK_ORIENTATION_HORIZONTAL, -1,
                                 &minimum, &natural, nullptr, nullptr);
              gtk_widget_measure(child, GTK_ORIENTATION_VERTICAL,
                                 static_cast<int>(std::ceil(node->width)),
                                 &minimum, &natural, nullptr, nullptr);
              gtk_widget_allocate(child, static_cast<int>(std::ceil(node->width)),
                                  static_cast<int>(std::ceil(node->height)), -1,
                                  gsk_transform_translate(nullptr, &offset));
            }
          };
          G_OBJECT_CLASS(klass)->dispose = +[](GObject* object) {
            auto* widget = GTK_WIDGET(object);
            while (auto* child = gtk_widget_get_first_child(widget))
              gtk_widget_unparent(child);
            if (auto* parent = G_OBJECT_CLASS(
                    g_type_class_peek_parent(G_OBJECT_GET_CLASS(object)))) {
              parent->dispose(object);
            }
          };
        }, sizeof(Node), +[](GTypeInstance* instance, gpointer) {
          gtk_widget_set_can_target(GTK_WIDGET(instance), false);
        }, GTypeFlags(0));
      static const GInterfaceInfo accessible_info{
          +[](gpointer p, gpointer) {
            auto* iface = static_cast<GtkAccessibleInterface*>(p);
            parent_accessible_ = static_cast<GtkAccessibleInterface*>(g_type_interface_peek_parent(iface));
            iface->get_platform_state = +[](GtkAccessible* accessible, GtkAccessiblePlatformState state) -> gboolean {
              auto* node = reinterpret_cast<Node*>(accessible);
              if (state == GTK_ACCESSIBLE_PLATFORM_STATE_FOCUSABLE)
                return node->owner && node->focusable && gtk_widget_is_sensitive(GTK_WIDGET(accessible));
              if (state == GTK_ACCESSIBLE_PLATFORM_STATE_FOCUSED)
                return node->owner && node->source_focused && node->focusable &&
                    gtk_widget_is_sensitive(GTK_WIDGET(accessible)) && node->owner->HasPlatformFocus();
              return parent_accessible_->get_platform_state(accessible, state);
            };
          }, nullptr, nullptr};
      g_type_add_interface_static(type, GTK_TYPE_ACCESSIBLE, &accessible_info);
      return type;
    }();
    return type;
  }
 public:
  using Dispatch = std::function<void(uint64_t, int, uint64_t, int)>;
  explicit SemanticsMirror(GtkWidget* plane, std::function<bool()> focus = {})
      : focus_(std::move(focus)), plane_(plane) { g_weak_ref_init(&root_, nullptr); }
  using EditDispatch = std::function<void(uint64_t,int,uint64_t,uint64_t,std::vector<clay::GtkSemanticsTextEdit>,std::function<void(uint64_t)>)>;
  void SetEditDispatcher(EditDispatch dispatch) {edit_dispatch_=std::move(dispatch);}
  using TextDispatch = std::function<void(uint64_t, int, uint64_t, uint64_t, int, int, SemanticTextData::SelectionComplete)>;
  void SetTextDispatcher(TextDispatch dispatch) { text_dispatch_ = std::move(dispatch); }
  void SetActionDispatcher(Dispatch dispatch) { dispatch_ = std::move(dispatch); }
  ~SemanticsMirror() { DisconnectRoot(); Reset(); g_weak_ref_clear(&root_); }
  SemanticsMirror(const SemanticsMirror&) = delete;
  SemanticsMirror& operator=(const SemanticsMirror&) = delete;
  void Reset() {
    // Independent strong references keep children alive while parents detach.
    for (auto& [id, owned] : nodes_) {
      SemanticEditable::Deactivate(owned.widget);
      SemanticTextData::Deactivate(owned.widget);
      reinterpret_cast<Node*>(owned.widget)->owner = nullptr;
    }
    for (auto& [id, owned] : nodes_) DetachFromParent(owned.widget);
    for (auto& [id, owned] : nodes_) g_object_unref(owned.widget);
    nodes_.clear();
  }
  template <typename SemanticNode>
  void Sync(const SemanticsTree<SemanticNode>& tree, uint64_t generation) {
    ObserveRoot();
    std::vector<int> pending;
    if (tree.Find(0)) pending.push_back(0);
    std::vector<int> order;
    std::unordered_set<int> live;
    while (!pending.empty()) {
      const int id = pending.back(); pending.pop_back();
      const auto* entry = tree.Find(id);
      live.insert(id); order.push_back(id);
      auto found = nodes_.find(id);
      if (found != nodes_.end() && (found->second.identity != entry->identity ||
          found->second.source_identity != entry->data.gtk_identity ||
          found->second.role != NativeRole(entry->data.gtk_metadata.role) ||
          found->second.text != entry->data.gtk_text.valid || found->second.input != entry->data.gtk_text.input ||
          found->second.password != entry->data.gtk_text.password)) {
        Release(found->second.widget); nodes_.erase(found);
      }
      if (!nodes_.count(id)) {
        const auto role = NativeRole(entry->data.gtk_metadata.role);
        auto* widget = GTK_WIDGET(g_object_new(NodeType(entry->data.gtk_text.valid,entry->data.gtk_text.input), "accessible-role", role, nullptr));
        g_object_ref_sink(widget);
        // Password purpose must be available before the node is parented and
        // its AT-SPI role is first exported. Type changes replace the native ID.
        if (entry->data.gtk_text.valid)
          SemanticTextData::Update(widget, entry->data.gtk_text);
        nodes_.emplace(id, Owned{widget, entry->identity, entry->data.gtk_identity, role, entry->data.gtk_text.valid, entry->data.gtk_text.input, entry->data.gtk_text.password});
      }
      // Source list is reverse paint order; expose paint order to native clients.
      for (int child : entry->data.children_in_hittest_order) pending.push_back(child);
    }
    for (auto it = nodes_.begin(); it != nodes_.end();) {
      if (live.count(it->first)) { ++it; continue; }
      Release(it->second.widget); it = nodes_.erase(it);
    }
    std::unordered_map<GtkWidget*, GtkWidget*> previous;
    for (int id : order) {
      const auto* entry = tree.Find(id);
      auto* widget = nodes_.at(id).widget;
      auto* parent = entry->parent ? nodes_.at(*entry->parent).widget : plane_;
      if (gtk_widget_get_parent(widget) != parent) {
        DetachFromParent(widget);
        if (entry->parent) {
          gtk_widget_insert_after(widget, parent, previous[parent]);
        } else {
          gtk_fixed_put(GTK_FIXED(plane_), widget, 0, 0);
        }
      } else if (entry->parent) {
        gtk_widget_insert_after(widget, parent, previous[parent]);
      }
      previous[parent] = widget;
      const auto& rect = entry->data.rect;
      auto* node = reinterpret_cast<Node*>(widget);
      node->owner = this; node->id = id; node->generation = generation;
      node->source_identity = entry->data.gtk_identity;
      const auto& metadata = entry->data.gtk_metadata;
      gtk_widget_set_sensitive(widget, !metadata.disabled);
      node->focusable = metadata.focusable;
      node->source_focused = metadata.focused;
      gtk_accessible_update_state(GTK_ACCESSIBLE(widget),
          GTK_ACCESSIBLE_STATE_DISABLED, metadata.disabled, -1);
      if (metadata.selected)
        gtk_accessible_update_state(GTK_ACCESSIBLE(widget),
            GTK_ACCESSIBLE_STATE_SELECTED, true, -1);
      else
        gtk_accessible_reset_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_STATE_SELECTED);
      auto description = lynx::base::U16StringToU8(metadata.status);
      const auto value = lynx::base::U16StringToU8(metadata.value);
      if (!value.empty()) {
        if (!description.empty()) description += " ";
        description += value;
      }
      auto role_description = lynx::base::U16StringToU8(metadata.role_description);
      // GTK 4.22 AT-SPI does not export ROLE_DESCRIPTION. Preserve custom
      // descriptions in the spoken description via public GTK properties.
      if (!role_description.empty() && role_description != "button" &&
          role_description != "switch" && role_description != "checkbox" &&
          role_description != "image" && role_description != "progressbar") {
        if (!description.empty()) description += " ";
        description += role_description;
      }
      gtk_accessible_update_property(GTK_ACCESSIBLE(widget),
          GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, description.c_str(),
          GTK_ACCESSIBLE_PROPERTY_ROLE_DESCRIPTION, role_description.c_str(), -1);
      if (!value.empty())
        gtk_accessible_update_property(GTK_ACCESSIBLE(widget),
            GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, value.c_str(), -1);
      else
        gtk_accessible_reset_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT);
      for (const auto& action : actions_)
        gtk_widget_action_set_enabled(widget, action.name,
            entry->data.gtk_identity != 0 && !metadata.disabled &&
            (entry->data.actions & action.bit) != 0);
      node->x = rect.Left(); node->y = rect.Top();
      node->width = std::max(0.f, rect.Width());
      node->height = std::max(0.f, rect.Height());
      auto label = lynx::base::U16StringToU8(entry->data.label);
      gtk_accessible_update_property(GTK_ACCESSIBLE(widget),
          GTK_ACCESSIBLE_PROPERTY_LABEL, label.c_str(), -1);
      if (!entry->parent) {
        gtk_fixed_move(GTK_FIXED(plane_), widget, node->x, node->y);
        gtk_widget_set_size_request(widget, static_cast<int>(std::ceil(node->width)),
                                   static_cast<int>(std::ceil(node->height)));
      }
      // Deliver real focus before caret/selection/content notifications. Orca
      // otherwise can silently adopt a text-caret event as its locus and skip
      // the later focus announcement. AT-SPI reads see the final owned snapshot
      // when this GTK callback returns; old/new text payloads stay authoritative.
      NotifyFocus(widget);
      if (entry->data.gtk_text.valid) {
        SemanticTextData::Update(widget, entry->data.gtk_text);
        SemanticTextData::Get(widget)->select = [widget](uint64_t revision, int base, int extent, SemanticTextData::SelectionComplete complete) {
          auto* node = reinterpret_cast<Node*>(widget);
          if (!node->owner || !node->owner->text_dispatch_ || !gtk_widget_is_sensitive(widget)) return false;
          auto found = node->owner->nodes_.find(node->id);
          if (found == node->owner->nodes_.end() || found->second.widget != widget) return false;
          node->owner->text_dispatch_(node->generation, node->id, node->source_identity, revision, base, extent, std::move(complete));
          return true;
        };
        gtk_accessible_update_property(GTK_ACCESSIBLE(widget),
            GTK_ACCESSIBLE_PROPERTY_READ_ONLY, entry->data.gtk_text.read_only, -1);
        gtk_accessible_update_property(GTK_ACCESSIBLE(widget),
            GTK_ACCESSIBLE_PROPERTY_MULTI_LINE, entry->data.gtk_text.multiline, -1);
      }
      if (entry->data.gtk_text.input)
        SemanticEditable::Sync(widget,[widget](uint64_t revision,std::vector<clay::GtkSemanticsTextEdit> edits,std::function<void(uint64_t)> complete) {
          auto* node=reinterpret_cast<Node*>(widget);
          if(!node->owner || !node->owner->edit_dispatch_ || !gtk_widget_is_sensitive(widget)) {complete(revision);return;}
          node->owner->edit_dispatch_(node->generation,node->id,node->source_identity,revision,std::move(edits),std::move(complete));
        });
      gtk_widget_queue_allocate(widget);
    }
  }
 private:
  bool HasPlatformFocus() const { return focus_ && focus_(); }
  static void NotifyFocus(GtkWidget* widget) {
    auto* node = reinterpret_cast<Node*>(widget);
    const bool focusable = gtk_accessible_get_platform_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PLATFORM_STATE_FOCUSABLE);
    const bool focused = gtk_accessible_get_platform_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PLATFORM_STATE_FOCUSED);
    const bool focusable_changed = !node->platform_valid || focusable != node->reported_focusable;
    const bool focused_changed = !node->platform_valid || focused != node->reported_focused;
    node->platform_valid = true;
    node->reported_focusable = focusable;
    node->reported_focused = focused;
    if (focusable_changed)
      gtk_accessible_update_platform_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PLATFORM_STATE_FOCUSABLE);
    if (focused_changed)
      gtk_accessible_update_platform_state(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PLATFORM_STATE_FOCUSED);
  }
  void RefreshFocus() {
    for (auto& [id, owned] : nodes_) NotifyFocus(owned.widget);
  }
  void DisconnectRoot() {
    if (auto* root = g_weak_ref_get(&root_)) {
      for (auto id : {root_active_, root_focus_}) if (id) g_signal_handler_disconnect(root, id);
      g_object_unref(root);
    }
    root_active_ = root_focus_ = 0;
    g_weak_ref_set(&root_, nullptr);
  }
  void ObserveRoot() {
    auto* current = gtk_widget_get_root(plane_);
    auto* previous = g_weak_ref_get(&root_);
    const bool same = previous == reinterpret_cast<gpointer>(current);
    if (previous) g_object_unref(previous);
    if (same) return;
    DisconnectRoot();
    if (current && GTK_IS_WINDOW(current)) {
      g_weak_ref_set(&root_, G_OBJECT(current));
      auto notify = G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
        static_cast<SemanticsMirror*>(data)->RefreshFocus();
      });
      root_active_ = g_signal_connect(current, "notify::is-active", notify, this);
      root_focus_ = g_signal_connect(current, "notify::focus-widget", notify, this);
    }
  }
  inline static GtkAccessibleInterface* parent_accessible_ = nullptr;
  GWeakRef root_;
  gulong root_active_ = 0, root_focus_ = 0;
  std::function<bool()> focus_;
  Dispatch dispatch_;
  EditDispatch edit_dispatch_;
  TextDispatch text_dispatch_;
  GtkWidget* plane_;
  std::unordered_map<int, Owned> nodes_;
};
}  // namespace lynx::gtk
#endif
