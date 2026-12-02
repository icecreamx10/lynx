// Copyright 2026 The Lynx Authors. All rights reserved.
// Licensed under the Apache License, Version 2.0.
#ifndef PLATFORM_LINUX_GTK_GTK_CURSOR_H_
#define PLATFORM_LINUX_GTK_GTK_CURSOR_H_
#include "platform/embedder/public/capi/lynx_types.h"
namespace lynx::gtk {
inline const char* CursorName(lynx_cursor_type_e type) {
  switch (type) {
    case kLynxCursorTypeAuto: return "auto";
    case kLynxCursorTypeBasic: return "default";
    case kLynxCursorTypeNone: return "none";
    case kLynxCursorTypeContextmenu: return "context-menu";
    case kLynxCursorTypeHelp: return "help";
    case kLynxCursorTypeClick: return "pointer";
    case kLynxCursorTypeProgress: return "progress";
    case kLynxCursorTypeWait: return "wait";
    case kLynxCursorTypeCell: return "cell";
    case kLynxCursorTypePrecise: return "crosshair";
    case kLynxCursorTypeText: return "text";
    case kLynxCursorTypeVerticalText: return "vertical-text";
    case kLynxCursorTypeAlias: return "alias";
    case kLynxCursorTypeSystemMouseCursor: return "copy";
    case kLynxCursorTypeMove: return "move";
    case kLynxCursorTypeNoDrop: return "no-drop";
    case kLynxCursorTypeForbidden: return "not-allowed";
    case kLynxCursorTypeGrab: return "grab";
    case kLynxCursorTypeGrabbing: return "grabbing";
    case kLynxCursorTypeAllScroll: return "all-scroll";
    case kLynxCursorTypeResizeColumn: return "col-resize";
    case kLynxCursorTypeResizeRow: return "row-resize";
    case kLynxCursorTypeResizeUp: return "n-resize";
    case kLynxCursorTypeResizeRight: return "e-resize";
    case kLynxCursorTypeResizeDown: return "s-resize";
    case kLynxCursorTypeResizeLeft: return "w-resize";
    case kLynxCursorTypeResizeUpRight: return "ne-resize";
    case kLynxCursorTypeResizeUpLeft: return "nw-resize";
    case kLynxCursorTypeResizeDownRight: return "se-resize";
    case kLynxCursorTypeResizeDownLeft: return "sw-resize";
    case kLynxCursorTypeResizeLeftRight: return "ew-resize";
    case kLynxCursorTypeResizeUpDown: return "ns-resize";
    case kLynxCursorTypeResizeUpRightDownLeft: return "nesw-resize";
    case kLynxCursorTypeResizeUpLeftDownRight: return "nwse-resize";
    case kLynxCursorTypeZoomIn: return "zoom-in";
    case kLynxCursorTypeZoomOut: return "zoom-out";
    default: return "default";
  }
}
}  // namespace lynx::gtk
#endif
