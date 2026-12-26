#!/bin/sh
# Pinned routing-capable Tailscale with durable Linux identity storage.
set -eu
OUT=${1:?rootfs staging directory required}
BSP=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
WORK="$BSP/build/ui-packages/ts-1.106.7"
mkdir -p "$WORK" "$OUT/usr/sbin" "$OUT/usr/bin"
TSCOMMIT=d2641f8fb86254fe12d145ff57e6846603ef0257
if [ ! -d "$WORK/tailscale/.git" ]; then
    git clone --depth 1 --branch v1.106.7 https://github.com/tailscale/tailscale.git "$WORK/tailscale"
fi
[ "$(git -C "$WORK/tailscale" remote get-url origin)" = https://github.com/tailscale/tailscale.git ]
[ "$(git -C "$WORK/tailscale" rev-parse HEAD)" = "$TSCOMMIT" ]
[ -z "$(git -C "$WORK/tailscale" status --porcelain)" ]
# Build from an isolated, verified patch tree; leave the pinned checkout clean.
TS_PATCH="$BSP/patches/tailscale-filestore-durable.patch"
TS_WAN_PATCH="$BSP/patches/tailscale-wan-link.patch"
TS_PATCH_HASH=$(cat "$TS_PATCH" "$TS_WAN_PATCH" | sha256sum | cut -d' ' -f1)
TS_BUILD="$WORK/tailscale-durable"
if [ ! -d "$TS_BUILD/.git" ]; then
    git clone --no-checkout --local "$WORK/tailscale" "$TS_BUILD"
    git -C "$TS_BUILD" checkout --detach "$TSCOMMIT"
fi
[ "$(git -C "$TS_BUILD" rev-parse HEAD)" = "$TSCOMMIT" ]
for patch in "$TS_PATCH" "$TS_WAN_PATCH"; do
    if ! git -C "$TS_BUILD" apply --reverse --check "$patch" 2>/dev/null; then
        git -C "$TS_BUILD" apply --check "$patch"
        git -C "$TS_BUILD" apply "$patch"
    fi
done
git -C "$TS_BUILD" diff --name-only HEAD | while IFS= read -r path; do
    case "$path" in ipn/store/stores.go|ipn/localapi/localapi.go|net/netmon/netmon.go|net/netmon/state.go) ;; *) echo 'Unexpected Tailscale modified file' >&2; exit 1 ;; esac
done
TS_ACTUAL=$({
    git -C "$TS_BUILD" diff --no-ext-diff --full-index --binary --unified=3 \
        --diff-algorithm=myers --no-indent-heuristic --src-prefix=a/ --dst-prefix=b/ HEAD -- ipn/store/stores.go
    git -C "$TS_BUILD" diff --no-ext-diff --full-index --binary --unified=3 \
        --diff-algorithm=myers --no-indent-heuristic --src-prefix=a/ --dst-prefix=b/ HEAD -- ipn/localapi/localapi.go net/netmon/netmon.go net/netmon/state.go
} | sha256sum | cut -d' ' -f1)
[ "$TS_ACTUAL" = "$TS_PATCH_HASH" ] || { echo 'Unexpected Tailscale patch-tree changes' >&2; exit 1; }
TS_TEST=ipn/store/persistence_durable_test.go
TS_UNTRACKED=$(git -C "$TS_BUILD" ls-files --others --exclude-standard)
printf '%s\n' "$TS_UNTRACKED" | while IFS= read -r path; do
    case "$path" in ''|"$TS_TEST"|net/netmon/wan_policy_test.go) ;; *) echo 'Unexpected Tailscale source files' >&2; exit 1 ;; esac
done
cp "$BSP/tests/tailscale-filestore-durable.go" "$TS_BUILD/$TS_TEST"
cp "$BSP/tests/tailscale-wan-link.go" "$TS_BUILD/net/netmon/wan_policy_test.go"
(cd "$TS_BUILD"; GOTOOLCHAIN=local GOWORK=off go test ./ipn/store ./net/netmon -run 'TestPersistentWriteFailureKeepsConfirmedCache|TestWANCarrierPolicy' -count=1)
# Keep the routing features exposed by the UI. The upstream extra-small
# preset omits exit-node use, subnet advertisement and accepted routes.
TS_FEATURES=osrouter,nattraversal,useexitnode,advertiseexitnode,advertiseroutes,useroutes,routecheck,dns,health
TS_TAGS=$(cd "$WORK/tailscale" && GOWORK=off GOTOOLCHAIN=local \
    go run ./cmd/featuretags --min --add="$TS_FEATURES")
TS_TAGS="$TS_TAGS,ts_include_cli"
TS_CACHE=$(printf '%s\n%s\n%s\n' "$TS_TAGS" "$(go version)" "$TS_PATCH_HASH" | sha256sum | cut -d' ' -f1)
TS_MARKER="$WORK/.tailscale-routing-$TSCOMMIT-$TS_CACHE"
if [ ! -f "$TS_MARKER" ] || [ ! -x "$WORK/tailscaled" ]; then
    (cd "$TS_BUILD"
        CGO_ENABLED=0 GOOS=linux GOARCH=mips GOMIPS=softfloat GOWORK=off \
            GOTOOLCHAIN=local TAGS="$TS_TAGS" \
            ./build_dist.sh --strip -o "$WORK/tailscaled.next" ./cmd/tailscaled)
    mv "$WORK/tailscaled.next" "$WORK/tailscaled"
    touch "$TS_MARKER"
fi
# Never reuse a cached executable that omits a required routing feature.
TS_METADATA=$(go version -m "$WORK/tailscaled")
case "$TS_METADATA" in
    *ts_omit_useexitnode*|*ts_omit_advertiseexitnode*|*ts_omit_advertiseroutes*|*ts_omit_useroutes*|*ts_omit_osrouter*|*ts_omit_dns,*|*ts_omit_health,*)
        echo 'Refusing Tailscale executable with routing features omitted' >&2
        exit 1 ;;
esac
install -m 0755 "$WORK/tailscaled" "$OUT/usr/sbin/tailscaled"
ln -sfn ../sbin/tailscaled "$OUT/usr/bin/tailscale"
