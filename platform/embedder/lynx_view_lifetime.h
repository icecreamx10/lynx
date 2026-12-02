// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License Version 2.0 that can be found in the
// LICENSE file in the root directory of this source tree.
#ifndef PLATFORM_EMBEDDER_LYNX_VIEW_LIFETIME_H_
#define PLATFORM_EMBEDDER_LYNX_VIEW_LIFETIME_H_
namespace lynx::embedder {
// Internal GTK host shutdown fence. Do not block the GTK event loop on JS.
bool HasPendingGtkViewReleases();
}
#endif  // PLATFORM_EMBEDDER_LYNX_VIEW_LIFETIME_H_
