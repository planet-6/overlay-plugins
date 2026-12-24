#!/bin/sh
# Pripravi datoteke za izdajo na GitHubu (ne naredi oznake in ne objavi ničesar).
#
#   scripts/make_release.sh <version> [--skip-tests] [--allow-dirty]   npr. v1.0.0
#
# Z neuveljavljenimi spremembami v delovnem drevesu skripta ne teče, razen z
# --allow-dirty (izdaja naj bo zgrajena iz commita, ki ga označimo).
#
# Za vsak efekt:
#   - gradnja v ločeni mapi <Efekt>/build-release (navadne build/ mape, katerih
#     bundli so povezani v Arena, ostanejo nedotaknjene): Release, univerzalno
#     arm64 + x86_64, macOS 11+, shaderji v Contents/Resources/shaders
#     (P6_RELEASE_BUNDLE), različica v Info.plist = <version>;
#   - ad-hoc podpis in preverba (lipo -archs, codesign --verify --deep --strict,
#     Info.plist, število shaderjev);
#   - preizkus samega bundla z gostiteljem scripts/bundle_smoke.cpp (arm64 in,
#     če je nameščena Rosetta, še x86_64);
#   - testna zbirka efekta (tools/run_tests.sh), razen z --skip-tests.
# Nato dist/<version>/: zip na efekt, zip z vsemi (P6-Overlay-<version>-macOS.zip),
# vsak z bundli, Install.command, INSTALL.txt in USER-GUIDE.md; zraven SHA256SUMS in
# RELEASE_NOTES.md (iz release/notes/<version>.md).
set -eu

usage() {
	echo "usage: $0 <version, e.g. v1.0.0> [--skip-tests] [--allow-dirty]" >&2
	exit 2
}

VERSION=""
RUN_TESTS=1
ALLOW_DIRTY=0
for arg in "$@"; do
	case "$arg" in
	--skip-tests) RUN_TESTS=0 ;;
	--allow-dirty) ALLOW_DIRTY=1 ;;
	-*) usage ;;
	*) [ -z "$VERSION" ] || usage; VERSION="$arg" ;;
	esac
done
[ -n "$VERSION" ] || usage

# Oznaka je vedno z "v" (v1.0.0), Info.plist dobi samo številke (1.0.0).
NUMBER="${VERSION#v}"
TAG="v$NUMBER"
if ! printf '%s\n' "$NUMBER" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$'; then
	echo "version must look like v1.2.3, got '$VERSION'" >&2
	exit 2
fi

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

# Mapa efekta : ime v Arena (za ime zipa in razdelek v README.md).
PLUGINS="Difference:Diff Film:Film Displace:Fluid SlitScan:Slit LumaHeat:Heat
Painting:Paint LumaLines:Lines LumaPoints:Point Datamosh:Mosh PixelSort:Sort
BlobTrack:Blobs Glass:Glass"

JOBS=4
NOTES="$ROOT/release/notes/$TAG.md"
INSTALL_TXT="$ROOT/release/INSTALL.txt"
INSTALLER="$ROOT/release/Install.command"
WORK="$ROOT/build-release"
DIST="$ROOT/dist/$TAG"
LOGS="$WORK/logs"

[ -f "$NOTES" ] || { echo "missing release notes: $NOTES" >&2; exit 1; }
[ -f "$INSTALL_TXT" ] || { echo "missing $INSTALL_TXT" >&2; exit 1; }
[ -f "$INSTALLER" ] || { echo "missing $INSTALLER" >&2; exit 1; }
[ -f "$ROOT/vendor/ffgl/CMakeLists.txt" ] || {
	echo "vendor/ffgl is empty: git submodule update --init" >&2
	exit 1
}
if [ -n "$(git status --porcelain 2>/dev/null)" ]; then
	if [ "$ALLOW_DIRTY" = 1 ]; then
		echo "WARNING: the working tree has uncommitted changes; the release is built from them (--allow-dirty)."
	else
		echo "the working tree has uncommitted changes; commit them or pass --allow-dirty" >&2
		exit 1
	fi
fi

# Vse izdajne mape najprej počistimo, da v izdajo ne pride nič starega.
rm -rf "$WORK"
for entry in $PLUGINS; do
	rm -rf "$ROOT/${entry%%:*}/build-release"
done
mkdir -p "$LOGS"

fail() {
	echo "FAILED: $*" >&2
	exit 1
}

# Izpiše razdelek README.md od vrstice $1 do naslednjega naslova ravni $2
# ("## " ali "### ") ali višje.
readme_section() {
	awk -v start="$1" -v level="$2" '
		$0 == start { p = 1; next }
		p && /^## / { exit }
		p && level == "###" && /^### / { exit }
		p { print }
	' "$ROOT/README.md"
}

# Navodila za uporabo v zipu: splošni del README razdelka "Using the effects"
# in razdelek efekta $1 (prazno = vsi efekti).
write_guide() {
	short="$1"
	out="$2"
	general=$(readme_section "## Using the effects" "###")
	[ -n "$general" ] || fail "README.md has no '## Using the effects' section"
	{
		if [ -n "$short" ]; then
			echo "# P6 Overlay $short $TAG - user guide"
		else
			echo "# P6 Overlay $TAG - user guide"
		fi
		echo
		echo "Source, issues and updates: https://github.com/planet-6/overlay-plugins"
		echo "Installation: see INSTALL.txt next to this file."
		echo
		if [ -n "$short" ]; then
			printf '%s\n\n' "$general"
			section=$(readme_section "### P6 Overlay $short" "###")
			[ -n "$section" ] || fail "README.md has no '### P6 Overlay $short' section"
			echo "## P6 Overlay $short"
			printf '%s\n' "$section"
		else
			readme_section "## Using the effects" "##"
		fi
	} >"$out"
}

# Gostitelj za preizkus bundlov: univerzalen, da lahko preveri obe rezini.
SMOKE="$WORK/bundle_smoke"
echo "== building the bundle smoke host"
clang++ -std=c++17 -O1 -Wall -Wextra -Wno-deprecated-declarations \
	-arch arm64 -arch x86_64 \
	-I"$ROOT/vendor/ffgl/source/lib" \
	"$ROOT/scripts/bundle_smoke.cpp" \
	-framework OpenGL -framework CoreFoundation \
	-o "$SMOKE"
ROSETTA=0
if arch -x86_64 /usr/bin/true 2>/dev/null; then
	ROSETTA=1
fi

for entry in $PLUGINS; do
	plugin="${entry%%:*}"
	short="${entry#*:}"
	build="$ROOT/$plugin/build-release"
	bundle="$build/$plugin.bundle"
	exe="$bundle/Contents/MacOS/$plugin"
	echo "== $plugin (P6 Overlay $short)"

	rm -rf "$build"
	cmake -S "$ROOT/$plugin" -B "$build" \
		-DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
		-DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
		-DP6_RELEASE_BUNDLE=ON \
		-DP6_OVERLAY_VERSION="$NUMBER" \
		>"$LOGS/$plugin-configure.log" 2>&1 ||
		{ tail -20 "$LOGS/$plugin-configure.log"; fail "$plugin configure"; }
	cmake --build "$build" --target "$plugin" -j "$JOBS" \
		>"$LOGS/$plugin-build.log" 2>&1 ||
		{ tail -30 "$LOGS/$plugin-build.log"; fail "$plugin build"; }

	codesign --force --deep --sign - --timestamp=none "$bundle" \
		>"$LOGS/$plugin-codesign.log" 2>&1 ||
		{ cat "$LOGS/$plugin-codesign.log"; fail "$plugin codesign"; }
	codesign --verify --deep --strict --verbose=2 "$bundle" \
		>>"$LOGS/$plugin-codesign.log" 2>&1 ||
		{ cat "$LOGS/$plugin-codesign.log"; fail "$plugin signature does not verify"; }

	[ -f "$exe" ] || fail "$plugin: no executable at $exe"
	archs=$(lipo -archs "$exe" 2>&1) || fail "$plugin: lipo could not read $exe: $archs"
	case " $archs " in *" arm64 "*) ;; *) fail "$plugin has no arm64 slice ($archs)" ;; esac
	case " $archs " in *" x86_64 "*) ;; *) fail "$plugin has no x86_64 slice ($archs)" ;; esac

	plist="$bundle/Contents/Info.plist"
	short_version=$(/usr/libexec/PlistBuddy -c "Print CFBundleShortVersionString" "$plist" 2>&1) ||
		fail "$plugin: cannot read CFBundleShortVersionString: $short_version"
	bundle_version=$(/usr/libexec/PlistBuddy -c "Print CFBundleVersion" "$plist" 2>&1) ||
		fail "$plugin: cannot read CFBundleVersion: $bundle_version"
	[ "$short_version" = "$NUMBER" ] && [ "$bundle_version" = "$NUMBER" ] ||
		fail "$plugin Info.plist version $short_version / $bundle_version, expected $NUMBER"

	# V izdajnem binarnem ne sme ostati nobena absolutna pot s tega Maca
	# (npr. izvorna mapa shaderjev): na drugem Macu je ne bi bilo.
	strings -a "$exe" >"$LOGS/$plugin-strings.txt" || fail "$plugin: strings failed on $exe"
	if grep -Eq '/Users/|/private/|/Volumes/' "$LOGS/$plugin-strings.txt"; then
		grep -E '/Users/|/private/|/Volumes/' "$LOGS/$plugin-strings.txt" | head -5
		fail "$plugin: the release binary contains an absolute path from this Mac"
	fi

	wanted=$(find "$ROOT/$plugin/shaders" -type f \( -name '*.vert' -o -name '*.frag' -o -name '*.glsl' \) | wc -l | tr -d ' ')
	shipped=$(find "$bundle/Contents/Resources/shaders" -type f 2>/dev/null | wc -l | tr -d ' ')
	[ "$wanted" = "$shipped" ] || fail "$plugin ships $shipped shaders, the source has $wanted"

	"$SMOKE" "$bundle" 60 >"$LOGS/$plugin-smoke-arm64.log" 2>&1 ||
		{ cat "$LOGS/$plugin-smoke-arm64.log"; fail "$plugin bundle smoke test (arm64)"; }
	smoke="arm64"
	if [ "$ROSETTA" = 1 ]; then
		arch -x86_64 "$SMOKE" "$bundle" 30 >"$LOGS/$plugin-smoke-x86_64.log" 2>&1 ||
			{ cat "$LOGS/$plugin-smoke-x86_64.log"; fail "$plugin bundle smoke test (x86_64 under Rosetta)"; }
		smoke="arm64 + x86_64 (Rosetta)"
	fi
	echo "   built $archs, signed, $shipped shaders, version $NUMBER, host smoke test OK on $smoke"

	if [ "$RUN_TESTS" = 1 ]; then
		# Testi tečejo eden za drugim (SlitScan ~2 min), izhod gre v log.
		if sh "$ROOT/$plugin/tools/run_tests.sh" >"$LOGS/$plugin-tests.log" 2>&1; then
			echo "   tests: $(grep -E 'checks?, [0-9]+ (failure|failed)' "$LOGS/$plugin-tests.log" | tail -1)"
		else
			tail -30 "$LOGS/$plugin-tests.log"
			fail "$plugin tests (full log: $LOGS/$plugin-tests.log)"
		fi
	fi
done

echo "== packaging dist/$TAG"
rm -rf "$DIST"
mkdir -p "$DIST"
STAGE="$WORK/stage"
rm -rf "$STAGE"
mkdir -p "$STAGE"

# ditto ohrani podpis bundla. Razširjenih atributov (npr. com.apple.provenance)
# v zip ne damo: kot ._* datoteke bi jih navaden unzip pustil v bundlu in
# codesign --verify bi padel. Zato xattr -cr na pripravljeni mapi in
# --norsrc --noextattr, na koncu pa preverba, da ._* v zipu ni.
zip_dir() {
	xattr -cr "$STAGE/$1"
	(cd "$STAGE" && ditto -c -k --norsrc --noextattr --noacl --keepParent "$1" "$DIST/$1.zip") ||
		fail "zipping $1"
	unzip -Z1 "$DIST/$1.zip" >"$WORK/zip-list.txt" || fail "cannot list $1.zip"
	if grep -Eq '(^|/)\._' "$WORK/zip-list.txt"; then
		fail "$1.zip contains AppleDouble ._ entries"
	fi
}

# Namestitveni program poleg bundlov, izvršljiv.
add_installer() {
	cp "$INSTALLER" "$1/Install.command"
	chmod 755 "$1/Install.command"
}

ALL="P6-Overlay-$TAG-macOS"
mkdir -p "$STAGE/$ALL"
for entry in $PLUGINS; do
	plugin="${entry%%:*}"
	short="${entry#*:}"
	name="P6-Overlay-$short-$TAG-macOS"
	mkdir -p "$STAGE/$name"
	ditto "$ROOT/$plugin/build-release/$plugin.bundle" "$STAGE/$name/$plugin.bundle"
	ditto "$ROOT/$plugin/build-release/$plugin.bundle" "$STAGE/$ALL/$plugin.bundle"
	cp "$INSTALL_TXT" "$STAGE/$name/INSTALL.txt"
	add_installer "$STAGE/$name"
	write_guide "$short" "$STAGE/$name/USER-GUIDE.md"
	zip_dir "$name"
done
cp "$INSTALL_TXT" "$STAGE/$ALL/INSTALL.txt"
add_installer "$STAGE/$ALL"
write_guide "" "$STAGE/$ALL/USER-GUIDE.md"
zip_dir "$ALL"

cp "$NOTES" "$DIST/RELEASE_NOTES.md"
(cd "$DIST" && shasum -a 256 -- *.zip >SHA256SUMS)

# Vsak zip na efekt razpakiran z navadnim unzip: bundle se podpisno preveri,
# Install.command je izvršljiv.
for entry in $PLUGINS; do
	plugin="${entry%%:*}"
	name="P6-Overlay-${entry#*:}-$TAG-macOS"
	CHECK="$WORK/unzip-check-$plugin"
	rm -rf "$CHECK"
	mkdir -p "$CHECK"
	unzip -q "$DIST/$name.zip" -d "$CHECK" || fail "unzip could not extract $name.zip"
	codesign --verify --deep --strict "$CHECK/$name/$plugin.bundle" 2>/dev/null ||
		fail "$plugin.bundle from $name.zip (unzip) does not verify"
	[ -x "$CHECK/$name/Install.command" ] || fail "Install.command in $name.zip is not executable"
done

# Zip z vsemi razpakiran kot pri uporabniku, z ditto (Finder) in z navadnim
# unzip; podpisi držijo, Install.command je izvršljiv.
for tool in ditto unzip; do
	CHECK="$WORK/unzip-check-$tool"
	rm -rf "$CHECK"
	mkdir -p "$CHECK"
	if [ "$tool" = ditto ]; then
		ditto -x -k "$DIST/$ALL.zip" "$CHECK" || fail "ditto could not extract $ALL.zip"
	else
		unzip -q "$DIST/$ALL.zip" -d "$CHECK" || fail "unzip could not extract $ALL.zip"
	fi
	count=0
	for bundle in "$CHECK/$ALL"/*.bundle; do
		codesign --verify --deep --strict "$bundle" 2>/dev/null ||
			fail "$(basename "$bundle") from $ALL.zip ($tool) does not verify"
		count=$((count + 1))
	done
	expected=$(printf '%s\n' $PLUGINS | wc -l | tr -d ' ')
	[ "$count" = "$expected" ] || fail "the all-in-one zip holds $count bundles, expected $expected"
	[ -x "$CHECK/$ALL/Install.command" ] || fail "Install.command is not executable after $tool"
done

echo "== done: $DIST"
ls -l "$DIST"
