#!/usr/bin/env bash
# Generate test-only daemon packages via the same install rules and DEB
# generator as the release. Never change a tag, the build cache or a .deb.
set -euo pipefail
[[ $# = 2 || $# = 3 ]] || { echo "usage: $0 BUILD_DIR NEW_OUTPUT_DIR [RC_BUILD_DIR]" >&2; exit 2; }
final_config=$(realpath "$1/CPackConfig.cmake")
rc_config=$(realpath "${3:-$1}/CPackConfig.cmake")
mkdir -- "$2"
out=$(realpath "$2")
for version in 1.6.1.rc2 1.6.1; do
  config=$final_config
  [[ $version != 1.6.1.rc2 ]] || config=$rc_config
  cpack -G DEB --config "$config" -B "$out/$version" \
    -D "CPACK_PACKAGE_VERSION=$version" -D CPACK_COMPONENTS_ALL=irohad \
    -D CPACK_DEBIAN_COMPRESSION_TYPE=zstd
  rm -rf -- "$out/$version/_CPack_Packages"
done
