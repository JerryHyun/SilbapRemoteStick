#!/usr/bin/env bash
# Serves flasher/ on http://localhost:8765/ (foreground). Needs node only.
exec node "$(dirname "$0")/serve-flasher.mjs" "${1:-8765}"
