#!/usr/bin/env bash
# Install the tools for `make -C sim formal` (docs/VERIFICATION.md,
# "Formal proofs") into deps/oss-cad-suite: Yosys, ABC, Bitwuzla and Yices
# of a pinned OSS CAD Suite. Does nothing if they are there already.
set -euo pipefail
cd "$(dirname "$0")/.."
DEST=deps/oss-cad-suite
RELEASE=2026-12-26
case "$(uname -s)-$(uname -m)" in
  Linux-x86_64)
    platform=linux-x64
    sha=f5146c87ac03e7c550fd46c953c4fd1f272763e5cfed21df6b4a980ca53acf50 ;;
  Darwin-arm64)
    platform=darwin-arm64
    sha=c7142463480056f315233a28c5f5235e11fc1456a0cc3ce88e26b79aec52aa3e ;;
  *) echo "no pinned OSS CAD Suite for $(uname -sm)" >&2; exit 1 ;;
esac
if [ "$(cat "$DEST/slop-release" 2>/dev/null)" = "$RELEASE" ]; then
  echo "$DEST is OSS CAD Suite $RELEASE already"
  exit 0
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -fsSL --retry 5 -o "$tmp/suite.tgz" \
  "https://github.com/YosysHQ/oss-cad-suite-build/releases/download/$RELEASE/oss-cad-suite-$platform-${RELEASE//-/}.tgz"
echo "$sha  $tmp/suite.tgz" | shasum -a 256 -c
mkdir "$tmp/suite"
tar -xzf "$tmp/suite.tgz" -C "$tmp/suite" --strip-components 1
# Only these four: the rest is large, and much of it needs Python.
rm -rf "$DEST"
mkdir -p "$DEST"/{bin,libexec,lib,share}
# Some are a script in bin that starts the program in libexec.
for file in {bin,libexec}/{yosys,yosys-abc,bitwuzla,yices-smt2} libexec/realpath; do
  if [ -e "$tmp/suite/$file" ]; then cp "$tmp/suite/$file" "$DEST/$file"; fi
done
find "$tmp/suite/lib" -maxdepth 1 ! -type d -exec cp -P {} "$DEST/lib/" \;
cp -R "$tmp/suite/lib/tcl8.6" "$DEST/lib/"
cp -R "$tmp/suite/share/yosys" "$DEST/share/"
cp -R "$tmp/suite/license" "$DEST/"
"$DEST/bin/yosys" --version
"$DEST/bin/bitwuzla" --version
"$DEST/bin/yices-smt2" --version
echo "$RELEASE" > "$DEST/slop-release"
