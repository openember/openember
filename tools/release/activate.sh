#!/bin/sh
# One entry for installation, product instance preparation and activation.
set -eu
oe_bundle=$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0")")" && pwd -P)
exec "$oe_bundle/install.sh" setup "$@"
