#!/usr/bin/env bash
# Installs packages: run only in a fresh disposable job container, as root.
set -euo pipefail
die() { echo "$*" >&2; exit 1; }
[[ $# = 4 ]] || die "usage: $0 DEB_DIR UPGRADE_DIR VCPKG_TRIPLET_PREFIX normal|burrow|ursa"
[[ $EUID = 0 && ( -e /.dockerenv || -e /run/.containerenv ) ]] ||
  die 'use a disposable root container; refusing to install on the host'
dir=$(realpath "$1")
upgrade=$(realpath "$2")
deps=$(realpath "$3")
case "$4" in
  normal) prefix=iroha ;;
  burrow|ursa) prefix=iroha-$4 ;;
  *) die "unknown variant: $4" ;;
esac
consumer=$(dirname "$(realpath "$0")")/sdk-consumer
work=$PWD/.deb-qualification-$$
mkdir -m 700 -- "$work"
trap 'rm -rf -- "$work"' EXIT

# Fail on missing, stale or mixed build artifacts. Filenames as well as
# control identities must remain distinct when collecting feature variants.
shopt -s nullglob
debs=("$dir"/*.deb)
[[ ${#debs[@]} = 3 ]] || die "expected three component packages in $dir"
build_version=
for component in irohad iroha_shepherd iroha_lib_sdk; do
  files=("$dir"/*-"$component".deb)
  [[ ${#files[@]} = 1 ]] || die "expected one $component package"
  file=${files[0]}
  [[ $(dpkg-deb -f "$file" Package) = "$prefix-$component" ]] ||
    die "wrong package identity: $file"
  version=$(dpkg-deb -f "$file" Version)
  [[ ${file##*/} = "$prefix-$version-Linux-$component.deb" ]] ||
    die "wrong variant or version in filename: $file"
  [[ -z $build_version || $version = "$build_version" ]] || die "mixed package versions"
  build_version=$version
done
echo "Qualified DEB identities: $prefix ({irohad,iroha_shepherd,iroha_lib_sdk}) $build_version"

# Only the package supplies Iroha headers, generated schema and archive.
# The separate CMake project uses the matching third-party ABI from vcpkg.
dpkg-deb -x "$dir/$prefix-$build_version-Linux-iroha_lib_sdk.deb" "$work/sdk"
cmake -S "$consumer" -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$deps" -DSDK_PREFIX="$work/sdk/usr" -DSDK_VARIANT="$4"
cmake --build "$work/build"
"$work/build/consumer"

package=$prefix-irohad
if dpkg-query -W -f='${db:Status-Status}' "$package" 2>/dev/null | grep -qx installed; then
  die "$package is already installed; start a fresh container"
fi
mkdir -- "$work/sources.list.d"
touch "$work/sources.list"
for version in '1.6.1~rc2' '1.6.1'; do
  files=("$upgrade"/*/"$prefix-$version-Linux-irohad.deb")
  [[ ${#files[@]} = 1 ]] || die "expected one daemon package for $version"
  [[ $(dpkg-deb -f "${files[0]}" Package) = "$package" ]] || die "wrong daemon package"
  # With -y, apt rejects a downgrade. Never force it or remove the RC.
  apt-get -y --no-install-recommends -o "Dir::Etc::sourcelist=$work/sources.list" \
    -o "Dir::Etc::sourceparts=$work/sources.list.d" install "${files[0]}"
  [[ $(dpkg-query -W -f='${db:Status-Status} ${Version}' "$package") = "installed $version" ]] ||
    die "installation did not yield $package $version"
  /usr/bin/irohad --version
done
echo "APT upgrade: $package 1.6.1~rc2 -> 1.6.1"
