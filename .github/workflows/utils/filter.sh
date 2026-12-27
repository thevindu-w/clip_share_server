#!/bin/bash

set -euo pipefail

digest=''
for f in clip_share*; do
    libhash="$(readelf -d "$f" | grep NEEDED | grep -o '\[.*\]' | md5sum | cut -d ' ' -f 1)"
    glibc="$(objdump -T "$f" | grep GLIBC_ | sed 's/.*GLIBC_\([.0-9]*\).*/\1/g' | sort -Vur | head -n 1)"
    echo "${glibc} ${f} ${libhash}"
done |
    sort -Vs |
    while IFS='\n' read -r line; do
        d="$(cut -d ' ' -f 3 <<<"$line")"
        if [ "$d" != "$digest" ]; then
            digest="$d"
            continue
        fi
        f="$(cut -d ' ' -f 2 <<<"$line")"
        rm -f "$f"
    done
