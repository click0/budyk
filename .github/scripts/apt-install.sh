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
# and the package downloads run under timeout(1), three attempts each:
# both are safe to stop and repeat, and a repeated download keeps the
# .debs already fetched. Unpacking is not timed: stopping dpkg half-way
# leaves it "interrupted" and every later apt call fails.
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

attempt() {   # attempt <seconds> <command>...
    limit=$1; shift
    for i in 1 2 3; do
        timeout -k 10 "$limit" "$@" && return 0
        echo "apt-install: '$*' failed or ran past ${limit}s (attempt $i of 3)" >&2
        [ "$i" -lt 3 ] && sleep 5
    done
    return 1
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
attempt 120 sudo apt-get update -qq || exit 1
attempt 240 sudo apt-get install -y --no-install-recommends --download-only "$@" || exit 1
sudo apt-get install -y --no-install-recommends "$@"
