#!/usr/bin/env bash
# Copyright (C) 2026 Dusk Audio — GNU GPL v3.0 or later (see repository LICENSE).
# What a release text says about its unsigned downloads, the same in every release workflow.
#
#   unsigned_note.sh macos|windows
#
# The plugins are not signed, on either system, and will not be (#541). The steps are the
# ones the systems have today: macOS 15 took away "right-click, Open", which was for
# applications anyway, and "Run anyway" on Windows is for programs, not for a plugin that a
# host loads (#549). README.md and the manuals say the same.
set -euo pipefail

case "${1:-}" in
  macos) cat <<'NOTE'
> **macOS:** the bundles have no Developer ID signature and are not notarized, so macOS blocks a copy that was downloaded with a browser when a host first loads it. Before you start the host, clear the download mark in Terminal: `xattr -dr com.apple.quarantine <bundle>`. Or let the host try once, then open **System Settings > Privacy & Security**, scroll to Security, click **Open Anyway** (it is there for about an hour) and restart the host.
NOTE
    ;;
  windows) cat <<'NOTE'
> **Windows:** the files are not signed. Where Smart App Control is on, Windows 11 may block them: the host reports a "Bad Image" error (`0xc0e90002`) or does not list the plugin. Windows makes no exception for a single file, so on such a PC the plugin only loads with Smart App Control turned off (**Windows Security > App & browser control**), which lowers the protection of the whole PC.
NOTE
    ;;
  *) echo "usage: $0 macos|windows" >&2; exit 2 ;;
esac
