#!/bin/sh
#
# Moves the debug information out of a package into an archive beside it, so
# that the download is small and a tester's crash can still be read: unpack
# both in one place and gdb finds the .debug files where they lie.
#
# Usage: split-debug.sh <package.tar.gz or package.zip>
#
# Runs under MSYS2 as well. cmake does the packing because it is there and
# reads both formats.

set -eu

package="$(realpath "${1:?usage: split-debug.sh <package>}")"

case "$package" in
    *.tar.gz) ext=.tar.gz; write="czf" ;;
    *.zip)    ext=.zip;    write="cf" ;;
    *)        echo "split-debug.sh: not a .tar.gz or .zip: $package" >&2
              exit 1 ;;
esac

work="$(mktemp -d "$(dirname "$package")/split.XXXXXX")"
trap 'rm -rf "$work"' EXIT
mkdir "$work/debug"
cd "$work"

cmake -E tar xf "$package"
top="$(ls -d thinksynth-*)"

find "$top" -type f \( -perm -u+x -o -name '*.so*' -o -name '*.dll' \
                       -o -name '*.exe' \) > files

while read -r path; do
    objdump -h "$path" 2>/dev/null | grep -q '\.debug_info' || continue

    mkdir -p "debug/$(dirname "$path")"
    objcopy --only-keep-debug "$path" "debug/$path.debug"
    objcopy --strip-debug --add-gnu-debuglink="debug/$path.debug" "$path"
    echo "$path"
done < files > split

find "$top" -name '*.a' -exec strip --strip-debug {} +

if ! grep -q 'thinksynth\(\.exe\)\{0,1\}$' split; then
    echo "split-debug.sh: no debug information in the program itself" >&2
    exit 1
fi

if [ "$ext" = .zip ]; then
    cmake -E tar "$write" "$package" --format=zip "$top"
else
    cmake -E tar "$write" "$package" "$top"
fi

(cd debug && cmake -E tar cJf "${package%"$ext"}-debug.tar.xz" "$top")

echo "$(wc -l < split) files split"
