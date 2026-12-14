#!/usr/bin/env bash
# Linux port of tools/Build-Web.ps1 -LocalPreview: builds build/preview/index.html.
# Usage: tools/build-web.sh   (set FM1_WASI_SDK to reuse an extracted WASI SDK 27)
set -euo pipefail
ROOT="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
CACHE="$ROOT/build/tools"
WASI_SDK="${FM1_WASI_SDK:-$CACHE/wasi-sdk-27.0-x86_64-linux}"
ARCHIVE="$CACHE/wasi-sdk-27.0-x86_64-linux.tar.gz"
EXPECTED=b7d4d944c88503e4f21d84af07ac293e3440b1b6210bfd7fe78e0afd92c23bc2

if [[ ! -x "$WASI_SDK/bin/clang" ]]; then
    [[ -n "${FM1_WASI_SDK:-}" ]] && { echo "FM1_WASI_SDK has no bin/clang" >&2; exit 1; }
    mkdir -p "$CACHE"
    if [[ ! -f "$ARCHIVE" ]] || [[ "$(sha256sum "$ARCHIVE" | cut -d' ' -f1)" != "$EXPECTED" ]]; then
        echo "Downloading WASI SDK 27"
        /usr/bin/curl --fail --location --retry 2 --output "$ARCHIVE" \
            https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-27/wasi-sdk-27.0-x86_64-linux.tar.gz
    fi
    [[ "$(sha256sum "$ARCHIVE" | cut -d' ' -f1)" == "$EXPECTED" ]] || { echo "WASI SDK SHA-256 mismatch" >&2; exit 1; }
    /usr/bin/tar -xzf "$ARCHIVE" -C "$CACHE"
fi

OUT="$ROOT/build/web"; mkdir -p "$OUT"
WASM="$OUT/simulator.wasm"
mapfile -t SOURCES < <(cd "$ROOT" && find app web third_party/synth -name '*.c' -not -path 'app/board/*' | LC_ALL=C sort)
INCLUDES=()
for d in web/engine web/synth third_party/synth sdk/include app/synth app; do INCLUDES+=("-I$ROOT/$d"); done

echo "Compile the browser application"
"$WASI_SDK/bin/clang" --sysroot="$WASI_SDK/share/wasi-sysroot" \
    -std=c11 -O2 -fwrapv -fno-fast-math -ffp-contract=off \
    -DFM1_HOST_TEST -DFM1_OPEN_WEB -Wall -Wextra -Werror \
    -Wno-unused-function -Wno-array-parameter -mexec-model=reactor \
    "${INCLUDES[@]}" "${SOURCES[@]/#/$ROOT/}" \
    -Wl,--strip-all -Wl,-z,stack-size=131072 -Wl,--initial-memory=4194304 -Wl,--max-memory=33554432 \
    -o "$WASM"

/usr/bin/python3 -I - "$ROOT" "$WASM" <<'PY'
import base64, hashlib, html, json, re, sys, pathlib
root, wasm = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
read = lambda p: (root / p).read_text(encoding="utf-8")
m = re.search(r'(?m)^#define FM1_RELEASE_VERSION "(V(?:0[1-9]|[1-9][0-9]{1,2}))"\s*$', read("app/version.h"))
if not m: sys.exit("Set FM1_RELEASE_VERSION in app/version.h.")
data = wasm.read_bytes()
sha = hashlib.sha256(data).hexdigest()
sim = json.dumps({"schema": 1, "release_version": m.group(1), "sha256": sha, "source_sha256": sha,
                  "sample_bank": "synthesized-demo", "data": base64.b64encode(data).decode()}, separators=(",", ":"))
web = read("sdk/Update.html.in")
web = re.sub(r'<a\b[^>]*href="/\*FM1_SOURCE_URL\*/"[^>]*>(.*?)</a>', r'<span>\1 (local preview)</span>', web)
notices = ["APP: GPLv3 with the FM1 SDK linking exception; no warranty. SDK and firmware resources have "
           "separate redistribution terms in THIRD_PARTY.md. Source: "]
for f in ("THIRD_PARTY.md", "LICENSE.md"):
    notices.append(f"\n===== {f} =====\n" + read(f))
rep = {
    "/*FM1_SOURCE_URL*/": "",
    "/*FM1_PAYLOAD*/": "const FM1_PACKAGE = null;",
    "/*FM1_SIMULATOR*/": "const FM1_SIMULATOR = " + sim + ";",
    "/*FM1_I18N*/": read("sdk/I18n.js"),
    "/*FM1_SCRIPT*/": read("sdk/WebUpdate.js"),
    "/*FM1_SIM_SCRIPT*/": read("sdk/Simulator.js"),
    "/*FM1_SAMPLE_SCRIPT*/": read("sdk/Samples.js"),
    "/*FM1_NOTICES*/": html.escape("\n".join(notices)),
}
for k, v in rep.items(): web = web.replace(k, v)
if re.search(r'/\*FM1_[A-Z_]+\*/', web): sys.exit("Unexpanded HTML placeholder.")
out = root / "build/preview/index.html"
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text(web, encoding="utf-8")
print(f"Preview: {out}")
PY
