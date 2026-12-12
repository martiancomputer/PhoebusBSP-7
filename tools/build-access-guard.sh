#!/bin/sh
set -eu
bsp=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=$1
mkdir -p "$out/usr/sbin"
cd "$bsp/sdk/access-guard"
if [ -x "$bsp/build/host-tools/go/usr/lib/go/bin/go" ]; then
 export GOROOT="$bsp/build/host-tools/go/usr/lib/go"
 export PATH="$GOROOT/bin:$PATH"
fi
CGO_ENABLED=0 GOOS=linux GOARCH=mips GOMIPS=softfloat go build -buildvcs=false -trimpath -ldflags '-s -w' -o "$out/usr/sbin/access-guard" .
