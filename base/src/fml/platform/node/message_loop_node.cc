// Copyright 2025 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0 that can be found in the
// LICENSE file in the root directory of this source tree.

#include "base/include/fml/platform/node/message_loop_node.h"

namespace lynx {
namespace fml {

MessageLoopNode::MessageLoopNode() {
  [[maybe_unused]] int r = uv_loop_init(&uv_loop_);
  LYNX_BASE_CHECK(r == 0);

  [[maybe_unused]] int timer_init = uv_timer_init(&uv_loop_, &timer_);
  LYNX_BASE_CHECK(timer_init == 0);
  timer_.data = this;

  [[maybe_unused]] int async_init =
      uv_async_init(&uv_loop_, &async_, [](uv_async_t* h) {
        auto* self = static_cast<MessageLoopNode*>(h->data);
        self->ApplyPendingWakeUp();
      });
  async_.data = this;

  LYNX_BASE_CHECK(async_init == 0);
}

MessageLoopNode::~MessageLoopNode() {
  {
    std::lock_guard<std::mutex> lock(wakeup_mutex_);
    terminated_ = true;
    pending_wakeup_.reset();
  }
  running_.store(false, std::memory_order_release);
  CloseHandlesOnLoopThread();

  uv_walk(
      &uv_loop_,
      [](uv_handle_t* h, void*) {
        if (!uv_is_closing(h)) {
          uv_close(h, nullptr);
        }
      },
      nullptr);

  uv_run(&uv_loop_, UV_RUN_NOWAIT);
  uv_loop_close(&uv_loop_);
}

void MessageLoopNode::Run() {
  running_.store(true, std::memory_order_release);
  while (running_.load(std::memory_order_acquire)) {
    // Node environment cleanup may run this uv loop. Keep Lynx tasks outside
    // the uv_run callback stack so cleanup cannot re-enter another Lynx task.
    if (event_fired_) {
      event_fired_ = false;
      RunExpiredTasksNow();
      continue;
    }
    uv_run(&uv_loop_, UV_RUN_ONCE);
  }
  running_.store(false, std::memory_order_release);
  CloseHandlesOnLoopThread();
}

void MessageLoopNode::Terminate() {
  {
    std::lock_guard<std::mutex> lock(wakeup_mutex_);
    terminated_ = true;
    pending_wakeup_.reset();
  }
  running_.store(false, std::memory_order_release);
  if (!handles_closed_) {
    uv_async_send(&async_);
  }
}

void MessageLoopNode::WakeUp(fml::TimePoint time_point) {
  {
    std::lock_guard<std::mutex> lock(wakeup_mutex_);
    if (terminated_) {
      return;
    }
    pending_wakeup_ = time_point;
  }
  // Always marshal timer updates through uv_async_send so libuv handles are
  // only touched on the loop thread.
  uv_async_send(&async_);
}

void MessageLoopNode::ApplyPendingWakeUp() {
  std::optional<fml::TimePoint> target;
  bool should_stop = false;
  {
    std::lock_guard<std::mutex> lock(wakeup_mutex_);
    should_stop = terminated_;
    target = pending_wakeup_;
    pending_wakeup_.reset();
  }
  if (should_stop) {
    uv_timer_stop(&timer_);
    uv_stop(&uv_loop_);
    return;
  }
  if (!target.has_value()) {
    return;
  }
  const auto now = fml::TimePoint::Now();
  if (now >= *target) {
    uv_timer_stop(&timer_);
    OnEventFired();
    return;
  }
  const uint64_t delay_ms = static_cast<uint64_t>((*target - now).ToMilliseconds());
  [[maybe_unused]] int start_res = uv_timer_start(
      &timer_,
      [](uv_timer_t* handle) {
        auto* self = static_cast<MessageLoopNode*>(handle->data);
        self->OnEventFired();
      },
      delay_ms, 0);
  LYNX_BASE_CHECK(start_res == 0);
}

void MessageLoopNode::CloseHandlesOnLoopThread() {
  if (handles_closed_) {
    return;
  }
  handles_closed_ = true;
  uv_timer_stop(&timer_);
  if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&timer_))) {
    uv_close(reinterpret_cast<uv_handle_t*>(&timer_), nullptr);
  }
  if (!uv_is_closing(reinterpret_cast<uv_handle_t*>(&async_))) {
    uv_close(reinterpret_cast<uv_handle_t*>(&async_), nullptr);
  }
  uv_stop(&uv_loop_);
}

void MessageLoopNode::OnEventFired() { event_fired_ = true; }

}  // namespace fml
}  // namespace lynx
