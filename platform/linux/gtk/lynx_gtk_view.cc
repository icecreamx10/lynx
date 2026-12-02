// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <atomic>
#include <thread>
#include <utility>
#include <vector>

#include "base/include/string/string_utils.h"
#include "clay/shell/platform/linux/gtk/clay_gtk_surface.h"
#include "clay/shell/platform/linux/gtk/clay_gtk_compositor.h"
#include "platform/embedder/lynx_view_priv.h"
#include "platform/embedder/frame_timing_listener_impl.h"
#include "clay/shell/common/services/instrumentation_service.h"
#include "platform/embedder/public/lynx_load_meta.h"
#include "platform/embedder/windowless/lynx_ui_renderer_windowless.h"
#include "platform/linux/gtk/gtk_drag_drop.h"
#include "platform/linux/gtk/gtk_keyboard_bridge.h"
#include "platform/linux/gtk/gtk_cursor.h"
#include "platform/linux/gtk/gtk_pointer_bridge.h"
#include "platform/linux/gtk/gtk_text_input.h"
#if defined(ENABLE_ACCESSIBILITY)
#include "platform/linux/gtk/gtk_semantics_tree.h"
#include "platform/linux/gtk/gtk_semantics_mirror.h"
#include "platform/linux/gtk/gtk_accessibility_monitor.h"
#endif
#include "platform/linux/gtk/lynx_gtk_view.h"
#include "platform/linux/gtk/lynx_gtk_native_plane.h"
#include "platform/linux/gtk/lynx_gtk_view_capi.h"
namespace lynx::gtk {
namespace {
std::mutex init_mutex;
std::thread::id ui_thread;
std::atomic<bool> initialized{false};
void Post(uint64_t delay_ns, std::function<void()> fn) {
  auto* source = g_timeout_source_new(static_cast<guint>(std::min<uint64_t>(
      delay_ns / 1000000 + (delay_ns % 1000000 != 0), G_MAXUINT)));
  auto* task = new std::function<void()>(std::move(fn));
  g_source_set_callback(
      source,
      +[](gpointer data) -> gboolean {
        (*static_cast<std::function<void()>*>(data))();
        return G_SOURCE_REMOVE;
      },
      task,
      +[](gpointer data) { delete static_cast<std::function<void()>*>(data); });
  g_source_attach(source, g_main_context_default());
  g_source_unref(source);
}
}  // namespace
bool View::InitializeTaskRunner() {
  if (const char* error = gtk_check_version(4, LYNX_GTK_REQUIRED_MINOR, 0)) {
    g_printerr("GTK4 host runtime is unsupported: %s\n", error);
    return false;
  }
  std::lock_guard<std::mutex> lock(init_mutex);
  if (initialized.load(std::memory_order_acquire)) {
    return std::this_thread::get_id() == ui_thread;
  }
  ui_thread = std::this_thread::get_id();
  lynx_windowless_ui_task_runner_config_t config{};
  config.struct_size = sizeof(config);
  config.runs_on_current_thread_callback = +[](void*) {
    return initialized.load(std::memory_order_acquire) &&
           std::this_thread::get_id() == ui_thread;
  };
  config.post_task_callback = +[](lynx_task_t task, uint64_t target, void*) {
    uint64_t now = static_cast<uint64_t>(g_get_monotonic_time()) * 1000;
    Post(target > now ? target - now : 0,
         [task] { lynx_windowless_run_ui_task(task); });
  };
  const bool ok = lynx_windowless_set_global_ui_task_runner(&config);
  initialized.store(ok, std::memory_order_release);
  return ok;
}
class View::Renderer : public pub::LynxWindowlessRenderer {
 public:
  Renderer(GtkWidget* parent, bool gl)
      : LynxWindowlessRenderer(kRendererTypeSoftware) {
    // The render surface and platform child widgets share the same origin.
    // Keep the fixed overlay out of measurement so native children cannot
    // enlarge the viewport. Empty parts of GtkFixed do not consume input.
    container_ = gtk_overlay_new();
    g_object_ref_sink(container_);
    gtk_widget_set_hexpand(container_, true);
    gtk_widget_set_vexpand(container_, true);
    native_children_ = CreateNativePlane();
    gtk_widget_set_overflow(native_children_, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_hexpand(native_children_, true);
    gtk_widget_set_vexpand(native_children_, true);
    surface = std::make_shared<clay::GtkSurface>(gl);
    gtk_overlay_set_child(GTK_OVERLAY(container_), surface->widget());
    gtk_overlay_add_overlay(GTK_OVERLAY(container_), native_children_);
#if defined(ENABLE_ACCESSIBILITY)
    semantics_plane_ = gtk_fixed_new();
    gtk_widget_set_can_target(semantics_plane_, false);
    gtk_widget_set_hexpand(semantics_plane_, true);
    gtk_widget_set_vexpand(semantics_plane_, true);
    gtk_overlay_add_overlay(GTK_OVERLAY(container_), semantics_plane_);
    semantics_mirror_ = std::make_unique<SemanticsMirror>(semantics_plane_, [this] {
      auto* root = gtk_widget_get_root(surface->widget());
      return root && GTK_IS_WINDOW(root) && gtk_window_is_active(GTK_WINDOW(root)) &&
          gtk_widget_has_focus(surface->widget());
    });
#endif
    gtk_box_append(GTK_BOX(parent), container_);
    clipboard_cancel_ = g_cancellable_new();
    press_controller_ = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(press_controller_, GTK_PHASE_CAPTURE);
    g_signal_connect(press_controller_, "event",
        G_CALLBACK(+[](GtkEventControllerLegacy*, GdkEvent* event, gpointer data) -> gboolean {
          auto* self = static_cast<Renderer*>(data);
          const auto type = gdk_event_get_event_type(event);
          if ((type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE) &&
              gdk_button_event_get_button(event) == GDK_BUTTON_PRIMARY) {
            g_clear_pointer(&self->move_press_, gdk_event_unref);
            if (type == GDK_BUTTON_PRESS)
              self->move_press_ = gdk_event_ref(event);
          }
          return GDK_EVENT_PROPAGATE;
        }), this);
    gtk_widget_add_controller(container_, press_controller_);
    g_signal_connect(container_, "unmap", G_CALLBACK(+[](GtkWidget*, gpointer data) {
      auto* self = static_cast<Renderer*>(data);
      g_clear_pointer(&self->move_press_, gdk_event_unref);
    }), this);

    if (gl && gtk_widget_get_native(parent))
      gtk_widget_realize(surface->widget());
    if (gl && gtk_widget_get_realized(surface->widget()) &&
        surface->InitializeGL())
      type_ = kRendererTypeGLDirect;
    else if (gl) {
      gtk_overlay_set_child(GTK_OVERLAY(container_), nullptr);
      surface.reset();
      surface = std::make_shared<clay::GtkSurface>(false);
      gtk_overlay_set_child(GTK_OVERLAY(container_), surface->widget());
      g_printerr("GTK4 GL unavailable; software fallback\n");
    }
    pointer_ = std::make_unique<PointerBridge>(
        surface->widget(), [this] { return surface->DeviceScale(); },
        [this](lynx_pointer_event_t* event) {
          if (g_getenv("LYNX_GTK_INPUT_TRACE"))
            g_print("GTK4_POINTER %d %d %d %.2f %.2f %ld %.2f %.2f\n",
                    event->device_kind, event->device, event->phase, event->x,
                    event->y, event->buttons, event->scroll_delta_x,
                    event->scroll_delta_y);
          SendPointerEvent(event);
        },
        [this](GdkModifierType state) {
          if (keyboard_) keyboard_->ObservePointerModifiers(state);
        });
    keyboard_ = std::make_unique<KeyboardBridge>(
        surface->widget(), [this](lynx_key_event_t* event) {
          if (g_getenv("LYNX_GTK_INPUT_TRACE") &&
              (!text_input_ || !text_input_->IsPassword()))
            g_print("GTK4_KEY %d %lx %lx %d\n", event->type, event->physical,
                    event->logical, event->synthesized);
          SendKeyEvent(event);
        });
    clipboard_focus_ = gtk_event_controller_focus_new();
    g_signal_connect(clipboard_focus_, "leave",
        G_CALLBACK(+[](GtkEventControllerFocus*, gpointer data) {
          auto* self = static_cast<Renderer*>(data);
          g_clear_pointer(&self->move_press_, gdk_event_unref);
          // Reject a pending transfer even if focus returns before it finishes.
          g_cancellable_cancel(self->clipboard_cancel_);
          g_clear_object(&self->clipboard_cancel_);
          self->clipboard_cancel_ = g_cancellable_new();
        }), this);
    gtk_widget_add_controller(surface->widget(), clipboard_focus_);

  }
  void ShutdownInput() {
    if (keyboard_) {
      keyboard_->SetIMContext(nullptr);
      keyboard_.reset();
    }
    text_input_.reset();
    pointer_.reset();
  }
  ~Renderer() override {
    // Engine/raster work has joined before the adapter drops this renderer.
    {
      std::vector<GSource*> remaining;
      {
        std::lock_guard<std::mutex> lock(sources_mutex_);
        remaining.swap(sources_);
      }
      for (auto* source : remaining) {
        g_source_destroy(source);
        g_source_unref(source);
      }
    }
    if (press_controller_) {
      g_signal_handlers_disconnect_by_data(press_controller_, this);
      gtk_widget_remove_controller(container_, press_controller_);
      press_controller_ = nullptr;
    }
    if (clipboard_focus_) {
      g_signal_handlers_disconnect_by_data(clipboard_focus_, this);
      gtk_widget_remove_controller(surface->widget(), clipboard_focus_);
      clipboard_focus_ = nullptr;
    }
    g_cancellable_cancel(clipboard_cancel_);
    g_clear_object(&clipboard_cancel_);
    g_clear_pointer(&move_press_, gdk_event_unref);
    g_signal_handlers_disconnect_by_data(container_, this);
#if defined(ENABLE_ACCESSIBILITY)
    semantics_mirror_.reset();
#endif
    ShutdownInput();
    if (auto* parent = gtk_widget_get_parent(container_))
      gtk_box_remove(GTK_BOX(parent), container_);
    gtk_overlay_set_child(GTK_OVERLAY(container_), nullptr);
    g_object_unref(container_);
  }
#if defined(ENABLE_ACCESSIBILITY)
  void UpdateSemantics(uint64_t generation,
                       const clay::SemanticsUpdateNodes& nodes) {
    if (semantics_retired_ || generation != semantics_generation_) return;
    if (!semantics_.Apply(nodes)) {
      g_warning("GTK semantic batch has invalid topology");
      return;
    }
    semantics_mirror_->Sync(semantics_, generation);
  }
  void ResetSemantics(uint64_t generation) {
    if (semantics_retired_) return;
    semantics_mirror_->Reset();
    semantics_.Reset();
    semantics_generation_ = generation;
  }
  struct SelectionFocus {
    GWeakRef root, widget;
    explicit SelectionFocus(GtkWidget* surface) {
      auto* current = gtk_widget_get_root(surface);
      g_weak_ref_init(&root, current);
      g_weak_ref_init(&widget, current ? gtk_root_get_focus(current) : nullptr);
    }
    ~SelectionFocus() { g_weak_ref_clear(&root); g_weak_ref_clear(&widget); }
  };
  void FocusAcceptedSelection(uint64_t generation, int id, uint64_t identity,
                              const std::shared_ptr<SelectionFocus>& origin) {
    const auto* node = semantics_.Find(id);
    if (semantics_retired_ || generation != semantics_generation_ || !node ||
        node->data.gtk_identity != identity || !node->data.gtk_text.input ||
        !node->data.gtk_metadata.focusable || node->data.gtk_metadata.disabled)
      return;
    auto* old_root = g_weak_ref_get(&origin->root);
    auto* old_focus = g_weak_ref_get(&origin->widget);
    auto* current = gtk_widget_get_root(surface->widget());
    // A validated source request focuses the real input surface, including
    // when Clay already considers that leaf focused. Never activate a window
    // or override a newer native focus choice while its async ACK is pending.
    if (current && G_OBJECT(current) == old_root && GTK_IS_WINDOW(current) &&
        gtk_window_is_active(GTK_WINDOW(current)) &&
        gtk_widget_get_mapped(surface->widget()) &&
        G_OBJECT(gtk_root_get_focus(current)) == old_focus)
      gtk_widget_grab_focus(surface->widget());
    if (old_focus) g_object_unref(old_focus);
    if (old_root) g_object_unref(old_root);
  }
  struct TextRequest { uint64_t generation; int id; uint64_t identity, revision; int base, extent; };
  std::optional<TextRequest> last_text_request_;
  struct SemanticsRequest { uint64_t generation; int id; uint64_t identity; int action; };
  std::optional<SemanticsRequest> first_semantics_request_, last_semantics_request_;
  GtkWidget* semantics_plane_ = nullptr;
  std::unique_ptr<SemanticsMirror> semantics_mirror_;
  SemanticsTree<clay::SemanticsUpdateNode> semantics_;
  bool semantics_retired_ = false;
  uint64_t semantics_generation_ = 0;
#endif
  // Clipboard ownership and completion stay on the GTK platform thread. No
  // nested event loop can re-enter or destroy an EditableView during paste.
  void SetClipboardData(const char* text) override {
    gdk_clipboard_set_text(gtk_widget_get_clipboard(container_), text ? text : "");
  }
  void ReadClipboard(std::function<void(std::u16string)> callback) {
    struct Request {
      std::weak_ptr<pub::LynxWindowlessRenderer> renderer;
      std::function<void(std::u16string)> complete;
    };
    auto* request = new Request{weak_from_this(), std::move(callback)};
    gdk_clipboard_read_text_async(gtk_widget_get_clipboard(container_),
        clipboard_cancel_, +[](GObject* source, GAsyncResult* result, gpointer data) {
          std::unique_ptr<Request> request(static_cast<Request*>(data));
          GError* error = nullptr;
          gchar* text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, &error);
          std::u16string value;
          if (auto base = request->renderer.lock()) {
            auto self = std::static_pointer_cast<Renderer>(base);
            auto* root = gtk_widget_get_root(self->container_);
            if (g_getenv("LYNX_GTK_INPUT_TRACE"))
              g_print("GTK4_CLIPBOARD_RESULT bytes=%zu focused=%d active=%d error=%d\n",
                      text ? strlen(text) : 0,
                      gtk_widget_has_focus(self->surface->widget()),
                      GTK_IS_WINDOW(root) && gtk_window_is_active(GTK_WINDOW(root)),
                      error != nullptr);
            if (!error && text && gtk_widget_has_focus(self->surface->widget()) &&
                GTK_IS_WINDOW(root) && gtk_window_is_active(GTK_WINDOW(root))) {
              value = lynx::base::U8StringToU16(text);
            }
          }
          g_clear_error(&error);
          g_free(text);
          request->complete(std::move(value));
        }, request);
  }
  void BeginWindowMove() {
    if (!move_press_ || !gtk_widget_get_mapped(container_)) return;
    auto* native = gtk_widget_get_native(container_);
    auto* window = native ? gtk_native_get_surface(native) : nullptr;
    auto* device = gdk_event_get_device(move_press_);
    double x = 0, y = 0;
    if (!GDK_IS_TOPLEVEL(window) || !device ||
        gdk_event_get_surface(move_press_) != window ||
        !gdk_event_get_position(move_press_, &x, &y)) return;
    // The original press carries the Wayland serial authorizing this move.
    auto* press = std::exchange(move_press_, nullptr);
    gdk_toplevel_begin_move(GDK_TOPLEVEL(window), device, GDK_BUTTON_PRIMARY,
                           x, y, gdk_event_get_time(press));
    gdk_event_unref(press);
  }
  bool OnGLMakeCurrent() override { return surface->MakeCurrent(); }
  void ActivateSystemCursor(lynx_cursor_type_e type, const char*) override {
    gtk_widget_set_cursor_from_name(container_, CursorName(type));
    if (g_getenv("LYNX_GTK_CURSOR_TRACE")) {
      auto* cursor = gtk_widget_get_cursor(container_);
      g_print("GTK4_CURSOR %s\n", cursor ? gdk_cursor_get_name(cursor) : "default");
    }
  }
  void ShowTextInput(bool show) override {
    if (text_input_) text_input_->Show(show);
  }
  void UpdateCaretPosition(float x, float y, float width,
                           float height) override {
    if (text_input_) text_input_->Caret(x, y, width, height);
  }
  bool OnGLClearCurrent() override { return surface->ClearCurrent(); }
  uint32_t OnGLCreateFBO(int width, int height) override {
    return surface->CreateFBO(width, height);
  }
  bool OnGLPresent() override { return surface->PresentGL(); }
  void* OnGLProcResolver(const char* name) override {
    return clay::GtkSurface::ResolveGLProc(name);
  }
  bool OnSoftwarePresent(const void* allocation, size_t stride,
                         size_t height) override {
    return surface->PresentSoftware(allocation, stride, height);
  }
  void OnPostTask(lynx_task_t task, uint64_t delay) override {
    auto* source = g_timeout_source_new(static_cast<guint>(std::min<uint64_t>(
        delay / 1000000 + (delay % 1000000 != 0), G_MAXUINT)));
    auto* callback =
        new std::function<void()>([weak = weak_from_this(), source, task] {
          if (auto base = weak.lock()) {
            auto self = std::static_pointer_cast<Renderer>(base);
            {
              std::lock_guard<std::mutex> lock(self->sources_mutex_);
              auto& sources = self->sources_;
              auto it = std::find(sources.begin(), sources.end(), source);
              if (it != sources.end()) {
                sources.erase(it);
                g_source_unref(source);
              }
            }
            self->RunTask(task);
          }
        });
    g_source_set_callback(
        source,
        +[](gpointer data) -> gboolean {
          (*static_cast<std::function<void()>*>(data))();
          return G_SOURCE_REMOVE;
        },
        callback,
        +[](gpointer data) {
          delete static_cast<std::function<void()>*>(data);
        });
    std::lock_guard<std::mutex> lock(sources_mutex_);
    sources_.push_back(source);
    g_source_attach(source, g_main_context_default());
  }
  bool gl() const { return type_ == kRendererTypeGLDirect; }
  GtkWidget* container_ = nullptr;
  GtkWidget* native_children_ = nullptr;
  std::shared_ptr<clay::GtkSurface> surface;
  std::unique_ptr<PointerBridge> pointer_;
  std::unique_ptr<KeyboardBridge> keyboard_;
  std::unique_ptr<TextInput> text_input_;
  GtkEventController* press_controller_ = nullptr;
  GtkEventController* clipboard_focus_ = nullptr;
  GCancellable* clipboard_cancel_ = nullptr;
  GdkEvent* move_press_ = nullptr;
  std::mutex sources_mutex_;
  std::vector<GSource*> sources_;
};
}  // namespace lynx::gtk

namespace lynx::embedder {
// Reuse the host-driven Clay engine, while owning the GTK presentation and
// keeping its lifetime longer than the engine. No headless build mode required.
class LynxUIRendererGtk final : public LynxUIRenderer {
 public:
  explicit LynxUIRendererGtk(lynx_view_builder_t* builder)
      : LynxUIRenderer(builder) {
    renderer_ = std::make_shared<gtk::View::Renderer>(
        static_cast<GtkWidget*>(builder->parent), builder->gtk_use_gl);
    renderer_->InitIfNeeded();
    auto previous = builder->windowless_renderer;
    lynx_view_builder_set_windowless_renderer(builder, renderer_->Impl());
    overlay_plane_ = gtk::CreateNativePlane();
    gtk_widget_set_overflow(overlay_plane_, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_hexpand(overlay_plane_, true);
    gtk_widget_set_vexpand(overlay_plane_, true);
    gtk_overlay_add_overlay(GTK_OVERLAY(renderer_->container_), overlay_plane_);
    compositor_ = std::make_shared<clay::GtkCompositor>(
        overlay_plane_, renderer_->surface, renderer_->gl());
    engine_ = std::make_unique<LynxUIRendererWindowless>(
        builder, [compositor = compositor_, listener = frame_timing_listener_](clay::ServiceManager& manager) {
          compositor->RegisterServices(manager);
          clay::Puppet<clay::Owner::kPlatform, clay::InstrumentationService> service =
              manager.GetService<clay::InstrumentationService>();
          service.Act(
              [listener](auto& service) { service.AddFrameTimingListener(listener); });
        });
    compositor_->SetHitTest([this](double x, double y) {
      return engine_ && engine_->OverlayAcceptsInput(x, y);
    });
    compositor_->SetPointerDispatch([renderer = renderer_](lynx_pointer_event_t* event) {
      renderer->SendPointerEvent(event);
    });
    builder->windowless_renderer = std::move(previous);
    renderer_->text_input_ = std::make_unique<gtk::TextInput>(
        widget(),
        [this](int client, const std::string& text, int base, int extent,
               int composing_base, int composing_extent) {
          const bool password = renderer_->text_input_->IsPassword();
          const bool accepted = engine_->UpdateGtkEditingState(
              client, text, base, extent, composing_base, composing_extent);
          if (accepted && g_getenv("LYNX_GTK_INPUT_TRACE")) {
            char* hash = password
                             ? nullptr
                             : g_compute_checksum_for_data(
                                   G_CHECKSUM_SHA256,
                                   reinterpret_cast<const guchar*>(text.data()),
                                   text.size());
            g_print(
                "GTK4_EDIT client=%d selection=%d,%d composing=%d,%d bytes=%zu "
                "hash=%s\n",
                client, base, extent, composing_base, composing_extent,
                text.size(), hash ? hash : "private");
            g_free(hash);
          }
          return accepted;
        },
        [this](GtkIMContext* context) {
          renderer_->keyboard_->SetIMContext(context);
        });
    auto* input = renderer_->text_input_.get();
    clay::GtkHostCallbacks input_callbacks;
    input_callbacks.move_window = [renderer = std::weak_ptr<gtk::View::Renderer>(renderer_)] {
      if (auto host = renderer.lock()) host->BeginWindowMove();
    };
    input_callbacks.read_clipboard =
        [renderer = std::weak_ptr<gtk::View::Renderer>(renderer_)](
            std::function<void(std::u16string)> callback) {
          if (auto host = renderer.lock()) host->ReadClipboard(std::move(callback));
          else callback({});
        };

    input_callbacks.set_client = [input](int client, const char* action,
                                         const char* type) {
      input->SetClient(client, action, type);
      if (g_getenv("LYNX_GTK_INPUT_TRACE"))
        g_print("GTK4_INPUT_CLIENT %d %s\n", client, type ? type : "");
    };
    input_callbacks.clear_client = [input] { input->ClearClient(); };
    input_callbacks.set_state =
        [input](uint64_t base, uint64_t composing_extent,
                const std::string& affinity, const std::string& text,
                bool directional, uint64_t extent, uint64_t composing_base) {
          input->SetState(base, composing_extent, affinity, text, directional,
                          extent, composing_base);
        };
#if defined(ENABLE_ACCESSIBILITY)
    input_callbacks.update_semantics =
        [host = std::weak_ptr<gtk::View::Renderer>(renderer_)](
            uint64_t generation, const clay::SemanticsUpdateNodes& nodes) {
          if (auto renderer = host.lock()) renderer->UpdateSemantics(generation, nodes);
        };
    input_callbacks.reset_semantics =
        [host = std::weak_ptr<gtk::View::Renderer>(renderer_)](uint64_t generation) {
          if (auto renderer = host.lock()) renderer->ResetSemantics(generation);
        };
#endif
#if defined(ENABLE_ACCESSIBILITY)
    renderer_->semantics_mirror_->SetEditDispatcher(
        [this](uint64_t generation,int id,uint64_t identity,uint64_t revision,std::vector<clay::GtkSemanticsTextEdit> edits,std::function<void(uint64_t)> complete) {
          if(engine_)engine_->DispatchGtkTextEdits(generation,id,identity,revision,std::move(edits),std::move(complete));
          else complete(revision);
        });
    renderer_->semantics_mirror_->SetTextDispatcher(
        [this](uint64_t generation, int id, uint64_t identity, uint64_t revision, int base, int extent, gtk::SemanticTextData::SelectionComplete complete) {
          if (g_getenv("LYNX_GTK_TEST_LIFETIME_GATE"))
            renderer_->last_text_request_ = gtk::View::Renderer::TextRequest{generation, id, identity, revision, base, extent};
          if (engine_) {
            auto origin = std::make_shared<gtk::View::Renderer::SelectionFocus>(renderer_->surface->widget());
            engine_->DispatchGtkTextSelection(generation, id, identity, revision, base, extent,
                [host = std::weak_ptr<gtk::View::Renderer>(renderer_), origin,
                 generation, id, identity, complete = std::move(complete)](bool accepted, uint64_t current_revision) mutable {
                  if (accepted)
                    if (auto renderer = host.lock())
                      renderer->FocusAcceptedSelection(generation, id, identity, origin);
                  if (complete) complete(accepted, current_revision);
                });
          } else if (complete) complete(false, revision);
        });
    renderer_->semantics_mirror_->SetActionDispatcher(
        [this](uint64_t generation, int id, uint64_t identity, int action) {
          if (g_getenv("LYNX_GTK_TEST_LIFETIME_GATE")) {
            gtk::View::Renderer::SemanticsRequest request{generation, id, identity, action};
            if (!renderer_->first_semantics_request_) renderer_->first_semantics_request_ = request;
            renderer_->last_semantics_request_ = request;
          }
          if (engine_) engine_->DispatchGtkSemanticsAction(generation, id, identity, action);
        });
#endif
    engine_->SetGtkHostCallbacks(std::move(input_callbacks));
#if defined(ENABLE_ACCESSIBILITY)
    if (g_getenv("LYNX_GTK_ENABLE_SEMANTICS")) {
      engine_->SetGtkSemanticsEnabled(true);
    } else {
      accessibility_ = std::make_unique<gtk::AccessibilityMonitor>([this](bool enabled) {
        if (engine_) engine_->SetGtkSemanticsEnabled(enabled);
      });
    }
#endif

    drop_ = std::make_unique<gtk::DragDrop>(
        renderer_->container_, [this] { return renderer_->surface->DeviceScale(); },
        [this](double x, double y) { engine_->DragEnterAndOver(x, y); },
        [this] { engine_->DragLeave(); },
        [this](double x, double y) { return engine_->CaptureDropTarget(x, y); },
        [this](double x, double y, bool files, std::string text,
               gtk::DragDrop::Files metadata, gtk::DragDrop::Guard target_guard) {
          engine_->DragDrop(x, y, files, std::move(text), std::move(metadata),
                            std::move(target_guard));
        });
    renderer_->surface->SetRecoveryCallback(
        [this] { return RecreateGLContext(); });
  }
  ~LynxUIRendererGtk() override {
    OnViewReleased();
    compositor_->BeginClose();  // Cancel creation requests before joining.
    engine_.reset();  // Join raster work before GTK resources are released.
    compositor_->FinishClose();  // Drain raster-posted GTK destruction.
    compositor_.reset();
  }
  void AddClient(LynxViewClients* client) override {
    frame_timing_listener_->AddClient(client);
  }
  void OnViewReleased() override {
    frame_timing_listener_->RemoveAllClients();
    // Remove the released view from GTK now; keep its native resources alive
    // until the runtime detach fence can post final disposal back to UI.
    view_ = nullptr;
    DisconnectSurfaceSignals();
    if (viewport_idle_) {
      g_source_remove(viewport_idle_);
      viewport_idle_ = 0;
    }
    g_signal_handlers_disconnect_by_data(widget(), this);
#if defined(ENABLE_ACCESSIBILITY)
    accessibility_.reset();
    renderer_->semantics_mirror_->SetActionDispatcher({});
    renderer_->semantics_mirror_->SetTextDispatcher({});
    renderer_->semantics_mirror_->SetEditDispatcher({});
    renderer_->semantics_retired_ = true;
    renderer_->semantics_.Reset();
    renderer_->semantics_mirror_->Reset();
#endif
    renderer_->surface->SetRecoveryCallback(nullptr);
    renderer_->ShutdownInput();
    drop_.reset();
    engine_->SetGtkHostCallbacks({});
    Detach();
  }
  bool WaitForRuntimeDetach(
      const fml::RefPtr<fml::TaskRunner>& runner) override {
    if (!runner || runner->RunsTasksOnCurrentThread()) return true;
    auto done = std::make_shared<std::atomic<bool>>(false);
    runner->PostTask([done]() {
      done->store(true, std::memory_order_release);
      g_main_context_wakeup(g_main_context_default());
    });
    // Bound the wait so a terminated/stalled runner cannot hang shutdown.
    const gint64 deadline_us = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    guint watchdog = g_timeout_add(
        50,
        +[](gpointer) -> gboolean {
          g_main_context_wakeup(g_main_context_default());
          return G_SOURCE_CONTINUE;
        },
        nullptr);
    while (!done->load(std::memory_order_acquire) &&
           g_get_monotonic_time() < deadline_us) {
      g_main_context_iteration(g_main_context_default(), TRUE);
    }
    g_source_remove(watchdog);
    return done->load(std::memory_order_acquire);
  }
  void OnViewCreated(lynx_view_t* view) override {
    view_ = view;
    if (GTK_IS_GL_AREA(widget())) {
      g_signal_connect(widget(), "resize",
                       G_CALLBACK(+[](GtkGLArea*, gint, gint, gpointer data) {
                         static_cast<LynxUIRendererGtk*>(data)->ScheduleViewportUpdate();
                       }),
                       this);
    }
    g_signal_connect(widget(), "notify::scale-factor",
                     G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                       static_cast<LynxUIRendererGtk*>(data)->ScheduleViewportUpdate();
                     }),
                     this);
    g_signal_connect(widget(), "map",
                     G_CALLBACK(+[](GtkWidget*, gpointer data) {
                       auto* self = static_cast<LynxUIRendererGtk*>(data);
                       self->ConnectSurfaceSignals();
                       self->Visibility(true);
                       self->ScheduleViewportUpdate();
                     }),
                     this);
    g_signal_connect(widget(), "unmap",
                     G_CALLBACK(+[](GtkWidget*, gpointer data) {
                       auto* self = static_cast<LynxUIRendererGtk*>(data);
                       self->DisconnectSurfaceSignals();
                       self->Visibility(false);
                     }),
                     this);
    if (gtk_widget_get_mapped(widget())) {
      ConnectSurfaceSignals();
    }
    Visibility(gtk_widget_get_mapped(widget()));
    ScheduleViewportUpdate();
  }
  GtkWidget* widget() const { return renderer_->surface->widget(); }
  std::shared_ptr<gtk::View::Renderer> renderer() const { return renderer_; }
  bool RecreateGLContext() {
#ifdef ENABLE_SKITY
    if (!renderer_->gl() || !gtk_widget_get_realized(widget())) return false;
    compositor_->PauseCreation();
    if (!engine_->SuspendGLSurface()) {
      compositor_->ResumeCreation();
      return false;
    }
    compositor_->DrainCleanup();
    if (!renderer_->surface->RecreateGL()) return false;
    compositor_->ResumeCreation();
    return engine_->ResumeGLSurface();
#else
    return false;
#endif
  }
#if defined(ENABLE_ACCESSIBILITY)
  void SetSemanticsEnabledForTesting(bool enabled) {
    engine_->SetGtkSemanticsEnabled(enabled);
  }
  bool ReplayTextSelectionForTesting() {
    if (!renderer_->last_text_request_ || !g_getenv("LYNX_GTK_TEST_LIFETIME_GATE")) return false;
    const auto request = *renderer_->last_text_request_;
    engine_->DispatchGtkTextSelection(request.generation, request.id, request.identity,
                                      request.revision, request.base, request.extent);
    return true;
  }
  bool ReplaySemanticsActionForTesting(bool stale_identity) {
    if (!renderer_->last_semantics_request_ || !g_getenv("LYNX_GTK_TEST_LIFETIME_GATE")) return false;
    auto request = *renderer_->last_semantics_request_;
    if (stale_identity) request.identity = renderer_->first_semantics_request_->identity;
    engine_->DispatchGtkSemanticsAction(request.generation, request.id, request.identity, request.action);
    return true;
  }
#endif
  bool InjectGLFailureForTesting() {
#ifdef ENABLE_SKITY
    if (!renderer_->gl()) return false;
    renderer_->surface->InjectGLFailureForTesting();
    engine_->RequestPaint();
    return true;
#else
    return false;
#endif
  }
  bool Attach(GtkWidget* parent) {
    if (!GTK_IS_BOX(parent)) return false;
    auto* old = gtk_widget_get_parent(renderer_->container_);
    if (old == parent) return true;
    // Shared textures cannot cross GDK displays. Reject before mutating parent.
    if (gtk_widget_get_display(parent) != gtk_widget_get_display(widget()))
      return false;
    if (old) gtk_box_remove(GTK_BOX(old), renderer_->container_);
    gtk_box_append(GTK_BOX(parent), renderer_->container_);
    return true;
  }
  bool Detach() {
    if (auto* parent = gtk_widget_get_parent(renderer_->container_))
      gtk_box_remove(GTK_BOX(parent), renderer_->container_);
    return true;
  }
  void SetParent(NativeWindow parent) override {
    if (parent)
      Attach(static_cast<GtkWidget*>(parent));
    else
      Detach();
  }
  // Linux native views receive a GtkFixed hosting plane, in logical pixels.
  NativeWindow GetNativeWindow() override { return renderer_->native_children_; }
  void SetPixelRatio(float ratio) override {
    pixel_ratio_ = ratio;
    engine_->SetPixelRatio(ratio);
  }
  void SetFrame(float x, float y, float width, float height) override {
    LynxUIRenderer::SetFrame(x, y, width, height);
    engine_->SetFrame(x, y, width, height);
  }
  void Reset() override {
    if (drop_) drop_->Reset();
    engine_->Reset();
  }
  void OnEnterForeground() override {
    foreground_ = true;
    engine_->OnEnterForeground();
  }
  void OnEnterBackground() override {
    foreground_ = false;
    engine_->OnEnterBackground();
  }
  void RegisterIMEHandler(void* handler, void* opaque) override {
    engine_->RegisterIMEHandler(handler, opaque);
  }
  void RegisterNativeView(const char* name, lynx_native_view_creator creator,
                          void* opaque) override {
    engine_->RegisterNativeView(name, creator, opaque);
  }
  tasm::UIDelegate* GetUIDelegate() override {
    return engine_->GetUIDelegate();
  }

 private:
  void ConnectSurfaceSignals() {
    auto* native = gtk_widget_get_native(widget());
    auto* surface = native ? gtk_native_get_surface(native) : nullptr;
    if (surface == observed_surface_) return;
    DisconnectSurfaceSignals();
    if (!surface) return;
    observed_surface_ = GDK_SURFACE(g_object_ref(surface));
    auto on_change = +[](GObject*, GParamSpec*, gpointer data) {
      static_cast<LynxUIRendererGtk*>(data)->ScheduleViewportUpdate();
    };
    g_signal_connect(observed_surface_, "notify::width", G_CALLBACK(on_change),
                     this);
    g_signal_connect(observed_surface_, "notify::height", G_CALLBACK(on_change),
                     this);
#ifdef GDK_VERSION_4_22
#if GDK_VERSION_MIN_REQUIRED >= GDK_VERSION_4_22
    g_signal_connect(observed_surface_, "notify::scale", G_CALLBACK(on_change),
                     this);
#endif
#endif
    // Observe GdkFrameClock::layout (after GTK finishes widget allocation) so
    // non-auto-render GtkGLArea and GtkPicture pick up the freshly allocated
    // widget dimensions without keeping a 60Hz tick callback running when idle.
    if (auto* clock = gdk_surface_get_frame_clock(observed_surface_)) {
      observed_clock_ = GDK_FRAME_CLOCK(g_object_ref(clock));
      g_signal_connect_after(
          observed_clock_, "layout",
          G_CALLBACK(+[](GdkFrameClock*, gpointer data) {
            static_cast<LynxUIRendererGtk*>(data)->ScheduleViewportUpdate();
          }),
          this);
    }
  }
  void DisconnectSurfaceSignals() {
    if (observed_clock_) {
      g_signal_handlers_disconnect_by_data(observed_clock_, this);
      g_clear_object(&observed_clock_);
    }
    if (!observed_surface_) return;
    g_signal_handlers_disconnect_by_data(observed_surface_, this);
    g_clear_object(&observed_surface_);
  }
  void ScheduleViewportUpdate() {
    if (!view_ || viewport_idle_) return;
    viewport_idle_ = g_idle_add_full(
        G_PRIORITY_DEFAULT_IDLE,
        +[](gpointer data) -> gboolean {
          auto* self = static_cast<LynxUIRendererGtk*>(data);
          self->viewport_idle_ = 0;
          self->UpdateViewport();
          return G_SOURCE_REMOVE;
        },
        this, nullptr);
  }
  void Visibility(bool visible) {
    if (foreground_ == visible) return;
    foreground_ = visible;
    if (visible)
      engine_->OnEnterForeground();
    else
      engine_->OnEnterBackground();
  }
  void UpdateViewport() {
    if (!view_) return;
    int w = gtk_widget_get_width(widget()), h = gtk_widget_get_height(widget());
    double scale = renderer_->surface->DeviceScale();
    if (w <= 0 || h <= 0 ||
        (w == last_width_ && h == last_height_ && scale == last_scale_))
      return;
    last_width_ = w;
    last_height_ = h;
    last_scale_ = scale;
    int screen_width = w, screen_height = h;
    if (auto* native = gtk_widget_get_native(widget())) {
      if (auto* monitor = gdk_display_get_monitor_at_surface(
              gtk_widget_get_display(widget()),
              gtk_native_get_surface(native))) {
        GdkRectangle geometry;
        gdk_monitor_get_geometry(monitor, &geometry);
        screen_width = geometry.width;
        screen_height = geometry.height;
      }
    }
    const float screen_w = screen_width, screen_h = screen_height,
                pixel_ratio = scale;
    lynx_view_update_screen_metrics(view_, &screen_w, &screen_h, &pixel_ratio);
    const float zero = 0, width = w, height = h;
    lynx_view_set_frame(view_, &zero, &zero, &width, &height);
  }
  // Members destroy in reverse order: engine must stop before renderer release.
  std::shared_ptr<FrameTimingListenerImpl> frame_timing_listener_ =
      std::make_shared<FrameTimingListenerImpl>();
  std::shared_ptr<gtk::View::Renderer> renderer_;
#if defined(ENABLE_ACCESSIBILITY)
  std::unique_ptr<gtk::AccessibilityMonitor> accessibility_;
#endif
  std::unique_ptr<LynxUIRendererWindowless> engine_;
  std::unique_ptr<gtk::DragDrop> drop_;
  GtkWidget* overlay_plane_ = nullptr;
  std::shared_ptr<clay::GtkCompositor> compositor_;
  lynx_view_t* view_ = nullptr;
  GdkSurface* observed_surface_ = nullptr;
  GdkFrameClock* observed_clock_ = nullptr;
  guint viewport_idle_ = 0;
  int last_width_ = 0, last_height_ = 0;
  double last_scale_ = 0;
  bool foreground_ = true;
};
std::unique_ptr<LynxUIRenderer> LynxUIRenderer::CreateWithBuilder(
    lynx_view_builder_t* builder) {
  if (!gtk::View::InitializeTaskRunner() || !GTK_IS_BOX(builder->parent))
    return nullptr;
  return std::make_unique<LynxUIRendererGtk>(builder);
}
}  // namespace lynx::embedder

namespace lynx::gtk {
View::View(GtkWidget* parent, bool gl, pub::LynxView::Builder& builder) {
  g_assert(initialized && std::this_thread::get_id() == ui_thread);
  g_assert(GTK_IS_BOX(parent));
  g_assert(!builder.Impl()->windowless_renderer);
  builder.SetParent(parent);
  builder.Impl()->gtk_use_gl = gl;
  view_ = builder.Build();
  g_assert(view_->Impl());
  renderer_ = static_cast<embedder::LynxUIRendererGtk*>(
                  view_->Impl()->lynx_ui_renderer.get())
                  ->renderer();
}
View::~View() {
  g_assert(std::this_thread::get_id() == ui_thread);
  view_.reset();
  renderer_.reset();
}
bool View::Attach(GtkWidget* parent) {
  g_return_val_if_fail(std::this_thread::get_id() == ui_thread, false);
  return static_cast<embedder::LynxUIRendererGtk*>(
             view_->Impl()->lynx_ui_renderer.get())
      ->Attach(parent);
}
bool View::Detach() {
  g_return_val_if_fail(std::this_thread::get_id() == ui_thread, false);
  return static_cast<embedder::LynxUIRendererGtk*>(
             view_->Impl()->lynx_ui_renderer.get())
      ->Detach();
}
bool View::RecreateGLContext() {
  g_return_val_if_fail(std::this_thread::get_id() == ui_thread, false);
  return static_cast<embedder::LynxUIRendererGtk*>(
             view_->Impl()->lynx_ui_renderer.get())
      ->RecreateGLContext();
}
bool View::InjectGLFailureForTesting() {
  g_return_val_if_fail(std::this_thread::get_id() == ui_thread, false);
  return static_cast<embedder::LynxUIRendererGtk*>(
             view_->Impl()->lynx_ui_renderer.get())
      ->InjectGLFailureForTesting();
}
#if defined(ENABLE_ACCESSIBILITY)
bool View::SetSemanticsEnabledForTesting(bool enabled) {
  if (std::this_thread::get_id() != ui_thread) return false;
  static_cast<embedder::LynxUIRendererGtk*>(view_->Impl()->lynx_ui_renderer.get())
      ->SetSemanticsEnabledForTesting(enabled);
  return true;
}
bool View::ReplayTextSelectionForTesting() {
  if (std::this_thread::get_id() != ui_thread) return false;
  return static_cast<embedder::LynxUIRendererGtk*>(view_->Impl()->lynx_ui_renderer.get())->ReplayTextSelectionForTesting();
}
bool View::ReplaySemanticsActionForTesting(bool stale_identity) {
  if (std::this_thread::get_id() != ui_thread) return false;
  return static_cast<embedder::LynxUIRendererGtk*>(view_->Impl()->lynx_ui_renderer.get())
      ->ReplaySemanticsActionForTesting(stale_identity);
}
#endif
GtkWidget* View::widget() const { return renderer_->surface->widget(); }
bool View::uses_gl() const { return renderer_->gl(); }
bool View::SendPointerEventForTesting(lynx_pointer_event_t* event) {
  if (std::this_thread::get_id() != ui_thread || !event ||
      event->struct_size != sizeof(*event)) return false;
  renderer_->SendPointerEvent(event);
  return true;
}
uint64_t View::FrameCountForTesting() const {
  return renderer_->surface->FrameCountForTesting();
}
}  // namespace lynx::gtk

struct lynx_gtk_view_t {
  lynx_view_t* engine;
};
namespace {
bool OnGtkThread() {
  return lynx::gtk::initialized &&
         std::this_thread::get_id() == lynx::gtk::ui_thread;
}
lynx::embedder::LynxUIRendererGtk* GtkRenderer(lynx_gtk_view_t* view) {
  return static_cast<lynx::embedder::LynxUIRendererGtk*>(
      view->engine->lynx_ui_renderer.get());
}
}  // namespace
LYNX_EXTERN_C bool lynx_gtk_initialize(void) {
  return lynx::gtk::View::InitializeTaskRunner();
}
LYNX_EXTERN_C lynx_gtk_view_t* lynx_gtk_view_create(
    GtkWidget* parent, const lynx_gtk_view_options_t* options) {
  if (!options || options->struct_size != sizeof(*options) ||
      !std::isfinite(options->width) || !std::isfinite(options->height) ||
      options->width <= 0 || options->height <= 0 || !options->icu_data_path ||
      !*options->icu_data_path || !GTK_IS_BOX(parent) ||
      !lynx::gtk::View::InitializeTaskRunner())
    return nullptr;
  auto* builder = lynx_view_builder_create();
  lynx_view_builder_set_parent(builder, parent);
  builder->gtk_use_gl = options->prefer_gl;
  const float zero = 0, scale = gtk_widget_get_scale_factor(parent);
  lynx_view_builder_set_frame(builder, &zero, &zero, &options->width,
                              &options->height);
  lynx_view_builder_set_screen_size(builder, &options->width, &options->height,
                                    &scale);
  lynx_view_builder_set_icu_data_path(builder, options->icu_data_path);
  lynx_view_builder_set_enable_js_runtime(builder, options->enable_js);
  auto* engine = lynx_view_create(builder, nullptr);
  lynx_view_builder_release(builder);
  return engine ? new lynx_gtk_view_t{engine} : nullptr;
}
LYNX_EXTERN_C GtkWidget* lynx_gtk_view_get_widget(lynx_gtk_view_t* view) {
  return view && OnGtkThread() ? GtkRenderer(view)->widget() : nullptr;
}
LYNX_EXTERN_C lynx_view_t* lynx_gtk_view_get_engine(lynx_gtk_view_t* view) {
  return view && OnGtkThread() ? view->engine : nullptr;
}
LYNX_EXTERN_C bool lynx_gtk_view_uses_gl(lynx_gtk_view_t* view) {
  return view && OnGtkThread() && GtkRenderer(view)->renderer()->gl();
}
LYNX_EXTERN_C bool lynx_gtk_view_attach(lynx_gtk_view_t* view,
                                        GtkWidget* parent) {
  return view && OnGtkThread() && GtkRenderer(view)->Attach(parent);
}
LYNX_EXTERN_C bool lynx_gtk_view_detach(lynx_gtk_view_t* view) {
  return view && OnGtkThread() && GtkRenderer(view)->Detach();
}
LYNX_EXTERN_C bool lynx_gtk_view_load_template(lynx_gtk_view_t* view,
                                               const char* url,
                                               const uint8_t* bytes,
                                               size_t length) {
  if (!view || !OnGtkThread() || !url || !bytes || !length) return false;
  auto meta = std::make_shared<lynx::pub::LynxLoadMeta>();
  meta->SetUrl(url);
  meta->SetBinaryData(std::vector<uint8_t>(bytes, bytes + length));
  lynx_view_load_template(view->engine, meta->Impl());
  return true;
}
LYNX_EXTERN_C bool lynx_gtk_view_destroy(lynx_gtk_view_t* view) {
  if (!view) return true;
  if (!OnGtkThread()) return false;
  lynx_view_release(view->engine);
  delete view;
  return true;
}
