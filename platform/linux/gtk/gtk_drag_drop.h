// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_DRAG_DROP_H_
#define PLATFORM_LINUX_GTK_GTK_DRAG_DROP_H_

#include <gtk/gtk.h>

#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lynx::gtk {
// GTK owns the native transfer; Clay owns hit testing and event bubbling.
class DragDrop {
public:
  using Files = std::list<std::unordered_map<std::string, std::string>>;
  using Guard = std::function<bool()>;
  using Capture = std::function<Guard(double, double)>;
  using Drop = std::function<void(double, double, bool, std::string, Files, Guard)>;
  DragDrop(GtkWidget *widget, std::function<double()> scale,
           std::function<void(double, double)> motion,
           std::function<void()> leave, Capture capture, Drop drop)
      : widget_(widget), state_(std::make_shared<State>()) {
    state_->scale = std::move(scale);
    state_->motion = std::move(motion);
    state_->leave = std::move(leave);
    state_->drop = std::move(drop);
    state_->capture = std::move(capture);
    target_ = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY);
    GType types[] = {GDK_TYPE_FILE_LIST, G_TYPE_STRING};
    gtk_drop_target_set_gtypes(target_, types, G_N_ELEMENTS(types));
    gtk_drop_target_set_preload(target_, TRUE);
    // Native GTK children get the first opportunity to consume their drops.
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(target_),
                                               GTK_PHASE_BUBBLE);
    g_signal_connect(target_, "enter",
                     G_CALLBACK(+[](GtkDropTarget *, double x, double y,
                                    gpointer data) -> GdkDragAction {
                       auto *self = static_cast<DragDrop *>(data);
                       self->CancelMetadata();
                       auto &state = *self->state_;
                       state.accepted = false;
                       state.active = true;
                       state.motion(x * state.scale(), y * state.scale());
                       return GDK_ACTION_COPY;
                     }),
                     this);
    g_signal_connect(target_, "motion",
                     G_CALLBACK(+[](GtkDropTarget *, double x, double y,
                                    gpointer data) -> GdkDragAction {
                       auto &state = *static_cast<DragDrop *>(data)->state_;
                       state.motion(x * state.scale(), y * state.scale());
                       return GDK_ACTION_COPY;
                     }),
                     this);
    g_signal_connect(target_, "leave",
                     G_CALLBACK(+[](GtkDropTarget *, gpointer data) {
                       auto &state = *static_cast<DragDrop *>(data)->state_;
                       if (!state.accepted && state.active)
                         state.leave();
                       state.active = false;
                     }),
                     this);
    g_signal_connect(
        target_, "drop",
        G_CALLBACK(+[](GtkDropTarget *, const GValue *value, double x, double y,
                       gpointer data) -> gboolean {
          return static_cast<DragDrop *>(data)->Receive(value, x, y);
        }),
        this);
    gtk_widget_add_controller(widget_, GTK_EVENT_CONTROLLER(target_));
    g_signal_connect(widget_, "unmap",
                     G_CALLBACK(+[](GtkWidget *, gpointer data) {
                       static_cast<DragDrop *>(data)->Reset();
                     }),
                     this);
  }
  ~DragDrop() {
    Reset();
    state_->alive = false;
    state_->motion = {};
    state_->leave = {};
    state_->drop = {};
    state_->capture = {};
    g_signal_handlers_disconnect_by_data(widget_, this);
    g_signal_handlers_disconnect_by_data(target_, this);
    gtk_widget_remove_controller(widget_, GTK_EVENT_CONTROLLER(target_));
  }
  void Reset() {
    CancelMetadata();
    if (gtk_drop_target_get_current_drop(target_))
      gtk_drop_target_reject(target_);
    if (state_->active || state_->accepted)
      state_->leave();
    state_->accepted = false;
    state_->active = false;
  }

private:
  struct State {
    ~State() { g_object_unref(cancel); }
    bool alive = true;
    bool accepted = false;
    bool active = false;
    uint64_t generation = 0;
    GCancellable *cancel = g_cancellable_new();
    std::function<double()> scale;
    std::function<void(double, double)> motion;
    std::function<void()> leave;
    Drop drop;
    Capture capture;
  };
  struct Request {
    ~Request() {
      for (auto *file : files)
        g_object_unref(file);
    }
    std::weak_ptr<State> state;
    uint64_t generation;
    double x, y;
    size_t next = 0;
    std::vector<GFile *> files;
    Files metadata;
    Guard target_guard;
  };
  void CancelMetadata() {
    ++state_->generation;
    g_cancellable_cancel(state_->cancel);
    g_clear_object(&state_->cancel);
    state_->cancel = g_cancellable_new();
  }
  static void QueryNext(std::shared_ptr<Request> request) {
    auto state = request->state.lock();
    if (!state || !state->alive || state->generation != request->generation)
      return;
    if (request->next == request->files.size()) {
      if (request->metadata.empty() || !request->target_guard())
        state->leave();
      else
        state->drop(request->x, request->y, true, {},
                    std::move(request->metadata), std::move(request->target_guard));
      return;
    }
    auto *file = request->files[request->next++];
    auto *pending = new std::shared_ptr<Request>(std::move(request));
    g_file_query_info_async(
        file,
        G_FILE_ATTRIBUTE_STANDARD_NAME
        "," G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE
        "," G_FILE_ATTRIBUTE_STANDARD_SIZE "," G_FILE_ATTRIBUTE_TIME_MODIFIED,
        G_FILE_QUERY_INFO_NONE, G_PRIORITY_DEFAULT, state->cancel,
        +[](GObject *source, GAsyncResult *result, gpointer data) {
          std::unique_ptr<std::shared_ptr<Request>> pending(
              static_cast<std::shared_ptr<Request> *>(data));
          auto request = std::move(*pending);
          GError *error = nullptr;
          auto *info = g_file_query_info_finish(G_FILE(source), result, &error);
          if (info) {
            auto *path = g_file_get_path(G_FILE(source));
            auto *name = g_filename_display_basename(path);
            const char *type = g_file_info_get_content_type(info);
            request->metadata.push_back(
                {{"path", path},
                 {"name", name},
                 {"type", type ? type : ""},
                 {"size", std::to_string(g_file_info_get_size(info))},
                 {"lastModified",
                  std::to_string(g_file_info_get_attribute_uint64(
                                     info, G_FILE_ATTRIBUTE_TIME_MODIFIED) *
                                 1000)}});
            g_free(name);
            g_free(path);
            g_object_unref(info);
          }
          g_clear_error(&error);
          QueryNext(std::move(request));
        },
        pending);
  }
  bool Receive(const GValue *value, double x, double y) {
    const double scale = state_->scale();
    auto target_guard = state_->capture(x * scale, y * scale);
    if (!target_guard()) return false;
    if (G_VALUE_HOLDS(value, G_TYPE_STRING)) {
      const char *text = g_value_get_string(value);
      if (!text)
        return false;
      state_->accepted = true;
      state_->drop(x * scale, y * scale, false, text, {}, std::move(target_guard));
      return true;
    }
    if (!G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
      return false;
    auto *list = static_cast<GdkFileList *>(g_value_get_boxed(value));
    if (!list)
      return false;
    auto request = std::make_shared<Request>();
    request->state = state_;
    request->target_guard = std::move(target_guard);
    request->generation = state_->generation;
    request->x = x * scale;
    request->y = y * scale;
    for (auto *entry = gdk_file_list_get_files(list); entry;
         entry = entry->next) {
      auto *file = G_FILE(entry->data);
      auto *path = g_file_get_path(file);
      // A remote URI cannot be presented as a local file path.
      if (path)
        request->files.push_back(G_FILE(g_object_ref(file)));
      g_free(path);
    }
    if (request->files.empty())
      return false;
    state_->accepted = true;
    QueryNext(std::move(request));
    return true;
  }
  GtkWidget *widget_;
  GtkDropTarget *target_;
  std::shared_ptr<State> state_;
};
} // namespace lynx::gtk
#endif // PLATFORM_LINUX_GTK_GTK_DRAG_DROP_H_
