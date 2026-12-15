#!/usr/bin/env bash
set -euo pipefail
args=()
for arg in "$@"; do
    if [[ "$arg" == -Wl,* ]]; then
        IFS=',' read -ra parts <<< "${arg#-Wl,}"
        for part in "${parts[@]}"; do
            [ -n "$part" ] && args+=("$part")
        done
    else
        args+=("$arg")
    fi
done
exec ld.lld "${args[@]}"
