// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License, Version 2.0.
#ifndef CLAY_SHELL_PLATFORM_LINUX_GTK_CLAY_GTK_COMPOSITOR_H_
#define CLAY_SHELL_PLATFORM_LINUX_GTK_CLAY_GTK_COMPOSITOR_H_
#include <gtk/gtk.h>

#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "clay/common/service/service_manager.h"
#include "clay/shell/platform/linux/gtk/clay_gtk_surface.h"
#include "platform/embedder/public/capi/lynx_windowless_renderer_capi.h"

namespace clay {
// Per-engine GTK presentation state. GTK objects stay on their owning thread.
// Creation requests are cancellable before the engine joins its raster thread;
// cleanup requests drain afterwards, while the GTK container is still alive.
class GtkCompositor : public std::enable_shared_from_this<GtkCompositor> {
 public:
  GtkCompositor(GtkWidget* plane, std::shared_ptr<GtkSurface> primary, bool gl);
  ~GtkCompositor();
  void RegisterServices(ServiceManager& manager);
  bool RunOnUI(std::function<void()> fn);
  void PostCleanup(std::function<void()> fn);
  void PauseCreation();
  void ResumeCreation();
  void BeginClose();
  void FinishClose();
  void DrainCleanup();
  void SetHitTest(std::function<bool(double, double)> hit_test) {
    hit_test_ = std::move(hit_test);
  }
  void SetPointerDispatch(std::function<void(lynx_pointer_event_t*)> dispatch);
  GtkWidget* plane() const { return plane_; }
  std::shared_ptr<GtkSurface> primary() const { return primary_; }
  bool gl() const { return gl_; }
  bool HitTest(double x, double y) const;
  void SendPointer(lynx_pointer_event_t* event, double x, double y);

 private:
  struct Request {
    std::function<void()> fn;
    std::promise<bool> completed;
    GSource* source = nullptr;
    bool cleanup = false;
  };
  void Execute(const std::shared_ptr<Request>& request);
  bool Queue(const std::shared_ptr<Request>& request);
  GtkWidget* plane_;
  std::shared_ptr<GtkSurface> primary_;
  bool gl_;
  std::thread::id ui_thread_;
  std::mutex mutex_;
  bool closing_ = false;
  std::vector<std::shared_ptr<Request>> requests_;
  std::function<bool(double, double)> hit_test_;
  std::function<void(lynx_pointer_event_t*)> pointer_dispatch_;
};
}  // namespace clay
#endif
