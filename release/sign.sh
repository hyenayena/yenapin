#!/bin/sh
# Writes SHA256SUMS of every file in <folder> and signs it with yena's release key (ed25519): SHA256SUMS.sig, base64.
# Usage: RELEASE_KEY_PEM=<the private key, PEM> release/sign.sh <folder>
# The signature is checked with release-key.pub, the key yena's modules know: a release signed with another one fails here.
set -eu

pub=$(cd "$(dirname "$0")" && pwd)/release-key.pub
[ -n "${RELEASE_KEY_PEM:-}" ] || { echo "RELEASE_KEY_PEM is not set (in GitHub Actions: the secret YENA_RELEASE_KEY)" >&2; exit 1; }
cd "$1"
rm -f SHA256SUMS SHA256SUMS.sig
sums=$(sha256sum -- *)

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
(umask 077; printf '%s\n' "$RELEASE_KEY_PEM" > "$tmp/key")
printf '%s\n' "$sums" > SHA256SUMS
openssl pkeyutl -sign -rawin -inkey "$tmp/key" -in SHA256SUMS -out "$tmp/sig"
openssl pkeyutl -verify -rawin -pubin -inkey "$pub" -in SHA256SUMS -sigfile "$tmp/sig" >/dev/null || { rm SHA256SUMS; echo "The release key is not the one in release-key.pub" >&2; exit 1; }
base64 -w0 "$tmp/sig" > SHA256SUMS.sig
