// Copyright (C) 2026 Dusk Audio - GNU GPL v3.0 or later (see repository LICENSE).
// Third-party components in the built plugins (DAF - ISC; Dear ImGui - MIT; and
// others) are attributed in plugins/shared-daf/THIRD_PARTY_LICENSES.md.
//
// DeEsserAccess.hpp - UI-side accessor for same-process DSP data. The editor
// reads the meters, the gate and the analyser tap straight off the DSP object;
// every getter it uses is a relaxed atomic read. Uses the shared weak-symbol
// bridge; see DuskAccessBridge.hpp for the single-binary-vs-split-LV2 contract
// and the required UI-side null guard. The strong definition lives in
// DeEsserPlugin.cpp.

#pragma once

#include "DuskAccessBridge.hpp"

namespace duskaudio { class DeEsserDSP; }

// Null in a split LV2 UI, where the meters and the analyser then stay empty:
// this plugin is built MONOLITHIC for exactly that reason.
DUSK_ACCESS_DECL(const duskaudio::DeEsserDSP*, deEsserGetDSP);
