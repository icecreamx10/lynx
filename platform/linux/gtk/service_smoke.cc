// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License, Version 2.0.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "base/include/fml/thread.h"
#include "base/include/fml/time/time_delta.h"
#include "platform/embedder/lynx_service/lynx_event_reporter_service_priv.h"
#include "platform/embedder/lynx_service/lynx_http_service_priv.h"
#include "platform/embedder/lynx_service/lynx_security_service_priv.h"
#include "platform/embedder/lynx_service/lynx_trail_service_priv.h"
#include "platform/embedder/public/lynx_trail_service.h"

namespace {
void Check(bool ok, const char* name) {
  std::printf("LYNX_SERVICE %s %s\n", name, ok ? "PASS" : "FAIL");
  if (!ok) std::exit(1);
}
struct Counters {
  int finalized = 0, events = 0, performance = 0;
};
class Trail : public lynx::pub::LynxTrailService {
 public:
  std::optional<std::string> GetStringValueForTrailKey(
      const std::string& key) override {
    if (key == "enabled") return "true";
    if (key == "empty") return "";
    return std::nullopt;
  }
};
}  // namespace
int main() {
  auto* center = lynx_service_get_center_instance();
  Check(center == lynx_service_get_center_instance(), "singleton");
  Counters counts;
  auto* http = lynx_http_service_create_with_finalizer(
      &counts, [](lynx_http_service_t*, void* data) {
        ++static_cast<Counters*>(data)->finalized;
      });
  lynx_http_service_bind(http, [](lynx_http_service_t*,
                                  lynx_http_request_t* request,
                                  lynx_http_response_t* response) {
    Check(std::strcmp(lynx_http_request_get_method(request), "POST") == 0,
          "http_method");
    const uint8_t* body = nullptr;
    Check(lynx_http_request_get_body(request, &body) == 3 && body[2] == 3,
          "http_request_body");
    lynx_http_response_set_status_code(response, 201);
    lynx_http_response_add_header(response, "content-type", "text/plain");
    uint8_t bytes[] = {4, 5, 6};
    lynx_http_response_set_body(response, bytes, 3, nullptr, nullptr);
    lynx_http_response_callback(response);
    lynx_http_response_callback(response);  // Completion must be idempotent.
    lynx_http_response_release(response);
    lynx_http_request_release(request);
  });
  lynx_service_register_service(center, kServiceTypeHttp, http);
  lynx_http_service_release(http);  // Center retains the registered service.
  Check(counts.finalized == 0, "center_retains_service");
  lynx_service_register_service(center, kServiceTypeHttp, http);
  Check(counts.finalized == 0 &&
            lynx_service_get_service(center, kServiceTypeHttp) == http,
        "borrowed_handle_reregister");
  int replies = 0;
  auto* request = lynx_http_request_create("https://fixture.invalid/request");
  request->method = "POST";
  request->body = {1, 2, 3};
  auto* response = lynx_http_response_create([&](lynx_http_response_t* result) {
    ++replies;
    Check(result->status_code == 201 && result->body.length == 3 &&
              result->body.content[0] == 4 &&
              result->headers["content-type"] == "text/plain",
          "http_response");
  });
  std::thread worker(
      [&] { lynx_http_service_request(http, request, response); });
  worker.join();
  Check(replies == 1, "http_async_completion_once");
  auto* replacement = lynx_http_service_create(nullptr);
  lynx_service_register_service(center, kServiceTypeHttp, replacement);
  Check(counts.finalized == 1, "replacement_finalizes_old");
  lynx_service_unregister_service(center, kServiceTypeHttp, http);
  Check(lynx_service_get_service(center, kServiceTypeHttp) == replacement,
        "old_unregister_preserves_replacement");
  int errors = 0;
  lynx_http_service_request(
      replacement, lynx_http_request_create("missing"),
      lynx_http_response_create([&](lynx_http_response_t* result) {
        ++errors;
        Check(result->status_code == -1 && !result->status_text.empty(),
              "http_missing_handler_error");
      }));
  Check(errors == 1, "http_error_completion_once");
  lynx_service_unregister_service(center, kServiceTypeHttp, replacement);
  lynx_http_service_release(replacement);
  Check(!lynx_service_get_service(center, kServiceTypeHttp), "unregister");

  auto* security = lynx_security_service_create(nullptr);
  lynx_security_service_bind(
      security, [](lynx_security_service_t*, uint8_t*, size_t, const char* url,
                   lynx_tasm_type_e, const char** error) {
        if (std::strcmp(url, "accepted") == 0) return 0;
        *error = "fixture rejected";
        return -7;
      });
  lynx_service_register_service(center, kServiceTypeSecurity, security);
  const char* error = nullptr;
  uint8_t content[] = {1};
  Check(lynx_security_service_verify_tasm(security, content, 1, "accepted",
                                          kTypeTemplate, &error) == 0,
        "security_accept");
  Check(lynx_security_service_verify_tasm(security, content, 1, "rejected",
                                          kTypeTemplate, &error) == -7 &&
            std::strcmp(error, "fixture rejected") == 0,
        "security_reject");
  lynx_service_unregister_service(center, kServiceTypeSecurity, security);
  lynx_security_service_release(security);

  auto* reporter = lynx_event_reporter_service_create(&counts);
  lynx_event_reporter_service_bind(
      reporter, [](lynx_event_reporter_service_t* service, const char* name,
                   const lynx_value*) {
        Check(std::strcmp(name, "fixture") == 0, "report_event_name");
        ++static_cast<Counters*>(
              lynx_event_reporter_service_get_user_data(service))
              ->events;
      });
  lynx_event_reporter_service_bind_performance_report_func(
      reporter, [](lynx_event_reporter_service_t* service, const lynx_value*) {
        ++static_cast<Counters*>(
              lynx_event_reporter_service_get_user_data(service))
              ->performance;
      });
  lynx_service_register_service(center, kServiceTypeEventReporter, reporter);
  lynx_value params{};
  lynx_event_reporter_service_on_event(reporter, "fixture", &params);
  lynx_event_reporter_service_on_performance_event(reporter, &params);
  Check(counts.events == 1 && counts.performance == 1, "report_callbacks");
  lynx_service_unregister_service(center, kServiceTypeEventReporter, reporter);
  lynx_event_reporter_service_release(reporter);

  auto trail = std::make_shared<Trail>();
  trail->InitIfNeeded();
  auto* trail_impl = static_cast<lynx_trail_service_t*>(trail->Impl());
  trail->InitIfNeeded();
  Check(trail->Impl() == trail_impl, "cpp_initialization_once");
  lynx_service_register_service(center, kServiceTypeTrail, trail_impl);
  Check(lynx_trail_service_get_string_value(trail_impl, "enabled") == "true",
        "trail_value");
  Check(lynx_trail_service_get_string_value(trail_impl, "empty") == "",
        "trail_empty_value");
  Check(!lynx_trail_service_get_string_value(trail_impl, "missing"),
        "trail_missing_value");
  trail.reset();
  Check(!lynx_trail_service_get_string_value(trail_impl, "enabled"),
        "expired_cpp_callback");
  lynx_service_unregister_service(center, kServiceTypeTrail, trail_impl);
  std::puts("LYNX_SERVICE_ALL PASS");
  std::atomic<int> dropped{0};
  {
    fml::Thread thread("gtk-shutdown-regression");
    auto runner = thread.GetTaskRunner();
    auto token = std::shared_ptr<int>(new int(0), [&dropped](int* value) {
      ++dropped;
      delete value;
    });
    runner->PostDelayedTask([runner, token] {},
                            fml::TimeDelta::FromSeconds(3600));
    token.reset();
    thread.Join();
    Check(dropped == 1, "terminated_loop_drops_bound_delayed_tasks");
  }
  {
    fml::Thread thread("gtk-late-shutdown-regression");
    auto runner = thread.GetTaskRunner();
    thread.Join();
    auto token = std::shared_ptr<int>(new int(0), [&dropped](int* value) {
      ++dropped;
      delete value;
    });
    runner->PostTask([runner, token] {});
    token.reset();
    Check(dropped == 2, "joined_thread_rejects_late_runner_capture");
  }

}
