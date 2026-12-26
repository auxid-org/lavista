// LaVista: A Modern Platform for C++ Desktop Apps.
//
// Copyright (C) 2026 I-A-S (ias@iasoft.dev)
// Copyright (C) 2026 IASoft (PVT) LTD (contact@iasoft.dev)
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#pragma once

#include <auxid/macros.hpp>

struct _GtkWindow;
typedef struct _GtkWindow GtkWindow;

struct _GtkWidget;
typedef struct _GtkWidget GtkWidget;

AU_PROFILE(trusted, "the platform code owns what these handles name, and frees it");

namespace lavista
{
  struct PlatformWindowContext
  {
    GtkWindow *gtk_window = nullptr;
    GtkWidget *content_box = nullptr;
    GtkWindow *titlebar_placeholder = nullptr;
    // Set once the GdkToplevel notify::state handler is attached (D-4). The
    // surface only exists after the window is realized, so the connection is
    // deferred to first present rather than made at construction.
    bool state_handler_connected = false;
  };
} // namespace lavista
