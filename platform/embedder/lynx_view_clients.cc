// Copyright 2025 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0 that can be found in the
// LICENSE file in the root directory of this source tree.

#include "platform/embedder/lynx_view_clients.h"

#include <memory>
#include <vector>

#include "core/runtime/lepus/json_parser.h"
#if defined(ENABLE_GTK_HOST)
#include "core/base/threading/task_runner_manufactor.h"
#endif
#include "platform/embedder/lynx_view_priv.h"

namespace lynx {
namespace embedder {

LynxViewClients::LynxViewClients(lynx_view_t* lynx_view)
    : lynx_view_(lynx_view) {}

void LynxViewClients::AddClient(lynx_view_client_t* client) {
#if defined(ENABLE_GTK_HOST)
  for (const auto& entry : clients_) {
    if (entry->client == client) return;
  }
  clients_.push_back(std::make_shared<Registration>(Registration{client}));
#else
  if (std::find(clients_.begin(), clients_.end(), client) == clients_.end()) {
    clients_.emplace_back(client);
  }
#endif
}

void LynxViewClients::RemoveClient(lynx_view_client_t* client) {
#if defined(ENABLE_GTK_HOST)
  for (auto it = clients_.begin(); it != clients_.end();) {
    if ((*it)->client == client) {
      (*it)->client = nullptr;
      it = clients_.erase(it);
    } else {
      ++it;
    }
  }
#else
  clients_.erase(std::remove(clients_.begin(), clients_.end(), client),
                 clients_.end());
#endif
}

void LynxViewClients::Clear() {
#if defined(ENABLE_GTK_HOST)
  for (const auto& entry : clients_) entry->client = nullptr;
#endif
  clients_.clear();
}

void LynxViewClients::DispatchClientCallbacks(
    std::function<void(lynx_view_client_t*)> callback) {
#if defined(ENABLE_GTK_HOST)
  // The engine may still be executing when it emits a lifecycle notification.
  // Deliver owned payloads after that stack unwinds so synchronous public view
  // release cannot destroy the engine or GTK painter in their own callbacks.
  auto snapshot = clients_;
  base::UIThread::GetRunner()->PostTask(
      [snapshot = std::move(snapshot), callback = std::move(callback)] {
        for (const auto& entry : snapshot) {
          if (entry->client) callback(entry->client);
        }
      });
#else
  ForEachClient(std::move(callback));
#endif
}

void LynxViewClients::OnLoaded(const std::string& url) {
  DispatchClientCallbacks([](lynx_view_client_t* client) {
    if (client->on_load_success) {
      client->on_load_success(client);
    }
  });
}

void LynxViewClients::OnRuntimeReady() {
  DispatchClientCallbacks([](lynx_view_client_t* client) {
    if (client->on_runtime_ready) {
      client->on_runtime_ready(client);
    }
  });
}

void LynxViewClients::OnDataUpdated() {
  DispatchClientCallbacks([](lynx_view_client_t* client) {
    if (client->on_data_updated) {
      client->on_data_updated(client);
    }
  });
}

void LynxViewClients::OnPageChanged(bool is_first_screen) {
  DispatchClientCallbacks([is_first_screen](lynx_view_client_t* client) {
    if (is_first_screen) {
      if (client->on_first_screen) {
        client->on_first_screen(client);
      }
    } else {
      if (client->on_page_updated) {
        client->on_page_updated(client);
      }
    }
  });
}

void LynxViewClients::OnFirstLoadPerfReady(
    const std::unordered_map<int32_t, double>& perf,
    const std::unordered_map<int32_t, std::string>& perf_timing) {}

void LynxViewClients::OnUpdatePerfReady(
    const std::unordered_map<int32_t, double>& perf,
    const std::unordered_map<int32_t, std::string>& perf_timing) {}

void LynxViewClients::OnErrorOccurred(
    int level, int32_t error_code, const std::string& message,
    const std::string& fix_suggestion,
    const std::unordered_map<std::string, std::string>& custom_info,
    bool is_logbox_only) {
  DispatchClientCallbacks([error_code, message](lynx_view_client_t* client) {
    if (client->on_received_error) {
      client->on_received_error(client, error_code, message.c_str());
    }
  });
}

void LynxViewClients::OnThemeUpdatedByJs(
    const std::unordered_map<std::string, std::string>& theme) {}

void LynxViewClients::OnLoadTemplate(
    const std::string& url, const std::vector<uint8_t>& source,
    const std::shared_ptr<tasm::TemplateData>& data) {
  ForEachClient([&](lynx_view_client_t* client) {
    if (client->on_page_start) {
      client->on_page_start(client, url.c_str());
    }
  });
}

void LynxViewClients::OnReloadTemplate(
    const std::string& url, const std::vector<uint8_t>& source,
    const std::shared_ptr<tasm::TemplateData>& data) {
  auto& template_renderer = lynx_view_->lynx_template_renderer;
#if !defined(ENABLE_GTK_HOST)
  auto& ui_renderer = lynx_view_->lynx_ui_renderer;
  ui_renderer->Reset();
  template_renderer->Reset(true);
#endif
  // GTK full loads already retire the previous runtime asynchronously before
  // rebuilding its painting context. Resetting here would block GTK while a
  // native JS callback can still require it, and reset the runtime twice.
  if (lynx_view_->global_props) {
    // Update global props if available
    template_renderer->UpdateGlobalProps(lynx_view_->global_props->GetValue());
  }
  // Load template
  if (!source.empty()) {
    std::shared_ptr<tasm::PipelineOptions> pipeline_options = nullptr;
    template_renderer->LoadTemplate(url, source, pipeline_options, data);
  } else {
    template_renderer->LoadTemplateFromURL(url, data);
  }
#if !defined(ENABLE_GTK_HOST)
  // Update screen metrics & viewport
  auto& settings = template_renderer->GetSettings();
  lynx_view_update_screen_metrics(lynx_view_, &settings.screen_size.cx,
                                  &settings.screen_size.cy,
                                  &settings.device_pixel_ratio);
  const float zero = 0, width = ui_renderer->GetWidth(),
              height = ui_renderer->GetHeight();
  lynx_view_set_frame(lynx_view_, &zero, &zero, &width, &height);
#endif
}

void LynxViewClients::OnLoadTemplateBundle(
    const std::string& url, const tasm::LynxTemplateBundle& template_bundle,
    const std::shared_ptr<tasm::TemplateData>& data) {
  ForEachClient([&](lynx_view_client_t* client) {
    if (client->on_page_start) {
      client->on_page_start(client, url.c_str());
    }
  });
}

void LynxViewClients::OnLoadScriptAsync(const std::string& url,
                                        const std::string& source) {}

void LynxViewClients::OnPageConfigDecoded(
    const std::shared_ptr<tasm::PageConfig>& config) {}

void LynxViewClients::OnTimingSetup(const lepus::Value& timing_info) {
  if (clients_.empty()) {
    return;
  }
  std::string timing_info_str =
      lepus::lepusValueToString(timing_info, false, true);
  DispatchClientCallbacks([timing_info_str = std::move(timing_info_str)](lynx_view_client_t* client) {
    if (client->on_timing_setup) {
      client->on_timing_setup(client, timing_info_str.c_str());
    }
  });
}

void LynxViewClients::OnTimingUpdate(const lepus::Value& timing_info,
                                     const lepus::Value& update_timing,
                                     const std::string& update_flag) {
  if (clients_.empty()) {
    return;
  }
  std::string timing_info_str =
      lepus::lepusValueToString(timing_info, false, true);
  std::string update_timing_str =
      lepus::lepusValueToString(update_timing, false, true);
  DispatchClientCallbacks([timing_info_str = std::move(timing_info_str),
                           update_timing_str = std::move(update_timing_str),
                           update_flag](lynx_view_client_t* client) {
    if (client->on_timing_update) {
      client->on_timing_update(client, timing_info_str.c_str(),
                               update_timing_str.c_str(), update_flag.c_str());
    }
  });
}

void LynxViewClients::OnPerformanceEvent(const lepus::Value& event_entry) {}

void LynxViewClients::OnTemplateBundleReady(
    const tasm::LynxTemplateBundle& bundle) {}

void LynxViewClients::OnFrameTiming(int64_t frame_start_time_in_ns,
                                    int64_t frame_finish_time_in_ns) {
  DispatchClientCallbacks([frame_start_time_in_ns, frame_finish_time_in_ns](lynx_view_client_t* client) {
    if (client->on_frame_timing) {
      client->on_frame_timing(client, frame_start_time_in_ns,
                              frame_finish_time_in_ns);
    }
  });
}

}  // namespace embedder
}  // namespace lynx
