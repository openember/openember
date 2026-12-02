#!/bin/sh
# Pin the release, retain the shared lock across exec, start no hardware in --check.
set -eu
# Remove loader/development logging overrides before invoking helper programs.
unset LD_PRELOAD LD_LIBRARY_PATH OPENEMBER_READY_FD
for oe_key in $(env | sed -n 's/^\(OPENEMBER_LOG_[A-Za-z0-9_]*\)=.*/\1/p'); do unset "$oe_key"; done
oe_release=$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0")")" && pwd -P)
. "$oe_release/openember-release.sh"
oe_tools
oe_root= oe_check=no
while [ "$#" -gt 0 ]; do
    case $1 in
        --root) [ "$#" -ge 2 ] || oe_die '--root requires a path'; oe_root=$2; shift 2;;
        --check) oe_check=yes; shift;;
        *) oe_die "unknown runtime option: $1";;
    esac
done
[ -n "$oe_root" ] || oe_die '--root is required'
oe_root=$(CDPATH= cd -- "$oe_root" && pwd -P)
[ "$(dirname -- "$(dirname -- "$oe_release")")" = "$oe_root" ] && [ "$(basename -- "$(dirname -- "$oe_release")")" = releases ] || oe_die 'entry point must belong to this installation'
oe_compatible "$oe_release"
. "$oe_release/release-metadata.sh"
oe_read_runtime "$oe_root"
[ -n "$oe_user" ] && [ "$(id -u "$oe_user")" = "$(id -u)" ] || oe_die "run as the configured service user: $oe_user"
oe_missing=no
while IFS= read -r oe_file; do
    if [ ! -f "$oe_root/$oe_file" ] || [ ! -r "$oe_root/$oe_file" ]; then
        printf 'required device file missing or unreadable: %s\n' "$oe_root/$oe_file" >&2
        oe_missing=yes
    fi
done < "$oe_release/release-required.list"
[ "$oe_missing" = no ] || exit 1
OPENEMBER_RELEASE_ROOT=$oe_release
OPENEMBER_CONFIG_DIR=$oe_root/config
OPENEMBER_CREDENTIAL_DIR=$oe_root/credentials
OPENEMBER_LOG_DIR=$oe_log_root
OPENEMBER_RUNTIME_USER=$oe_user
LD_LIBRARY_PATH=$oe_release/lib
export OPENEMBER_RELEASE_ROOT OPENEMBER_CONFIG_DIR OPENEMBER_CREDENTIAL_DIR OPENEMBER_LOG_DIR OPENEMBER_RUNTIME_USER LD_LIBRARY_PATH
. "$oe_release/release-environment.sh"
oe_seen=' '
while IFS= read -r oe_line || [ -n "$oe_line" ]; do
    case $oe_line in ''|\#*) continue;; *=*) ;; *) oe_die 'invalid environment.conf line';; esac
    oe_key=${oe_line%%=*}; oe_value=${oe_line#*=}
    case $oe_seen in *" $oe_key "*) oe_die "duplicate environment key: $oe_key";; esac
    oe_seen="$oe_seen$oe_key "
    case $oe_key in OPENEMBER_[A-Z0-9_]*) ;; *) oe_die "invalid device environment key: $oe_key";; esac
    # Exact allowlist match; no eval, source, command substitution or expansion
    # of any mutable configuration value.
    awk -v key="$oe_key" '$0==key {found=1} END {exit !found}' "$oe_release/release-device-environment.list" || oe_die "undeclared device environment key: $oe_key"
    export "$oe_key=$oe_value"
done < "$oe_root/config/environment.conf"
cd -- "$oe_release"
if [ "$oe_check" = yes ]; then
    "$oe_release/bin/launch_manager" --launch "$oe_release/$oe_launch" --pid-file "$oe_run_dir/launch.pid" --check
    printf 'release=%s\ncommand=%s\nlog_root=%s\nuser=%s\n' "$oe_release_id" "$oe_release/bin/launch_manager" "$oe_log_root" "$oe_user"
    exit 0
fi
exec 9<> "$oe_root/.runtime.lock"
flock -sn 9 || oe_die 'installation is being modified'
[ "$(readlink -f -- "$oe_root/current")" = "$oe_release" ] || oe_die 'selected release changed before startup'
[ -d "$oe_run_dir" ] && [ -w "$oe_run_dir" ] || oe_die 'runtime directory unavailable; start via the installed service'
[ -d "$oe_log_root" ] && [ -w "$oe_log_root" ] || oe_die 'log directory unavailable or not writable'
exec "$oe_release/bin/launch_manager" --launch "$oe_release/$oe_launch" --pid-file "$oe_run_dir/launch.pid"
