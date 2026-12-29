#!/bin/bash
#
# Install the Bebop compiler, libraries, and schemas.
# https://bebop.sh
#
# Apache License 2.0

set -u

abort() {
    printf "%s\n" "$@" >&2
    exit 1
}

if [ -z "${BASH_VERSION:-}" ]; then
    abort "Bash is required to run this installer."
fi

if [[ -t 1 ]]; then
    bold=$'\033[1m' red=$'\033[1;31m' blue=$'\033[1;34m' reset=$'\033[0m'
else
    bold='' red='' blue='' reset=''
fi

info() { printf "${blue}==>${bold} %s${reset}\n" "$*"; }
warn() { printf "${red}Warning${reset}: %s\n" "$*"; }
step() { printf "  %s " "$*"; }
ok()   { printf '\342\234\205\n'; }

ring_bell() { [[ -t 1 ]] && printf "\a"; }

# SemVer 2.0.0 comparison (prints -1, 0, or 1)
semver_cmp_num() {
    local a="${1#"${1%%[!0]*}"}" b="${2#"${2%%[!0]*}"}"
    a="${a:-0}"
    b="${b:-0}"
    if (( ${#a} != ${#b} )); then
        (( ${#a} < ${#b} )) && echo -1 || echo 1
        return
    fi
    if [[ "$a" == "$b" ]]; then
        echo 0
    elif LC_ALL=C eval '[[ "$a" < "$b" ]]'; then
        echo -1
    else
        echo 1
    fi
}

semver_cmp() {
    local a="${1#v}" b="${2#v}"
    a="${a%%+*}"
    b="${b%%+*}"

    local core_a="${a%%-*}" core_b="${b%%-*}"
    local pre_a="" pre_b=""
    [[ "$a" == *-* ]] && pre_a="${a#*-}"
    [[ "$b" == *-* ]] && pre_b="${b#*-}"

    local -a parts_a parts_b
    IFS='.' read -ra parts_a <<< "$core_a"
    IFS='.' read -ra parts_b <<< "$core_b"

    local i cmp
    for i in 0 1 2; do
        cmp="$(semver_cmp_num "${parts_a[$i]:-0}" "${parts_b[$i]:-0}")"
        if [[ "$cmp" != "0" ]]; then
            echo "$cmp"
            return
        fi
    done

    if [[ -z "$pre_a" && -z "$pre_b" ]]; then echo 0; return; fi
    if [[ -z "$pre_a" ]]; then echo 1; return; fi
    if [[ -z "$pre_b" ]]; then echo -1; return; fi

    local -a id_a id_b
    IFS='.' read -ra id_a <<< "$pre_a"
    IFS='.' read -ra id_b <<< "$pre_b"

    local len_a=${#id_a[@]} len_b=${#id_b[@]}
    local max=$(( len_a > len_b ? len_a : len_b ))
    local num_re='^[0-9]+$' va vb
    for (( i = 0; i < max; i++ )); do
        if (( i >= len_a )); then echo -1; return; fi
        if (( i >= len_b )); then echo 1; return; fi
        va="${id_a[$i]}"
        vb="${id_b[$i]}"
        if [[ "$va" == "$vb" ]]; then continue; fi
        if [[ "$va" =~ $num_re && "$vb" =~ $num_re ]]; then
            semver_cmp_num "$va" "$vb"
            return
        elif [[ "$va" =~ $num_re ]]; then
            echo -1; return
        elif [[ "$vb" =~ $num_re ]]; then
            echo 1; return
        elif LC_ALL=C eval '[[ "$va" < "$vb" ]]'; then
            echo -1; return
        else
            echo 1; return
        fi
    done
    echo 0
}

usage() {
    cat <<EOF
Usage: install.sh [VERSION] [--root] [--pre-release]

Install the Bebop compiler, libraries, and schemas.

  VERSION        Version to install. Defaults to the latest stable release.
  --root         Install to /usr/local instead of ~/.local.
                 Required for system tools like Xcode that do not search ~/.local.
  --pre-release  Install the latest pre-release version.

Examples:
  install.sh                    Install latest stable to ~/.local
  install.sh 2026.0.0           Install specific version to ~/.local
  install.sh --root             Install latest stable to /usr/local
  install.sh --pre-release      Install latest pre-release to ~/.local
  install.sh 2026.0.0 --root    Install specific version to /usr/local
EOF
    exit 0
}

if [[ -n "${CI-}" && -n "${INTERACTIVE-}" ]]; then
    abort "Cannot use force-interactive mode in CI."
fi

# shellcheck disable=SC2016
if [[ -n "${INTERACTIVE-}" && -n "${NONINTERACTIVE-}" ]]; then
    abort 'Both $INTERACTIVE and $NONINTERACTIVE are set. Unset one and try again.'
fi

# shellcheck disable=SC2016
if [[ -z "${NONINTERACTIVE-}" ]]; then
    if [[ -n "${CI-}" ]]; then
        warn 'Non-interactive mode: $CI is set.'
        NONINTERACTIVE=1
    elif [[ ! -t 0 ]]; then
        if [[ -z "${INTERACTIVE-}" ]]; then
            warn 'Non-interactive mode: stdin is not a TTY.'
            NONINTERACTIVE=1
        else
            warn 'Running interactive despite stdin not being a TTY because $INTERACTIVE is set.'
        fi
    fi
else
    info 'Non-interactive mode: $NONINTERACTIVE is set.'
fi

REPO="6over3/bebop-next"
VERSION=""
PREFIX="${HOME}/.local"
ROOT_INSTALL=0
CHANNEL="stable"

for arg in "$@"; do
    case "$arg" in
        --root)         ROOT_INSTALL=1 ;;
        --pre-release)  CHANNEL="pre-release" ;;
        --help)         usage ;;
        -*)             abort "Unknown flag: $arg" ;;
        *)              VERSION="$arg" ;;
    esac
done

[[ $ROOT_INSTALL -eq 1 ]] && PREFIX="/usr/local"

shopt -s nocasematch
IFS=" " read -ra uname_out <<<"$(uname -sm)"

case "${uname_out[0]}" in
    Darwin)       os=darwin ;;
    Linux | GNU*) os=linux ;;
    *)            abort "Unsupported OS: ${uname_out[0]}" ;;
esac

case "${uname_out[1]}" in
    x86_64 | amd64)   arch=x64 ;;
    arm64 | aarch64)   arch=arm64 ;;
    *)                 abort "Unsupported architecture: ${uname_out[1]}" ;;
esac

shopt -u nocasematch
readonly os arch

unset HAVE_SUDO_ACCESS

have_sudo_access() {
    [[ -x /usr/bin/sudo ]] || return 1

    local -a SUDO=("/usr/bin/sudo")
    [[ -n "${SUDO_ASKPASS-}" ]] && SUDO+=("-A")
    [[ -z "${SUDO_ASKPASS-}" && -n "${NONINTERACTIVE-}" ]] && SUDO+=("-n")

    if [[ -z "${HAVE_SUDO_ACCESS-}" ]]; then
        if [[ -n "${NONINTERACTIVE-}" ]]; then
            "${SUDO[@]}" -l mkdir &>/dev/null
        else
            "${SUDO[@]}" -v && "${SUDO[@]}" -l mkdir &>/dev/null
        fi
        HAVE_SUDO_ACCESS="$?"
    fi

    if [[ "$os" != "linux" && "${HAVE_SUDO_ACCESS}" -ne 0 ]]; then
        abort "sudo access required on macOS. ${USER} must be an administrator."
    fi

    return "${HAVE_SUDO_ACCESS}"
}

execute() {
    if [[ $ROOT_INSTALL -eq 1 ]] && have_sudo_access; then
        /usr/bin/sudo "$@"
    else
        "$@"
    fi
}

download() {
    if command -v curl >/dev/null; then
        curl -fsSL -o "$2" "$1"
    elif command -v wget >/dev/null; then
        wget -q -O "$2" "$1"
    fi
}

fetch() {
    if command -v curl >/dev/null; then
        curl -fsSL "$1"
    elif command -v wget >/dev/null; then
        wget -qO- "$1"
    fi
}

[[ -z "${USER-}" ]] && { USER="$(id -un)"; export USER; }

# Ensure a sane CWD — when piped from curl the working directory may not exist
cd /tmp || exit 1

# Invalidate sudo timestamp on exit if it was not already active
if [[ -x /usr/bin/sudo ]] && ! /usr/bin/sudo -n -v 2>/dev/null; then
    trap '/usr/bin/sudo -k' EXIT
fi

# Reject direct root execution outside of CI containers
if [[ "${EUID:-${UID}}" == "0" ]]; then
    if ! [[ -f /proc/1/cgroup ]] ||
        ! grep -qE "azpl_job|actions_job|docker|garden|kubepods" /proc/1/cgroup; then
        abort "Do not run this installer as root."
    fi
fi

info "Checking dependencies..."
if ! command -v curl >/dev/null && ! command -v wget >/dev/null; then
    abort "curl or wget is required."
fi

if [[ $ROOT_INSTALL -eq 1 ]]; then
    info "Requesting sudo access..."
    if [[ "$os" != "linux" ]]; then
        have_sudo_access
    elif [[ -n "${NONINTERACTIVE-}" ]] && ! have_sudo_access; then
        abort "Insufficient permissions to install to ${PREFIX}."
    fi
fi

if [[ -d "$PREFIX" && ! -x "$PREFIX" ]] && [[ $ROOT_INSTALL -eq 0 ]]; then
    abort "${PREFIX} exists but is not searchable. Run: sudo chmod 775 ${PREFIX}"
fi

if [[ -z "$VERSION" ]]; then
    info "Resolving latest ${CHANNEL} version..."
    if [[ "$CHANNEL" == "pre-release" ]]; then
        VERSION=$(fetch "https://api.github.com/repos/${REPO}/releases" \
            | grep '"tag_name"' | head -1 | cut -d'"' -f4)
    else
        VERSION=$(fetch "https://api.github.com/repos/${REPO}/releases/latest" \
            | grep '"tag_name"' | head -1 | cut -d'"' -f4)
    fi
    [[ -n "$VERSION" ]] || abort "Failed to determine latest ${CHANNEL} version from GitHub."
fi

readonly VERSION
readonly RELEASE_URL="https://github.com/${REPO}/releases/download/${VERSION}"

OTHER_PREFIX=""
if [[ $ROOT_INSTALL -eq 1 && -x "${HOME}/.local/bin/bebopc" ]]; then
    OTHER_PREFIX="${HOME}/.local"
elif [[ $ROOT_INSTALL -eq 0 && -x "/usr/local/bin/bebopc" ]]; then
    OTHER_PREFIX="/usr/local"
fi

if [[ -n "$OTHER_PREFIX" ]]; then
    warn "bebopc is also installed in ${OTHER_PREFIX}/bin."
    warn "The copy in ${OTHER_PREFIX}/bin may shadow ${PREFIX}/bin depending on your PATH."
    echo "  To remove it: ${bold}rm ${OTHER_PREFIX}/bin/bebopc*${reset}"
    echo
fi

if command -v bebopc &>/dev/null; then
    installed="$(bebopc --version 2>/dev/null | awk '{print $NF}')"
    cmp="$(semver_cmp "$installed" "$VERSION")"

    if [[ "$cmp" == "0" ]]; then
        info "bebopc ${installed} is already installed and up to date."
        exit 0
    fi

    if [[ "$cmp" == "1" ]]; then
        abort "bebopc ${installed} is newer than ${VERSION}. Uninstall first to downgrade."
    fi

    if [[ "$cmp" == "-1" ]]; then
        warn "Upgrading bebopc from ${installed} to ${VERSION}."
    fi
else
    info "This will install to ${bold}${PREFIX}${reset}:"
    cat <<EOF
  ${bold}bin/${reset}          bebopc compiler and code generators
  ${bold}lib/${reset}          libbebop static library
  ${bold}include/${reset}      C and C++ headers
  ${bold}share/bebop/${reset}  schemas and runtime support files
EOF
fi

target="${os}-${arch}"
archive="bebop@${VERSION}+${target}.tar.gz"

info "Installing Bebop ${VERSION} for ${target}..."
(
    step "Creating temp directory"
    tmpdir=$(mktemp -d) || { printf "\n"; abort "Failed to create temp directory."; }
    trap 'rm -rf "$tmpdir"' EXIT
    ok

    step "Downloading ${archive}"
    if ! download "${RELEASE_URL}/${archive}" "${tmpdir}/${archive}"; then
        printf "\n"
        abort "Download failed: ${RELEASE_URL}/${archive}"
    fi
    ok

    step "Extracting"
    stagedir="${tmpdir}/stage"
    mkdir -p "${stagedir}"
    if ! tar xzf "${tmpdir}/${archive}" -C "${stagedir}"; then
        printf "\n"
        abort "Extraction failed. The archive may be corrupt."
    fi
    ok

    if [[ ! -f "${stagedir}/bin/bebopc" ]]; then
        abort "bebopc not found in ${archive}."
    fi
    shopt -s nullglob
    generators=("${stagedir}"/bin/bebopc-gen-*)
    shopt -u nullglob
    if (( ${#generators[@]} == 0 )); then
        abort "No code generators found in ${archive}."
    fi

    step "Installing to ${PREFIX}"
    execute mkdir -p "${PREFIX}"
    # Merge into prefix without overwriting existing directory permissions
    if ! execute cp -Rf "${stagedir}/." "${PREFIX}/"; then
        printf "\n"
        abort "Failed to copy files to ${PREFIX}."
    fi
    ok

    if ! execute test -f "${PREFIX}/bin/bebopc"; then
        abort "bebopc not found after installation."
    fi
    # shellcheck disable=SC2016
    if ! execute sh -c 'chmod +x "$1"/bin/bebopc*' _ "${PREFIX}"; then
        abort "Failed to set executable permissions on bebopc."
    fi

    echo "  Installed:"
    # shellcheck disable=SC2016
    for f in $(execute sh -c 'ls "$1"/bin/bebopc* 2>/dev/null' _ "${PREFIX}"); do
        echo "    $(basename "$f")"
    done

    echo
    info "Installation complete."
    ring_bell
    echo

    # Detect shell profile for PATH instructions
    case "${SHELL}" in
        */bash*)
            [[ -r "${HOME}/.bash_profile" ]] \
                && shell_profile="${HOME}/.bash_profile" \
                || shell_profile="${HOME}/.profile"
            ;;
        */zsh*)   shell_profile="${HOME}/.zprofile" ;;
        */fish*)  shell_profile="${HOME}/.config/fish/config.fish" ;;
        */nu*)    shell_profile="${HOME}/.config/nushell/env.nu" ;;
        *)        shell_profile="${HOME}/.profile" ;;
    esac

    info "Next steps:"
    if [[ ":${PATH}:" != *":${PREFIX}/bin:"* ]]; then
        echo "  Add bebop to your PATH:"
        case "${SHELL}" in
            */fish*)
                echo "    ${bold}fish_add_path ${PREFIX}/bin${reset}"
                ;;
            */nu*)
                echo "    ${bold}echo '\$env.PATH = (\$env.PATH | prepend \"${PREFIX}/bin\")' | save --append ${shell_profile}${reset}"
                ;;
            *)
                echo "    ${bold}echo 'export PATH=\"${PREFIX}/bin:\$PATH\"' >> ${shell_profile}${reset}"
                echo "    ${bold}export PATH=\"${PREFIX}/bin:\$PATH\"${reset}"
                ;;
        esac
        echo
    fi
    echo "  ${bold}bebopc --help${reset} to get started"
    echo "  ${bold}https://bebop.sh${reset} for documentation"
) || exit 1
