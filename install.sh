#!/bin/sh
# Starts scripts/setup.py on Linux. Gets git and Python first, and clones Mosaic into ~/Mosaic (or
# $MOSAIC_DIR) when this is not a file of a checkout:
#   curl -fsSL https://raw.githubusercontent.com/Ayxanb/Mosaic/main/install.sh | sh
# In a checkout, with any options of setup.py:
#   ./install.sh --check
set -eu

fail() {
  echo "install: $*" >&2
  exit 1
}

main() {
  [ "$(uname -s)" = Linux ] || fail "this is for Linux. On Windows use install.ps1; macOS is not supported"

  if ! command -v git >/dev/null || ! command -v python3 >/dev/null; then
    command -v apt-get >/dev/null || fail "install git and Python 3.11 or newer, then run this again"
    sudo=
    [ "$(id -u)" -eq 0 ] || sudo=sudo
    $sudo apt-get update
    $sudo apt-get install -y --no-install-recommends ca-certificates git python3
  fi
  python3 -c 'import sys; sys.exit(sys.version_info < (3, 11))' ||
    fail "$(python3 --version) is too old; Mosaic needs Python 3.11, as in Ubuntu 24.04 or Debian 13"

  # A script from a pipe has no directory of its own.
  case $0 in
  */install.sh | install.sh) repo=$(cd "$(dirname "$0")" && pwd) ;;
  *) repo= ;;
  esac
  if [ -z "$repo" ] || [ ! -f "$repo/scripts/setup.py" ]; then
    repo=${MOSAIC_DIR:-$HOME/Mosaic}
    if [ -f "$repo/scripts/setup.py" ]; then
      echo "Updating $repo"
      git -C "$repo" pull --ff-only || echo "$repo was not updated; going on with what is there."
    else
      git clone https://github.com/Ayxanb/Mosaic.git "$repo" || fail "Mosaic could not be cloned into $repo"
    fi
  fi
  # The pipe that this script came from is no input for the programs it starts.
  python3 "$repo/scripts/setup.py" "$@" </dev/null
}

# Last, so that a download that breaks off runs nothing.
main "$@"
