// Provenance: reference A native/src/core/platform.h (SHA-256 4f3f99c9c30c7ded72720ddda318851515a38eb2da7a88bd4d687556a2e238d6),
// adapted: the Windows include policy split into its own header.
// Copyright (c) 2026 The Motchi authors. MIT License; see NOTICE-A.md in this library.
#pragma once
// The single place product code includes <windows.h>. The library's CMake target defines UNICODE,
// WIN32_LEAN_AND_MEAN, NOMINMAX and _WIN32_WINNT for every consumer.
#include <windows.h>
