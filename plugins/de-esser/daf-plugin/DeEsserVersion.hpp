// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
//
// DeEsserVersion.hpp - version shared by the De-Esser plugin metadata and UI.
// CMake supplies these values from project(... VERSION ...); the fallbacks keep
// non-CMake source builds usable.

#pragma once

#ifndef DE_VERSION_MAJOR
 #define DE_VERSION_MAJOR 0
 #define DE_VERSION_MINOR 1
 #define DE_VERSION_PATCH 0
#endif

#define DE_STRINGIFY_IMPL(value) #value
#define DE_STRINGIFY(value) DE_STRINGIFY_IMPL(value)
#define DE_VERSION_STRING \
    DE_STRINGIFY(DE_VERSION_MAJOR) "." \
    DE_STRINGIFY(DE_VERSION_MINOR) "." \
    DE_STRINGIFY(DE_VERSION_PATCH)
