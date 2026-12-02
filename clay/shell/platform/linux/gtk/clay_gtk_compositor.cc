// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License, Version 2.0.
#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "clay/shell/common/services/compositor/platform_overlay_service.h"
#include "clay/shell/common/services/compositor/presenter_service.h"
#include "clay/shell/platform/embedder/embedder_surface_gl.h"
#include "clay/shell/platform/embedder/embedder_surface_software.h"
#include "clay/shell/platform/linux/gtk/clay_gtk_compositor.h"
#include "platform/linux/gtk/gtk_pointer_bridge.h"

namespace clay {
namespace {
GtkWidget* CreateRegion(std::function<bool(double, double)>* hit_test) {
  static const GType type = g_type_register_static_simple(
      GTK_TYPE_WIDGET, "ClayGtkOverlayRegion", sizeof(GtkWidgetClass),
      +[](gpointer klass, gpointer) {
        auto* widget_class = GTK_WIDGET_CLASS(klass);
        widget_class->snapshot = +[](GtkWidget* widget, GtkSnapshot* snapshot) {
          if (auto* child = gtk_widget_get_first_child(widget))
            gtk_widget_snapshot_child(widget, child, snapshot);
        };
        widget_class->measure =
            +[](GtkWidget*, GtkOrientation, int, int* minimum, int* natural,
                int* min_baseline, int* natural_baseline) {
              *minimum = *natural = 0;
              *min_baseline = *natural_baseline = -1;
            };
        widget_class->size_allocate =
            +[](GtkWidget* widget, int width, int height, int baseline) {
              if (auto* child = gtk_widget_get_first_child(widget)) {
                // Clay supplies the region bounds, but GTK still requires a
                // measured child before allocation, including after resize.
                int minimum = 0, natural = 0;
                gtk_widget_measure(child, GTK_ORIENTATION_HORIZONTAL, -1,
                                   &minimum, &natural, nullptr, nullptr);
                gtk_widget_measure(child, GTK_ORIENTATION_VERTICAL, width,
                                   &minimum, &natural, nullptr, nullptr);
                gtk_widget_allocate(child, width, height, baseline, nullptr);
              }
            };
        widget_class->contains =
            +[](GtkWidget* widget, double x, double y) -> gboolean {
          if (x < 0 || y < 0 || x >= gtk_widget_get_width(widget) ||
              y >= gtk_widget_get_height(widget))
            return false;
          auto* test = static_cast<std::function<bool(double, double)>*>(
              g_object_get_data(G_OBJECT(widget), "clay-overlay-hit"));
          return test && (*test)(x, y);
        };
      },
      sizeof(GtkWidget), nullptr, GTypeFlags(0));
  auto* widget = GTK_WIDGET(g_object_new(type, nullptr));
  g_object_set_data(G_OBJECT(widget), "clay-overlay-hit", hit_test);
  return widget;
}

class PlatformOverlayGtk final : public PlatformOverlay,
                                 public GPUSurfaceGLDelegate,
                                 public EmbedderSurfaceSoftwareDelegate {
 public:
  explicit PlatformOverlayGtk(std::shared_ptr<GtkCompositor> host)
      : host_(std::move(host)) {
    surface_ = std::make_shared<GtkSurface>(host_->gl());
    auto weak = std::weak_ptr<GtkCompositor>(host_);
    hit_test_ = std::make_shared<std::function<bool(double, double)>>(
        [weak, position = position_](double x, double y) {
          auto host = weak.lock();
          return host &&
                 host->HitTest(x + position->first, y + position->second);
        });
    region_ = CreateRegion(hit_test_.get());
    g_object_ref_sink(region_);
    gtk_widget_set_can_target(surface_->widget(), false);
    gtk_widget_set_parent(surface_->widget(), region_);
    gtk_fixed_put(GTK_FIXED(host_->plane()), region_, 0, 0);
    if (host_->gl()) {
      gtk_widget_realize(surface_->widget());
      valid_ = surface_->InitializeGL(host_->primary()->ProducerContext());
      output_ = fml::MakeRefCounted<EmbedderSurfaceGL>(this);
    } else {
      valid_ = true;
      output_ = fml::MakeRefCounted<EmbedderSurfaceSoftware>(this);
    }
    pointer_ = std::make_unique<lynx::gtk::PointerBridge>(
        region_,
        [weak] {
          auto host = weak.lock();
          return host ? host->primary()->DeviceScale() : 1.;
        },
        [weak, position = position_](lynx_pointer_event_t* event) {
          if (auto host = weak.lock())
            host->SendPointer(event, position->first, position->second);
        });
    gtk_widget_set_visible(region_, false);
  }
  void RetireProducerResources() override {
    output_ = nullptr;
    if (host_->gl() && surface_) surface_->RetireProducerGL();
  }
  ~PlatformOverlayGtk() override {
    // Raster normally retires GPU resources via RetireProducerResources()
    // before transferring unused overlays to the platform thread.
    output_ = nullptr;
    auto surface = std::move(surface_);
    auto* region = region_;
    auto pointer =
        std::shared_ptr<lynx::gtk::PointerBridge>(std::move(pointer_));
    auto hit_test = std::move(hit_test_);
    host_->PostCleanup([surface = std::move(surface),
                        pointer = std::move(pointer),
                        hit_test = std::move(hit_test), region]() mutable {
      g_object_set_data(G_OBJECT(region), "clay-overlay-hit", nullptr);
      pointer.reset();
      if (auto* parent = gtk_widget_get_parent(region))
        gtk_fixed_remove(GTK_FIXED(parent), region);
      gtk_widget_unparent(surface->widget());
      surface.reset();
      g_object_unref(region);
    });
  }
  bool valid() const { return valid_; }
  fml::RefPtr<OutputSurface> GetOutputSurface() const override {
    return output_;
  }
  void Display(const skity::Rect& rect) {
    auto scale = host_->primary()->DeviceScale();
    position_->first = rect.X() / scale;
    position_->second = rect.Y() / scale;
    gtk_fixed_move(GTK_FIXED(host_->plane()), region_, position_->first,
                   position_->second);
    gtk_widget_set_size_request(
        region_, std::max(1, int(std::ceil(rect.Width() / scale))),
        std::max(1, int(std::ceil(rect.Height() / scale))));
    gtk_widget_set_visible(region_, true);
  }
  void BringToFront() const {
    gtk_widget_insert_before(region_, host_->plane(), nullptr);
  }
  void Hide() { gtk_widget_set_visible(region_, false); }

 private:
  std::unique_ptr<GLContextResult> GLContextMakeCurrent() override {
    return std::make_unique<GLContextDefaultResult>(surface_->MakeCurrent());
  }
  bool GLContextClearCurrent() override { return surface_->ClearCurrent(); }
  bool GLContextPresent(const GLPresentInfo&) override {
    // Submit runs on the platform thread. Restore the shared producer context
    // after GtkGLArea/GSK work before inserting its completion fence.
    return surface_->MakeCurrent() && surface_->PresentGL();
  }
  GLFBOInfo GLContextFBO(GLFrameInfo info) const override {
    return {surface_->CreateFBO(info.width, info.height), std::nullopt};
  }
  bool GLContextFBOResetAfterPresent() const override { return true; }
  GLProcResolver GetGLProcResolver() const override {
    return &GtkSurface::ResolveGLProc;
  }
  bool OnPresentBackingStore(const void* data, size_t stride,
                             size_t height) override {
    return surface_->PresentSoftware(data, stride, height);
  }
  std::shared_ptr<GtkCompositor> host_;
  std::shared_ptr<GtkSurface> surface_;
  GtkWidget* region_ = nullptr;
  std::shared_ptr<std::pair<double, double>> position_ =
      std::make_shared<std::pair<double, double>>(0., 0.);
  bool valid_ = false;
  std::shared_ptr<std::function<bool(double, double)>> hit_test_;
  std::unique_ptr<lynx::gtk::PointerBridge> pointer_;
  fml::RefPtr<OutputSurface> output_;
};

class OverlayServiceGtk final : public PlatformOverlayService {
 public:
  explicit OverlayServiceGtk(std::shared_ptr<GtkCompositor> host)
      : host_(std::move(host)) {}
  std::vector<std::shared_ptr<PlatformOverlay>> CreatePlatformOverlay(
      size_t count) override {
    std::vector<std::shared_ptr<PlatformOverlay>> overlays;
    host_->RunOnUI([&] {
      for (size_t i = 0; i < count; ++i) {
        auto overlay = std::make_shared<PlatformOverlayGtk>(host_);
        if (!overlay->valid()) break;
        overlays.push_back(std::move(overlay));
      }
    });
    return overlays;
  }

 private:
  std::shared_ptr<GtkCompositor> host_;
};
class PresenterServiceGtk final : public PresenterService {
 public:
  void UpdateOverlay(const OverlayData& data) override {
    static_cast<PlatformOverlayGtk&>(*data.overlay).Display(data.rect);
  }
  void BringOverlayToFront(const PlatformOverlay& overlay) override {
    static_cast<const PlatformOverlayGtk&>(overlay).BringToFront();
  }
  void DisposeOverlay(PlatformOverlay& overlay) override {
    static_cast<PlatformOverlayGtk&>(overlay).Hide();
  }
};
}  // namespace

GtkCompositor::GtkCompositor(GtkWidget* plane,
                             std::shared_ptr<GtkSurface> primary, bool gl)
    : plane_(plane),
      primary_(std::move(primary)),
      gl_(gl),
      ui_thread_(std::this_thread::get_id()) {}
GtkCompositor::~GtkCompositor() {
  FinishClose();
}
void GtkCompositor::RegisterServices(ServiceManager& manager) {
  manager.RegisterService<PlatformOverlayService>(
      std::make_shared<OverlayServiceGtk>(shared_from_this()));
  manager.RegisterService<PresenterService>(
      std::make_shared<PresenterServiceGtk>());
}
bool GtkCompositor::Queue(const std::shared_ptr<Request>& request) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (closing_ && !request->cleanup) return false;
  auto* pending =
      new std::pair<std::weak_ptr<GtkCompositor>, std::shared_ptr<Request>>(
          weak_from_this(), request);
  request->source = g_idle_source_new();
  g_source_set_priority(request->source, G_PRIORITY_DEFAULT);
  g_source_set_callback(
      request->source,
      +[](gpointer data) -> gboolean {
        auto* pending = static_cast<
            std::pair<std::weak_ptr<GtkCompositor>, std::shared_ptr<Request>>*>(
            data);
        if (auto host = pending->first.lock()) host->Execute(pending->second);
        return G_SOURCE_REMOVE;
      },
      pending,
      +[](gpointer data) {
        delete static_cast<
            std::pair<std::weak_ptr<GtkCompositor>, std::shared_ptr<Request>>*>(
            data);
      });
  requests_.push_back(request);
  g_source_attach(request->source, g_main_context_default());
  return true;
}
void GtkCompositor::Execute(const std::shared_ptr<Request>& request) {
  bool run;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find(requests_.begin(), requests_.end(), request);
    if (it == requests_.end()) return;
    requests_.erase(it);
    run = !closing_ || request->cleanup;
  }
  if (run) request->fn();
  request->fn = nullptr;
  request->completed.set_value(run);
  g_source_destroy(request->source);
  g_source_unref(request->source);
  request->source = nullptr;
}
bool GtkCompositor::RunOnUI(std::function<void()> fn) {
  if (std::this_thread::get_id() == ui_thread_) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (closing_) return false;
    }
    fn();
    return true;
  }
  auto request = std::make_shared<Request>();
  request->fn = std::move(fn);
  auto future = request->completed.get_future();
  if (!Queue(request)) return false;
  return future.get();
}
void GtkCompositor::PostCleanup(std::function<void()> fn) {
  if (std::this_thread::get_id() == ui_thread_) {
    fn();
    return;
  }
  auto request = std::make_shared<Request>();
  request->cleanup = true;
  request->fn = std::move(fn);
  Queue(request);
}
void GtkCompositor::PauseCreation() {
  std::vector<std::shared_ptr<Request>> pending;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    closing_ = true;
    pending = requests_;
  }
  for (auto& request : pending) Execute(request);
}
void GtkCompositor::ResumeCreation() {
  std::lock_guard<std::mutex> lock(mutex_);
  closing_ = false;
}
void GtkCompositor::BeginClose() {
  PauseCreation();
  hit_test_ = nullptr;
  pointer_dispatch_ = nullptr;
}
void GtkCompositor::DrainCleanup() {
  std::vector<std::shared_ptr<Request>> pending;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& request : requests_)
      if (request->cleanup) pending.push_back(request);
  }
  for (auto& request : pending) Execute(request);
}
void GtkCompositor::FinishClose() { BeginClose(); }
bool GtkCompositor::HitTest(double x, double y) const {
  return hit_test_ && hit_test_(x, y);
}
void GtkCompositor::SetPointerDispatch(
    std::function<void(lynx_pointer_event_t*)> dispatch) {
  pointer_dispatch_ = std::move(dispatch);
}
void GtkCompositor::SendPointer(lynx_pointer_event_t* event, double x,
                                double y) {
  if (!pointer_dispatch_) return;
  auto scale = primary_->DeviceScale();
  event->x += x * scale;
  event->y += y * scale;
  if (event->phase == kLynxPointerPhaseDown) {
    gtk_widget_grab_focus(primary_->widget());
  }
  pointer_dispatch_(event);
}
}  // namespace clay
