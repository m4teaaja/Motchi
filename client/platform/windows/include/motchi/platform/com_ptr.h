// Provenance: reference A native/src/core/platform.h (SHA-256 4f3f99c9c30c7ded72720ddda318851515a38eb2da7a88bd4d687556a2e238d6),
// adapted: the ComPtr alias split into its own header.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
#include <wrl/client.h>

#include "motchi/platform/win32.h"

namespace motchi {

template <class T>
using ComPtr = Microsoft::WRL::ComPtr<T>;

}  // namespace motchi
