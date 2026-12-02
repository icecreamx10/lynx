// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0 that can be found in the
// LICENSE file in the root directory of this source tree.
#ifndef PLATFORM_EMBEDDER_WINDOWLESS_LYNX_UI_RENDERER_WINDOWLESS_H_
#define PLATFORM_EMBEDDER_WINDOWLESS_LYNX_UI_RENDERER_WINDOWLESS_H_

#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <thread>

#include "clay/lynx_adaptor/ui_delegate_clay.h"
#include "clay/public/clay.h"
#include "clay/shell/platform/headless/clay_headless_engine.h"
#include "clay/shell/platform/headless/public/embdder_headless_delegate.h"
#include "platform/embedder/lynx_ui_renderer.h"
#include "platform/embedder/windowless/lynx_windowless_renderer_priv.h"

namespace lynx {
namespace embedder {
class LynxUIRendererWindowless : public LynxUIRenderer,
                                 public HeadlessDelegate {
 public:
  explicit LynxUIRendererWindowless(
      lynx_view_builder_t* builder,
      std::function<void(clay::ServiceManager&)> initialize_services = {});
  ~LynxUIRendererWindowless() override;

  bool RunsTaskOnCurrentThread() const;

  void PostTask(ClayTask task, uint64_t target_time);

  void SetParent(NativeWindow parent) override {}

  NativeWindow GetNativeWindow() override { return nullptr; }

  void SetPixelRatio(float pixel_ratio) override;
  void SetFrame(float x, float y, float width, float height) override;

  void Reset() override;

  void OnEnterForeground() override;

  void OnEnterBackground() override;

#if defined(ENABLE_GTK_HOST)
  std::function<bool()> CaptureDropTarget(float x, float y);
  void DragEnterAndOver(float x, float y);
  void DragLeave();
  void DragDrop(float x, float y, bool files, std::string text,
                std::list<std::unordered_map<std::string, std::string>> metadata,
                std::function<bool()> target_guard);
#if defined(ENABLE_ACCESSIBILITY)
  void SetGtkSemanticsEnabled(bool enabled) {
    headless_engine_->SetGtkSemanticsEnabled(enabled);
  }
  void DispatchGtkTextEdits(uint64_t generation, int id, uint64_t identity,
      uint64_t revision, std::vector<clay::GtkSemanticsTextEdit> edits, std::function<void(uint64_t)> complete) {
    headless_engine_->DispatchGtkTextEdits(generation, id, identity, revision, std::move(edits), std::move(complete));
  }
  void DispatchGtkTextSelection(uint64_t generation, int id, uint64_t identity,
                                uint64_t revision, int base, int extent, std::function<void(bool, uint64_t)> complete = {}) {
    headless_engine_->DispatchGtkTextSelection(generation, id, identity, revision, base, extent, std::move(complete));
  }
  void DispatchGtkSemanticsAction(uint64_t generation, int id, uint64_t identity, int action) {
    headless_engine_->DispatchGtkSemanticsAction(generation, id, identity, action);
  }
#endif
  bool OverlayAcceptsInput(double x, double y) {
    return headless_engine_->OverlayAcceptsInput(x, y);
  }
  void SetGtkHostCallbacks(clay::GtkHostCallbacks callbacks) {
    headless_engine_->SetGtkHostCallbacks(std::move(callbacks));
  }
  bool UpdateGtkEditingState(int client, const std::string& text,
                             int selection_base, int selection_extent,
                             int composing_base, int composing_extent) {
    return headless_engine_->UpdateGtkEditingState(
        client, text, selection_base, selection_extent, composing_base,
        composing_extent);
  }
#endif

#if defined(ENABLE_GTK_HOST) && defined(ENABLE_SKITY)
  bool SuspendGLSurface() { return headless_engine_->SuspendGLSurface(); }
  bool ResumeGLSurface() { return headless_engine_->ResumeGLSurface(); }
  void RequestPaint() { headless_engine_->RequestPaint(); }
#endif

  void InjectBubbleEvent(const char* params) override {}
#if defined(OS_WIN) || defined(OS_MAC) || defined(OS_LINUX) || \
    defined(OS_HARMONY)
  void RegisterNativeView(const char* name, lynx_native_view_creator creator,
                          void* opaque) override;
#endif
  lynx::tasm::UIDelegate* GetUIDelegate() override;

  void RegisterIMEHandler(void* handler, void* opaque) override {}

  /* headless delegate */
  const char* GetClipboardData() const override;
  void SetClipboardData(const char* data) override;
  void ActivateSystemCursor(int type, const char* path) override;
  void ShowTextInput() override;
  void HideTextInput() override;
  void UpdateCaretPosition(float x, float y, float width,
                           float height) override;
  void SetMarkedTextRect(float x, float y, float width, float height) override;
  void SetEditableTransform(const float transform_matrix[16]) override;
  void SetCursorPosition(int position) override;

 private:
  lynx::fml::RefPtr<LynxWindowlessRenderer> windowless_renderer_;
  std::thread::id main_thread_id_;
  ClayTaskRunnerDescription description_ = {};

  std::unique_ptr<clay::ClayHeadlessEngine> headless_engine_;
  std::unique_ptr<lynx::tasm::UIDelegate> ui_delegate_;
};
}  // namespace embedder
}  // namespace lynx

#endif  // PLATFORM_EMBEDDER_WINDOWLESS_LYNX_UI_RENDERER_WINDOWLESS_H_
