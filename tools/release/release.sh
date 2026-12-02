#!/bin/sh
# Shared device helpers. This file and all generated release metadata are trusted
# package code. Mutable instance configuration is parsed as data, never sourced.
set -eu
export LC_ALL=C

oe_die() { printf '%s\n' "openember: $*" >&2; exit 1; }
oe_tools() {
    for oe_tool in awk cat chmod cmp cp dirname env basename find flock id ln mkdir mktemp mv pwd readlink rm sed sha256sum sort stat uname wc; do
        command -v "$oe_tool" >/dev/null 2>&1 || oe_die "required device tool missing: $oe_tool"
    done
}
oe_identifier() {
    case $1 in ''|[!a-zA-Z0-9]*|*[!a-zA-Z0-9._-]*) oe_die "invalid identifier: $1";; esac
    [ "${#1}" -le 96 ] || oe_die 'identifier too long'
}
oe_absolute() {
    case $1 in /*) ;; *) oe_die 'path must be absolute';; esac
    # Paths/values may contain spaces and shell metacharacters; not newlines.
    oe_cr=$(printf '\r'); oe_tab=$(printf '\t')
    case $1 in *"$oe_cr"*|*"$oe_tab"*|*'
'*) oe_die 'multiline path/value is unsupported';; esac
}
oe_verify() (
    oe_dir=$1
    printf '[verify] %s\n' "$oe_dir" >&2
    [ -f "$oe_dir/SHA256SUMS" ] && [ -f "$oe_dir/release.files" ] && [ -f "$oe_dir/release.modes" ] || oe_die 'release checksums missing'
    oe_temp_verify=$(mktemp -d)
    trap 'rm -rf -- "$oe_temp_verify"' 0
    printf '[verify] Enumerating files\n' >&2
    find "$oe_dir" ! -type f ! -type d -print > "$oe_temp_verify/special" || oe_die 'cannot enumerate release files'
    [ ! -s "$oe_temp_verify/special" ] || oe_die 'release contains symlinks or special files'
    (cd "$oe_dir" && find . -type f -printf '%P\n') > "$oe_temp_verify/names" || oe_die 'cannot enumerate release files'
    sort "$oe_temp_verify/names" > "$oe_temp_verify/actual"
    cmp -s "$oe_temp_verify/actual" "$oe_dir/release.files" || oe_die 'release file list mismatch'
    oe_total=$(wc -l < "$oe_dir/SHA256SUMS")
    [ "$oe_total" -gt 0 ] || oe_die 'release checksum list is empty'
    # Require one checksum for every payload file except SHA256SUMS itself.
    # Per-file verification must not silently accept a truncated checksum list.
    awk '{print substr($0,67)}' "$oe_dir/SHA256SUMS" > "$oe_temp_verify/checksum-names"
    sort "$oe_temp_verify/checksum-names" > "$oe_temp_verify/checksum-files"
    sed '/^SHA256SUMS$/d' "$oe_temp_verify/actual" > "$oe_temp_verify/expected-checksums"
    cmp -s "$oe_temp_verify/checksum-files" "$oe_temp_verify/expected-checksums" || oe_die 'release checksum file list mismatch'
    oe_index=0
    oe_tty=no
    if [ -t 2 ] && [ "${TERM:-dumb}" != dumb ]; then oe_tty=yes; fi
    printf '[verify] Checking content (%s files)\n' "$oe_total" >&2
    while IFS= read -r oe_line; do
        oe_index=$((oe_index + 1))
        oe_hash=${oe_line%% *}
        oe_file=${oe_line#"$oe_hash  "}
        # A terminal gets a single changing progress line; captured logs get
        # bounded progress, rather than hundreds of per-file success records.
        if [ "$oe_tty" = yes ]; then
            printf '\r\033[K  [%s/%s] %s' "$oe_index" "$oe_total" "$oe_file" >&2
        elif [ "$oe_index" = 1 ] || [ "$oe_index" = "$oe_total" ] || [ $((oe_index % 10)) = 0 ]; then
            printf '  [%s/%s] %s\n' "$oe_index" "$oe_total" "$oe_file" >&2
        fi
        if ! (cd "$oe_dir" && printf '%s\n' "$oe_line" | sha256sum --strict --check --status); then
            [ "$oe_tty" != yes ] || printf '\n' >&2
            oe_die "release checksum mismatch: $oe_file"
        fi
    done < "$oe_dir/SHA256SUMS"
    [ "$oe_tty" != yes ] || printf '\n' >&2
    printf '[verify] Checking permissions\n' >&2
    # Bulk enumeration avoids one external stat process per file, especially
    # expensive on a network filesystem. Names cannot contain tabs/newlines.
    oe_tab=$(printf '\t')
    (cd "$oe_dir" && find . -type f -printf '%m\t%P\n') > "$oe_temp_verify/modes" || oe_die 'cannot read release modes'
    sort -t "$oe_tab" -k2,2 "$oe_temp_verify/modes" > "$oe_temp_verify/actual-modes"
    cmp -s "$oe_temp_verify/actual-modes" "$oe_dir/release.modes" || oe_die 'release mode mismatch'
    printf '[verify] Complete\n' >&2
)

oe_compatible() (
    . "$1/release-metadata.sh"
    [ "$oe_format" = 2 ] || oe_die 'unsupported device release format'
    oe_arch=$(uname -m)
    case $oe_arch in arm64) oe_arch=aarch64;; amd64) oe_arch=x86_64;; esac
    [ "$oe_arch" = "$oe_architecture" ] || oe_die 'release architecture does not match this system'
    oe_tab=$(printf '\t')
    while IFS="$oe_tab" read -r oe_key oe_expected; do
        oe_value=$(awk -F= -v key="$oe_key" '$1==key {v=substr($0,length(key)+2); gsub(/^"|"$/, "", v); print v}' /etc/os-release)
        [ "$oe_value" = "$oe_expected" ] || oe_die "system requirement mismatch: $oe_key"
    done < "$1/release-system.list"
)
oe_read_runtime() {
    oe_user= oe_log_root= oe_run_dir= oe_seen=' '
    while IFS= read -r oe_line || [ -n "$oe_line" ]; do
        case $oe_line in ''|\#*) continue;; *=*) ;; *) oe_die 'invalid runtime.conf line';; esac
        oe_key=${oe_line%%=*}; oe_value=${oe_line#*=}
        case $oe_seen in *" $oe_key "*) oe_die "duplicate runtime key: $oe_key";; esac
        oe_seen="$oe_seen$oe_key "
        case $oe_key in
            user) oe_user=$oe_value;;
            log_root) oe_log_root=$oe_value;;
            run_dir) oe_run_dir=$oe_value;;
            *) oe_die "unknown runtime key: $oe_key";;
        esac
    done < "$1/config/runtime.conf"
    [ -n "$oe_log_root" ] && [ -n "$oe_run_dir" ] || oe_die 'runtime paths missing'
    oe_absolute "$oe_log_root"; oe_absolute "$oe_run_dir"
}
oe_identity() {
    if [ -e "$oe_root/installation.conf" ]; then
        printf 'application=%s\nmodel=%s\n' "$oe_application" "$oe_model" | cmp -s - "$oe_root/installation.conf" || oe_die 'installation belongs to another application/model'
    fi
}
