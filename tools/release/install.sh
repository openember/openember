#!/bin/sh
# Offline installer. Never source mutable config or automatically start software.
set -eu
printf 'OpenEmber installer: loading bundle...\n' >&2
oe_bundle=$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0")")" && pwd -P)
oe_payload=$oe_bundle/payload
. "$oe_payload/openember-release.sh"
oe_tools
oe_root= oe_command= oe_version= oe_service_user= oe_log_override= oe_unit_dir=/etc/systemd/system
oe_write=no oe_replace=no oe_enable=no oe_start=no oe_profile= oe_locked=no
while [ "$#" -gt 0 ]; do
    case $1 in
        --root|--user|--log-root|--unit-dir|--profile)
            [ "$#" -ge 2 ] || oe_die "$1 requires a value"
            case $1 in --root) oe_root=$2;; --user) oe_service_user=$2;; --log-root) oe_log_override=$2;; --unit-dir) oe_unit_dir=$2;; --profile) oe_profile=$2;; esac
            shift 2;;
        install|activate|verify|service|setup)
            [ -z "$oe_command" ] || oe_die 'only one command is allowed'; oe_command=$1; shift
            if [ "$oe_command" = activate ]; then [ "$#" -gt 0 ] || oe_die 'activate requires a release'; oe_version=$1; shift; fi;;
        --write) oe_write=yes; shift;; --replace) oe_replace=yes; shift;; --enable) oe_enable=yes; shift;; --start) oe_start=yes; shift;;
        -h|--help) printf '%s\n' 'Usage: ./install.sh [--root DIR] install|activate RELEASE|verify|service|setup [options]' 'First setup: sudo ./activate.sh [--user USER] [--profile DIR] [--start] [--enable]' 'Options: --log-root DIR --unit-dir DIR --write --replace; --start/--profile require setup.'; exit 0;;
        *) oe_die "unknown argument: $1";;
    esac
done
[ -n "$oe_command" ] || oe_die 'command required; use --help'
# Validate before trusting generated metadata or creating installation state.
oe_verify "$oe_payload"
. "$oe_payload/release-metadata.sh"
[ -n "$oe_root" ] || oe_root=$oe_install_root
oe_absolute "$oe_root"
[ ! -L "$oe_root" ] || oe_die 'installation root must be a real dedicated directory'
oe_root=$(readlink -m -- "$oe_root")
[ "$oe_root" != / ] || oe_die 'installation root must be a dedicated directory'
if [ "$oe_enable" = yes ]; then
    [ "$oe_command" = setup ] || { [ "$oe_command" = service ] && [ "$oe_write" = yes ]; } || oe_die '--enable requires setup or service --write'
    [ "$(readlink -m -- "$oe_unit_dir")" = /etc/systemd/system ] || oe_die '--enable requires the real system unit directory'
fi
[ "$oe_start" = no ] || [ "$oe_command" = setup ] || oe_die '--start requires setup'
[ -z "$oe_profile" ] || [ "$oe_command" = setup ] || oe_die '--profile requires setup'
if [ "$oe_start" = yes ]; then
    [ "$(readlink -m -- "$oe_unit_dir")" = /etc/systemd/system ] || oe_die '--start requires the real system unit directory'
fi
oe_temp=
trap '[ -z "$oe_temp" ] || rm -rf -- "$oe_temp"' 0
# Serialize mutations with the runtime lock, retained by the supervisor via exec.
oe_stopped() {
    [ "$oe_locked" = no ] || return 0
    mkdir -p -- "$oe_root"
    exec 9>> "$oe_root/.runtime.lock"
    flock -xn 9 || oe_die 'software is running; stop it normally before changing the installation'
    oe_locked=yes
}
oe_current() {
    oe_release=$(readlink -f -- "$oe_root/current") || oe_die 'no selected release'
    [ "$(dirname -- "$oe_release")" = "$oe_root/releases" ] || oe_die 'invalid current release'
    oe_verify "$oe_release"
    oe_compatible "$oe_release"
    . "$oe_release/release-metadata.sh"
    oe_identity
}
oe_unit_quote() { printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g; s/%/%%/g; s/\$/$$/g; s/^/"/; s/$/"/'; }
oe_unit() {
    printf '[Unit]\nDescription=OpenEmber %s\nRequiresMountsFor=%s\nStartLimitIntervalSec=120\nStartLimitBurst=3\n' "$oe_application" "$(oe_unit_quote "$oe_root")"
    [ -z "$oe_requires" ] || printf 'Requires=%s\n' "$oe_requires"
    printf 'After=local-fs.target %s\n\n[Service]\nType=simple\nUser=%s\n' "$oe_after" "$oe_service_user"
    printf 'WorkingDirectory=%s\n' "$(printf '%s' "$oe_root" | sed 's/%/%%/g')"
    printf 'ExecStart=/bin/sh %s --root %s\n' "$(oe_unit_quote "$oe_root/current/openember-runtime.sh")" "$(oe_unit_quote "$oe_root")"
    printf 'RuntimeDirectory=%s\nRuntimeDirectoryMode=0750\nUMask=0027\nRestart=on-failure\nRestartSec=5\nKillSignal=SIGTERM\nKillMode=mixed\nTimeoutStopSec=infinity\nSendSIGKILL=no\nStandardOutput=journal\nStandardError=journal\n\n[Install]\nWantedBy=multi-user.target\n' "$oe_service_name"
}
oe_install() {
    oe_compatible "$oe_payload"
    oe_stopped
    oe_identity
    oe_final=$oe_root/releases/$oe_release_id
    if [ -e "$oe_final" ]; then
        oe_verify "$oe_final"
        cmp -s "$oe_payload/SHA256SUMS" "$oe_final/SHA256SUMS" || oe_die 'release identifier already installed with different content'
    else
        mkdir -p -- "$oe_root/releases"
        oe_temp=$(mktemp -d "$oe_root/releases/.install-XXXXXX")
        printf '[install] Copying payload to %s\n' "$oe_temp" >&2
        cp -R --preserve=mode,timestamps -- "$oe_payload/." "$oe_temp/"
        oe_verify "$oe_temp"
        mv -T -- "$oe_temp" "$oe_final"; oe_temp=
    fi
    [ -d "$oe_root/config" ] || mkdir -m 750 -- "$oe_root/config"
    [ -d "$oe_root/credentials" ] || mkdir -m 700 -- "$oe_root/credentials"
    if [ ! -e "$oe_root/config/runtime.conf" ]; then
        (umask 027; printf 'user=\nlog_root=%s\nrun_dir=/run/%s\n' "$oe_log_default" "$oe_service_name" > "$oe_root/config/runtime.conf")
    fi
    if [ ! -e "$oe_root/config/environment.conf" ]; then
        (umask 027; printf '# Device overrides: NAME=literal value; only release-declared keys are allowed.\n' > "$oe_root/config/environment.conf")
    fi
    printf 'application=%s\nmodel=%s\n' "$oe_application" "$oe_model" > "$oe_root/installation.conf"
    printf 'Installed: %s\nNot activated; no services or hardware were started.\n' "$oe_final"
}
oe_activate() {
    oe_identifier "$oe_version"
    oe_stopped
    oe_release=$oe_root/releases/$oe_version
    oe_verify "$oe_release"; oe_compatible "$oe_release"
    . "$oe_release/release-metadata.sh"
    [ "$oe_version" = "$oe_release_id" ] || oe_die 'release directory/metadata mismatch'
    oe_identity
    oe_temp=$oe_root/.current-next
    rm -f -- "$oe_temp"
    ln -s -- "releases/$oe_version" "$oe_temp"
    mv -Tf -- "$oe_temp" "$oe_root/current"; oe_temp=
    printf 'Selected: %s; service not started\n' "$oe_version"
}
oe_service() {
    [ -n "$oe_service_user" ] || oe_die 'service requires --user'
    case $oe_service_user in *[!a-zA-Z0-9_.-]*|'') oe_die 'invalid runtime user';; esac
    oe_uid=$(id -u "$oe_service_user") || oe_die 'unknown runtime user'
    [ "$oe_uid" != 0 ] || oe_die 'application service must use a non-root runtime user'
    [ "$oe_write" != yes ] || oe_stopped
    if [ "$#" -gt 0 ]; then
        oe_release=$1
        oe_verify "$oe_release"; oe_compatible "$oe_release"
        . "$oe_release/release-metadata.sh"
        oe_identity
    else
        oe_current
    fi
    if [ "$oe_write" != yes ]; then oe_unit; printf 'Preview only; use --write to install the service.\n' >&2; exit 0; fi
    oe_read_runtime "$oe_root"
    [ -z "$oe_log_override" ] || oe_log_root=$oe_log_override
    oe_absolute "$oe_log_root"; oe_absolute "$oe_unit_dir"
    oe_temp=$(mktemp -d "$oe_root/.service-XXXXXX")
    oe_unit > "$oe_temp/unit"
    oe_unit_file=$oe_unit_dir/$oe_service_name.service
    if [ -e "$oe_unit_file" ] && ! cmp -s "$oe_unit_file" "$oe_temp/unit" && [ "$oe_replace" != yes ]; then oe_die 'service exists with different content; review it and use --replace'; fi
    mkdir -p -- "$oe_root/config" "$oe_root/credentials" "$oe_log_root" "$oe_unit_dir"
    chmod 750 -- "$oe_root/config" "$oe_log_root"
    chmod 700 -- "$oe_root/credentials"
    chmod 660 -- "$oe_root/.runtime.lock"
    printf 'user=%s\nlog_root=%s\nrun_dir=/run/%s\n' "$oe_service_user" "$oe_log_root" "$oe_service_name" > "$oe_temp/runtime"
    chmod 640 "$oe_temp/runtime"
    mv -f -- "$oe_temp/runtime" "$oe_root/config/runtime.conf"
    chmod 640 -- "$oe_root/config/environment.conf"
    if [ "$(id -u)" = 0 ]; then
        command -v chown >/dev/null || oe_die 'required device tool missing: chown'
        oe_gid=$(id -g "$oe_service_user")
        chown "$oe_uid:$oe_gid" -- "$oe_root/config" "$oe_root/credentials" "$oe_log_root" "$oe_root/.runtime.lock" "$oe_root/config/runtime.conf" "$oe_root/config/environment.conf"
    fi
    chmod 644 "$oe_temp/unit"
    mv -f -- "$oe_temp/unit" "$oe_unit_file"
    if [ "$oe_enable" = yes ] && [ "$oe_command" != setup ]; then systemctl daemon-reload; systemctl enable "$oe_service_name.service"; fi
    rm -rf -- "$oe_temp"; oe_temp=
    printf 'Service installed: %s\nNo process started. Start explicitly with: systemctl start %s.service\n' "$oe_unit_file" "$oe_service_name"
}
oe_setup() {
    # Retain an existing installation user; otherwise infer the sudo caller.
    if [ -z "$oe_service_user" ] && [ -f "$oe_root/config/runtime.conf" ]; then
        oe_read_runtime "$oe_root"
        oe_service_user=$oe_user
    fi
    [ -n "$oe_service_user" ] || oe_service_user=${SUDO_USER:-$(id -un)}
    case $oe_service_user in *[!a-zA-Z0-9_.-]*|'') oe_die 'invalid runtime user';; esac
    oe_uid=$(id -u "$oe_service_user") || oe_die 'unknown runtime user'
    [ "$oe_uid" != 0 ] || oe_die 'use sudo from a normal account, or pass --user USER'
    oe_unit_dir=$(readlink -m -- "$oe_unit_dir")
    if [ "$oe_unit_dir" = /etc/systemd/system ]; then
        [ "$(id -u)" = 0 ] || oe_die 'system setup requires sudo'
        command -v systemctl >/dev/null || oe_die 'systemctl is required'
    fi
    if [ "$(id -u)" = 0 ]; then
        command -v runuser >/dev/null || oe_die 'runuser is required for the runtime-user preflight'
    else
        [ "$(id -u)" = "$oe_uid" ] || oe_die 'run as the runtime user or use sudo'
    fi
    oe_stopped
    oe_identity
    oe_candidate=$oe_root/releases/$oe_release_id
    oe_version=$oe_release_id
    printf '[1/4] Install and verify release %s\n' "$oe_version"
    oe_install
    printf '[2/4] Prepare device instance (existing files are retained)\n'
    if [ -n "$oe_prepare" ]; then
        set -- "$oe_candidate/$oe_prepare" --root "$oe_root" --user "$oe_service_user"
        [ -z "$oe_profile" ] || set -- "$@" --profile "$oe_profile"
        "$@"
    elif [ -n "$oe_profile" ]; then
        oe_die 'this product has no profile preparation hook'
    fi
    printf '[3/4] Register service and check as %s\n' "$oe_service_user"
    oe_write=yes
    oe_service "$oe_candidate"
    if [ "$(id -u)" = 0 ]; then
        runuser -u "$oe_service_user" -- "$oe_candidate/openember-runtime.sh" --root "$oe_root" --check
    else
        "$oe_candidate/openember-runtime.sh" --root "$oe_root" --check
    fi
    printf '[4/4] Select verified release\n'
    oe_activate
    if [ "$oe_unit_dir" = /etc/systemd/system ]; then systemctl daemon-reload; fi
    # The started service must acquire its own shared lock. Do not retain the
    # setup lock while waiting for systemd to launch it.
    exec 9>&-
    oe_locked=no
    if [ "$oe_enable" = yes ]; then systemctl enable "$oe_service_name.service"; fi
    if [ "$oe_start" = yes ]; then
        systemctl start "$oe_service_name.service"
        printf 'Started: %s.service; inspect with systemctl status %s.service\n' "$oe_service_name" "$oe_service_name"
    else
        printf 'Activation complete; no process started. Start with: sudo systemctl start %s.service\n' "$oe_service_name"
    fi
}
case $oe_command in
    install) oe_install;;
    activate) oe_activate;;
    verify) oe_current; printf 'Selected release verified\n';;
    service) oe_service;;
    setup) oe_setup;;
esac
