// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_ACCESSIBILITY_MONITOR_H_
#define PLATFORM_LINUX_GTK_GTK_ACCESSIBILITY_MONITOR_H_

#include <gio/gio.h>

#include <functional>
#include <memory>
#include <utility>

namespace lynx::gtk {
// UI-thread observer of the desktop's real accessibility status. It does not
// launch a screen reader or alter desktop preferences.
class AccessibilityMonitor {
  struct State {
    std::function<void(bool)> changed;
    GCancellable* cancel = g_cancellable_new();
    GDBusProxy* proxy = nullptr;
    gulong properties = 0, owner = 0;
    bool active = true, known = false, enabled = false;

    ~State() {
      g_clear_object(&proxy);
      g_clear_object(&cancel);
    }
    bool Property(const char* name) const {
      auto* value = g_dbus_proxy_get_cached_property(proxy, name);
      const bool result = value && g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN) &&
                          g_variant_get_boolean(value);
      if (value) g_variant_unref(value);
      return result;
    }
    void Publish(bool value) {
      if (!active || (known && enabled == value)) return;
      known = true;
      enabled = value;
      if (changed) changed(enabled);
    }
    void Evaluate() {
      if (!active || !proxy) return;
      auto* name = g_dbus_proxy_get_name_owner(proxy);
      const bool value = name && (Property("IsEnabled") || Property("ScreenReaderEnabled"));
      g_free(name);
      Publish(value);
    }
  };
  static void DeleteWeak(gpointer data, GClosure*) {
    delete static_cast<std::weak_ptr<State>*>(data);
  }

 public:
  explicit AccessibilityMonitor(std::function<void(bool)> changed)
      : state_(std::make_shared<State>()) {
    state_->changed = std::move(changed);
    // Watch a desktop service that may appear later without starting it solely
    // because a Lynx view was constructed.
    g_dbus_proxy_new_for_bus(
        G_BUS_TYPE_SESSION, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START, nullptr,
        "org.a11y.Bus", "/org/a11y/bus", "org.a11y.Status", state_->cancel,
        +[](GObject*, GAsyncResult* result, gpointer data) {
          auto state = *static_cast<std::shared_ptr<State>*>(data);
          delete static_cast<std::shared_ptr<State>*>(data);
          GError* error = nullptr;
          auto* proxy = g_dbus_proxy_new_for_bus_finish(result, &error);
          if (!state->active || !proxy) {
            g_clear_object(&proxy);
            g_clear_error(&error);
            if (state->active) state->Publish(false);
            return;
          }
          state->proxy = proxy;
          state->properties = g_signal_connect_data(
              proxy, "g-properties-changed",
              G_CALLBACK(+[](GDBusProxy*, GVariant*, const gchar* const*, gpointer data) {
                if (auto state = static_cast<std::weak_ptr<State>*>(data)->lock())
                  state->Evaluate();
              }), new std::weak_ptr<State>(state), DeleteWeak, GConnectFlags(0));
          state->owner = g_signal_connect_data(
              proxy, "notify::g-name-owner",
              G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                if (auto state = static_cast<std::weak_ptr<State>*>(data)->lock())
                  state->Evaluate();
              }), new std::weak_ptr<State>(state), DeleteWeak, GConnectFlags(0));
          state->Evaluate();
        }, new std::shared_ptr<State>(state_));
  }
  ~AccessibilityMonitor() {
    state_->active = false;
    state_->changed = {};
    g_cancellable_cancel(state_->cancel);
    if (state_->proxy) {
      for (auto id : {state_->properties, state_->owner})
        if (id) g_signal_handler_disconnect(state_->proxy, id);
      g_clear_object(&state_->proxy);
    }
  }
  AccessibilityMonitor(const AccessibilityMonitor&) = delete;
  AccessibilityMonitor& operator=(const AccessibilityMonitor&) = delete;

 private:
  std::shared_ptr<State> state_;
};
}  // namespace lynx::gtk
#endif
