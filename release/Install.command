#!/bin/bash
# Namestitev P6 Overlay efektov za Resolume Arena in Avenue (dvoklik v Finderju).
#
# Namesti vse P6 Overlay bundle, ki ležijo poleg te datoteke, v mapo Extra
# Effects vsake nameščene aplikacije: ~/Documents/Resolume Arena/Extra Effects
# in ~/Documents/Resolume Avenue/Extra Effects (kateri obstajata). Če ne obstaja
# nobena, ustvari mapo za Arena.
# Postopek za vsak bundle: kopija z ditto v začasno mapo znotraj cilja,
# odstranitev karantene prenosa (bundli so ad-hoc podpisani, ne notarizirani),
# preverba podpisa; šele nato gre starejša kopija v Koš (če macOS to zavrne,
# v ~/Documents/Resolume <app>/Replaced Plugins; nikoli ne briše) in nova pride
# na njeno mesto. Ob vsaki napaki stara kopija ostane, kjer je. Na koncu
# opozori na druge kopije istih efektov v drugih mapah, ki jih aplikaciji
# pregledata (PluginDirectories v nastavitvah); teh se ne dotakne.
# Sporočila uporabniku so v angleščini.
set -u

# Ob koncu počaka na Enter, da okno Terminala ne izgine pred branjem.
finish() {
	echo
	read -r -p "Press Enter to close this window." _ || true
	exit "$1"
}

# Pot, ki se je ne da odpreti ali prebrati, je pogosto le brez dovoljenja:
# Terminal potrebuje dostop do map Downloads / Documents.
permission_hint() {
	echo "macOS may be blocking Terminal from this folder. Allow it when asked, or in"
	echo "System Settings > Privacy & Security > Files and Folders (Terminal: Downloads"
	echo "and Documents), then run the installer again."
}

# Prave poti (pwd -P razreši simbolne povezave), tudi s presledki.
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)" || {
	echo "Could not open the folder of this installer."
	permission_hint
	finish 1
}
TRASH="$HOME/.Trash"
APPS=("Resolume Arena" "Resolume Avenue")

# Samo znana imena P6 Overlay bundlov: skripta ne namesti ničesar drugega.
NAMES=(BlobTrack Datamosh Difference Displace Film Glass LumaHeat LumaLines LumaPoints Painting PixelSort SlitScan)

echo "P6 Overlay effects for Resolume - installer"
echo

found=()
for name in "${NAMES[@]}"; do
	if [ -d "$HERE/$name.bundle" ]; then
		found+=("$name")
	fi
done
if [ "${#found[@]}" -eq 0 ]; then
	echo "No P6 Overlay bundles found next to this installer ($HERE)."
	echo "Unzip the whole download and run Install.command from that folder."
	permission_hint
	finish 1
fi

# Ciljne mape: Extra Effects vsake aplikacije, ki jo ima uporabnik.
target_paths=()
for app in "${APPS[@]}"; do
	if [ -d "$HOME/Documents/$app/Extra Effects" ]; then
		target_paths+=("$HOME/Documents/$app/Extra Effects")
	fi
done
if [ "${#target_paths[@]}" -eq 0 ]; then
	target_paths=("$HOME/Documents/Resolume Arena/Extra Effects")
fi

if pgrep -xq "Arena" || pgrep -xq "Avenue"; then
	echo "WARNING: Resolume is running. Quit it first, or restart it after installing:"
	echo "the effects appear only after a restart."
	echo
fi

stamp="$(date +%Y-%m-%d-%H%M%S)"
any_failed=0
set_aside_dirs=()
targets=()

# Prosto, enolično ime "<mapa>/<ime> <čas>[ PID-n].bundle".
unique_path() {
	local dir="$1" base="$2" candidate n=2
	candidate="$dir/$base $stamp.bundle"
	while [ -e "$candidate" ] || [ -L "$candidate" ]; do
		candidate="$dir/$base $stamp $$-$n.bundle"
		n=$((n + 1))
	done
	printf '%s\n' "$candidate"
}

# Staro kopijo premakne v Koš; če macOS to zavrne (Terminal brez dostopa do
# Koša), v mapo $3 (Replaced Plugins, zunaj vseh map z vtičniki). Nikoli ne
# briše. Izpiše, kam je šla; vrne 1, če premik ni uspel nikamor.
move_aside() {
	local path="$1" name="$2" replaced="$3" dest
	if mkdir -p "$TRASH" 2>/dev/null; then
		dest="$(unique_path "$TRASH" "$name")"
		if mv "$path" "$dest" 2>/dev/null; then
			echo "the Trash"
			return 0
		fi
	fi
	mkdir -p "$replaced" 2>/dev/null || return 1
	dest="$(unique_path "$replaced" "$name")"
	if mv "$path" "$dest" 2>/dev/null; then
		echo "$replaced"
		return 0
	fi
	return 1
}

# Namesti vse najdene bundle v eno ciljno mapo ($1 = pot, kot jo vidi uporabnik).
install_into() {
	local target_path="$1" target replaced name src dst stage new where note ok=0
	echo "Installing into: $target_path"
	if ! mkdir -p "$target_path" 2>/dev/null; then
		echo "  FAILED  could not create the folder"
		permission_hint
		any_failed=1
		return
	fi
	target="$(cd "$target_path" 2>/dev/null && pwd -P)" || {
		echo "  FAILED  could not open the folder"
		permission_hint
		any_failed=1
		return
	}
	targets+=("$target")
	replaced="$(dirname "$target")/Replaced Plugins"

	# Zip je bil razpakiran kar v to mapo: bundli so že na mestu, zato jih ne
	# premikamo, samo odstranimo karanteno in preverimo podpis.
	if [ "$HERE" = "$target" ]; then
		for name in "${found[@]}"; do
			dst="$target/$name.bundle"
			xattr -dr com.apple.quarantine "$dst" 2>/dev/null || true
			if codesign --verify --deep --strict "$dst" 2>/dev/null; then
				echo "  OK      $name.bundle (already here, checked in place)"
				ok=$((ok + 1))
			else
				echo "  FAILED  $name: the signature does not verify (damaged download?)"
				any_failed=1
			fi
		done
		echo "  $ok of ${#found[@]} effect(s) ready."
		return
	fi

	for name in "${found[@]}"; do
		src="$HERE/$name.bundle"
		dst="$target/$name.bundle"
		# Začasna mapa v cilju: končni premik je na istem disku in hiter.
		stage="$(mktemp -d "$target/.p6-install.XXXXXX")" || {
			echo "  FAILED  $name: could not create a temporary folder here"
			any_failed=1
			continue
		}
		new="$stage/$name.bundle"
		if ! ditto "$src" "$new"; then
			echo "  FAILED  $name: copy failed, the old copy (if any) is unchanged"
			rm -rf "$stage"
			any_failed=1
			continue
		fi
		xattr -dr com.apple.quarantine "$new" 2>/dev/null || true
		if ! codesign --verify --deep --strict "$new" 2>/dev/null; then
			echo "  FAILED  $name: the signature does not verify (damaged download?), the old copy (if any) is unchanged"
			rm -rf "$stage"
			any_failed=1
			continue
		fi
		note=""
		where=""
		# Starejša kopija (ali simbolna povezava) gre na stran pod enoličnim imenom.
		if [ -e "$dst" ] || [ -L "$dst" ]; then
			if ! where="$(move_aside "$dst" "$name" "$replaced")"; then
				echo "  FAILED  $name: could not move the old copy out of the way, it is unchanged"
				rm -rf "$stage"
				any_failed=1
				continue
			fi
			if [ "$where" != "the Trash" ]; then
				set_aside_dirs+=("$where")
			fi
			note=" (old copy moved to $where)"
		fi
		if ! mv "$new" "$dst"; then
			echo "  FAILED  $name: could not move the new copy into place; the old copy is in ${where:-its old place}"
			rm -rf "$stage"
			any_failed=1
			continue
		fi
		rmdir "$stage" 2>/dev/null || true
		echo "  OK      $name.bundle$note"
		ok=$((ok + 1))
	done
	echo "  $ok of ${#found[@]} effect(s) installed."
}

for target_path in "${target_paths[@]}"; do
	install_into "$target_path"
	echo
done

# Ali je pot ena od ciljnih map?
is_target() {
	local t
	for t in "${targets[@]-}"; do
		[ "$t" = "$1" ] && return 0
	done
	return 1
}

# Druge mape, ki jih Arena ali Avenue pregledata (nastavitve, PluginDirectories):
# če je tam še ena kopija istega efekta (isto ime ali isti CFBundleIdentifier,
# npr. razvojna kopija), se lahko naloži katerakoli. Samo opozorimo.
duplicates=0
our_ids=()
for name in "${found[@]}"; do
	our_ids+=("$(/usr/libexec/PlistBuddy -c "Print CFBundleIdentifier" "$HERE/$name.bundle/Contents/Info.plist" 2>/dev/null)")
done
checked="|"
for app in "${APPS[@]}"; do
	config="$HOME/Documents/$app/Preferences/config.xml"
	[ -f "$config" ] || continue
	while IFS= read -r folder; do
		[ -n "$folder" ] && [ -d "$folder" ] || continue
		real="$(cd "$folder" 2>/dev/null && pwd -P)" || continue
		is_target "$real" && continue
		# Mapo, nastavljeno v obeh aplikacijah, pregledamo enkrat.
		case "$checked" in *"|$real|"*) continue ;; esac
		checked="$checked$real|"
		while IFS= read -r other; do
			other_name="$(basename "$other" .bundle)"
			other_id="$(/usr/libexec/PlistBuddy -c "Print CFBundleIdentifier" "$other/Contents/Info.plist" 2>/dev/null)"
			i=0
			for name in "${found[@]}"; do
				if [ "$other_name" = "$name" ] || { [ -n "$other_id" ] && [ "$other_id" = "${our_ids[$i]}" ]; }; then
					echo "WARNING: ${app#Resolume } also scans \"$folder\", which has another copy of $name:"
					echo "  $other"
					duplicates=1
					break
				fi
				i=$((i + 1))
			done
		done < <(find "$real" -maxdepth 3 -name '*.bundle' -prune 2>/dev/null)
	done < <(awk '
		/<ParamStrings name="PluginDirectories">/ { p = 1; next }
		p && /<\/ParamStrings>/ { exit }
		p && match($0, /value="[^"]*"/) { print substr($0, RSTART + 7, RLENGTH - 8) }
	' "$config" | sed -e 's/&quot;/"/g' -e "s/&apos;/'/g" -e 's/&lt;/</g' -e 's/&gt;/>/g' -e 's/&amp;/\&/g')
done
if [ "$duplicates" = 1 ]; then
	echo "Resolume may load either copy of an effect listed above. Remove the one you do not"
	echo "want (or remove that folder in Resolume's Preferences, Video), then restart."
	echo
fi

if [ "${#set_aside_dirs[@]}" -gt 0 ]; then
	echo "macOS did not allow moving old copies to the Trash; they are in:"
	printf '%s\n' "${set_aside_dirs[@]}" | sort -u | sed 's/^/  /'
	echo "You can delete them once the new effects work."
	echo
fi
if [ "$any_failed" = 1 ]; then
	echo "Some effects were not installed (see FAILED above). INSTALL.txt has the manual steps."
	finish 1
fi
echo "Done. Restart Resolume. The effects are under Effects as \"P6 Overlay ...\"."
finish 0
