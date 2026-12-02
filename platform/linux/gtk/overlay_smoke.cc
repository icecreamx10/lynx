// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License, Version 2.0.
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "platform/embedder/public/lynx_load_meta.h"
#include "platform/embedder/public/lynx_native_view.h"
#include "platform/linux/gtk/lynx_gtk_view.h"

struct EditorState {
  GtkWidget* plane = nullptr;
  GtkWidget* editor = nullptr;
};
class EditorFixture : public lynx::pub::LynxNativeView {
 public:
  explicit EditorFixture(void* opaque)
      : state_(static_cast<EditorState*>(opaque)) {}
  bool OnCreate() override {
    state_->editor = gtk_text_view_new();
    g_object_ref_sink(state_->editor);
    auto* buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(state_->editor));
    gtk_text_buffer_set_text(buffer, "Native GTK editor remains visible", -1);
    g_signal_connect(
        buffer, "changed", G_CALLBACK(+[](GtkTextBuffer* buffer, gpointer) {
          GtkTextIter start;
          GtkTextIter end;
          gtk_text_buffer_get_bounds(buffer, &start, &end);
          auto* text = gtk_text_buffer_get_text(buffer, &start, &end, false);
          if (std::strstr(text, "native-input"))
            g_print("GTK_NATIVE_INPUT PASS\n");
          g_free(text);
        }),
        nullptr);
    gtk_fixed_put(GTK_FIXED(state_->plane), state_->editor, 0, 0);
    return true;
  }
  void OnLayoutChanged(float left, float top, float width, float height,
                       float) override {
    gtk_fixed_move(GTK_FIXED(state_->plane), state_->editor, left, top);
    gtk_widget_set_size_request(state_->editor, width, height);
  }
  void OnDestroy() override {
    if (state_->editor) {
      gtk_fixed_remove(GTK_FIXED(state_->plane), state_->editor);
      g_object_unref(state_->editor);
      state_->editor = nullptr;
    }
  }

 private:
  EditorState* state_;
};
int main(int argc, char** argv) {
  if (argc < 3) return 2;
  gtk_init();
  if (!lynx::gtk::View::InitializeTaskRunner()) return 3;
  auto* window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(window), "Clay GTK Overlay acceptance");
  gtk_window_set_default_size(GTK_WINDOW(window), 600, 400);
  auto* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_window_set_child(GTK_WINDOW(window), box);
  gtk_window_present(GTK_WINDOW(window));
  gtk_widget_realize(box);
  EditorState editor;
  lynx::pub::LynxView::Builder builder;
  builder.SetFrame(0, 0, 600, 400)
      .SetScreenSize(1280, 800, 1)
      .SetICUDataPath(argv[2])
      .SetEnableJSRuntime(true)
      .RegisterNativeView<EditorFixture>("x-native-editor", &editor);
  auto view = std::make_unique<lynx::gtk::View>(
      box, argc > 3 && std::string(argv[3]) == "gl", builder);
  editor.plane = static_cast<GtkWidget*>(view->lynx_view()->GetNativeWindow());
  std::ifstream input(argv[1], std::ios::binary);
  if (!input) return 4;
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), {});
  auto meta = std::make_shared<lynx::pub::LynxLoadMeta>();
  meta->SetUrl(argv[1]);
  meta->SetBinaryData(std::move(bytes));
  view->lynx_view()->LoadTemplate(meta);
  auto* loop = g_main_loop_new(nullptr, false);
  g_signal_connect(window, "close-request",
                   G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
                     g_main_loop_quit(static_cast<GMainLoop*>(data));
                     return true;
                   }),
                   loop);
  auto timeout = g_timeout_add_seconds(
      40,
      +[](gpointer data) -> gboolean {
        g_main_loop_quit(static_cast<GMainLoop*>(data));
        return G_SOURCE_REMOVE;
      },
      loop);
  struct Recovery {
    lynx::gtk::View* view;
    int cycles = 0;
  } recovery{view.get()};
  guint recovery_source = 0;
  if (g_getenv("LYNX_GTK_OVERLAY_RECOVERY")) {
    recovery_source = g_timeout_add(
        500,
        +[](gpointer data) -> gboolean {
          auto* state = static_cast<Recovery*>(data);
          g_assert_true(state->view->RecreateGLContext());
          g_print("CLAY_GTK_OVERLAY recovery=%d PASS\n", ++state->cycles);
          return state->cycles < 3;
        },
        &recovery);
  }
  g_main_loop_run(loop);
  if (recovery_source &&
      g_main_context_find_source_by_id(nullptr, recovery_source))
    g_source_remove(recovery_source);
  if (g_main_context_find_source_by_id(nullptr, timeout))
    g_source_remove(timeout);
  view.reset();
  gtk_window_destroy(GTK_WINDOW(window));
  g_main_loop_unref(loop);
  g_print("CLAY_GTK_OVERLAY close PASS\n");
}
