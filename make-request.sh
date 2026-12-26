#!/bin/zsh
# Makes the file Apple needs for a "Developer ID Application" certificate.
# The private key goes into the login keychain. Only the request file is uploaded.
#   ./make-request.sh "Your Name" you@example.com [request file] [keychain]
set -e
umask 077
[[ -n $1 && -n $2 ]] || { echo 'Usage: ./make-request.sh "Your Name" you@example.com'; exit 1 }
OUT=${3:-$HOME/Desktop/Facet.certSigningRequest}
CHAIN=${4:-$HOME/Library/Keychains/login.keychain-db}
[[ -e $OUT ]] && { echo "$OUT is already there. Upload that one."; exit 1 }
TMP=$(mktemp -d); trap 'rm -f "$TMP/key.pem" "$TMP/request"; rmdir "$TMP"' EXIT
/usr/bin/openssl genrsa -out "$TMP/key.pem" 2048 2>/dev/null
/usr/bin/openssl req -new -sha256 -key "$TMP/key.pem" -out "$TMP/request" -subj "/emailAddress=$2/CN=$1/C=US"
security import "$TMP/key.pem" -k "$CHAIN" -t priv -T /usr/bin/codesign >/dev/null
cp "$TMP/request" "$OUT"
echo "Ready to upload: $OUT"
