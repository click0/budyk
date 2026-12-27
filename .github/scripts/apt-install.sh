#!/bin/sh
# SPDX-License-Identifier: BSD-3-Clause
#
# apt-get update + install for the Ubuntu CI jobs, with a time limit on
# the network part:
#
#   .github/scripts/apt-install.sh <package>...
#
# An Ubuntu mirror that stops answering has held `apt-get update` until
# the job's timeout-minutes, with Acquire::http::Timeout set or not (the
# stall is not always on a socket read apt is timing). So the update
# and the package downloads run under timeout(1), in attempts: both are
# safe to stop and repeat. Unpacking is not timed: stopping dpkg half-way
# leaves it "interrupted" and every later apt call fails.
#
# A mirror may also be slow rather than stopped. Azure's gave a job some
# 100 to 300 KB/s on 27 December 2026 (usually the whole install takes
# half a minute), and three attempts of 240 s ran out with 25 MB of LLVM
# 18's 78 to go, though each had fetched its share. So:
#   - what an attempt fetched stays, half a .deb too, and the next goes on
#     from there;
#   - the next attempt asks the next mirror of the image's list
#     (/etc/apt/apt-mirrors.txt: Azure's, archive.ubuntu.com,
#     security.ubuntu.com);
#   - it gives up after three attempts in a row that fetched nothing, or
#     15 minutes.
#
# GitHub's images carry other vendors' apt sources besides Ubuntu's
# archive (packages.microsoft.com for the Azure CLI, PowerShell, ...).
# Everything budyk installs is Ubuntu's, and one of those sources that
# refuses fails every update: Microsoft's answered 403 on 21 December
# 2026, to three jobs in a day, the 0.8.16 release's among them, and
# three attempts did not help. So on a GitHub runner each file in
# sources.list.d whose deb lines or URIs name no Ubuntu archive
# (*.ubuntu.com, or the image's apt-mirrors.txt of them) is moved to
# sources.list.d.off first, and the log says so. Run anywhere else,
# the script leaves the sources as they are.
set -u

UPDATE_S=120        # an attempt of the update
DOWNLOAD_S=120      # an attempt of the download
TOTAL_S=900         # all of the download's
MIRRORS=/etc/apt/apt-mirrors.txt
ARCHIVES=/var/cache/apt/archives

# The first mirror of the image's list goes last. The list's own address
# stays the same, so the package lists fetched through it stay good.
next_mirror() {
    [ "${GITHUB_ACTIONS:-}" = true ] && [ -f "$MIRRORS" ] || return 0
    [ "$(grep -c '^[a-z]' "$MIRRORS")" -gt 1 ] || return 0
    turned=$( (grep '^[a-z]' "$MIRRORS" | sed 1d; grep '^[a-z]' "$MIRRORS" | sed -n 1p) \
        | awk '{ sub(/[ \t]+priority:[0-9]+/, ""); printf "%s\tpriority:%d\n", $0, NR }')
    echo "$turned" | sudo tee "$MIRRORS" > /dev/null
    echo "apt-install: next, $(echo "$turned" | awk 'NR == 1 { print $1 }')" >&2
}

update() {
    for i in 1 2 3; do
        timeout -k 10 "$UPDATE_S" sudo apt-get update -qq && return 0
        echo "apt-install: the update failed or ran past ${UPDATE_S}s (attempt $i of 3)" >&2
        [ "$i" -lt 3 ] || return 1
        next_mirror
        sleep 5
    done
}

# KB of packages here, whole or in part.
fetched() { sudo du -sk "$ARCHIVES" | cut -f1; }

download() {   # download <package>...
    begun=$(date +%s)
    idle=0
    had=$(fetched)
    while :; do
        timeout -k 10 "$DOWNLOAD_S" \
            sudo apt-get install -y --no-install-recommends --download-only "$@" && return 0
        now=$(fetched)
        echo "apt-install: the download failed or ran past ${DOWNLOAD_S}s, $((now - had)) KB further" >&2
        if [ "$now" -gt "$had" ]; then idle=0; else idle=$((idle + 1)); fi
        had=$now
        if [ "$idle" -ge 3 ]; then
            echo "apt-install: giving up: three attempts in a row fetched nothing" >&2
            return 1
        fi
        if [ $(($(date +%s) - begun)) -ge "$TOTAL_S" ]; then
            echo "apt-install: giving up after ${TOTAL_S}s" >&2
            return 1
        fi
        next_mirror
        sleep 5
    done
}

ubuntu_sources_only() {
    dir=/etc/apt/sources.list.d
    for f in "$dir"/*.list "$dir"/*.sources; do
        [ -f "$f" ] || continue
        grep -Eq '^[[:space:]]*(deb(-src)?[[:space:]]|URIs:).*(ubuntu\.com/|apt-mirrors\.txt)' "$f" \
            && continue
        sudo mkdir -p "$dir.off" && sudo mv "$f" "$dir.off/" || return 1
        echo "apt-install: $f names no Ubuntu archive: moved to $dir.off"
    done
}

if [ "${GITHUB_ACTIONS:-}" = true ]; then
    ubuntu_sources_only || exit 1
fi
echo 'Acquire::Retries "3"; Acquire::http::Timeout "30";' \
    | sudo tee /etc/apt/apt.conf.d/80-ci-timeouts > /dev/null
update || exit 1
download "$@" || exit 1
sudo apt-get install -y --no-install-recommends "$@"
