#!/bin/zsh
# Builds Swivy 3D, signs it, and packs it as build/release/Swivy-3D-<version>.dmg.
#   ./release.sh              signs with "Developer ID Application" and has Apple notarize the result
#   ./release.sh --test       signs with "Apple Development": opens without questions only on your own Macs
#   ./release.sh --notarize <dmg>   only sends a finished DMG to Apple
# Notarizing needs the login saved once:  xcrun notarytool store-credentials facet
set -e
cd "${0:h}"
TEAM=7TM2N2QXZ5
KIND="Developer ID Application"; NAME=""
[[ $1 == --test ]] && { KIND="Apple Development"; NAME="-test" }

notarize() {
  xcrun notarytool submit $1 --keychain-profile facet --wait | tee build/release/notary.txt
  grep -q "status: Accepted" build/release/notary.txt || { echo "Not notarized: $1. Try again with ./release.sh --notarize $1"; return 1 }
  xcrun stapler staple $1
  spctl --assess --type open --context context:primary-signature -v $1
}
if [[ $1 == --notarize ]]; then notarize $2; echo "Ready: $2"; exit; fi

# The certificate of this kind that belongs to the team.
ID=""
for h in $(security find-identity -v -p codesigning | grep "\"$KIND" | awk '{print $2}'); do
  security find-certificate -a -Z -p | awk -v h=$h '/^SHA-1 hash/{p=($3==h)} p' | openssl x509 -noout -subject | grep -q "OU *= *$TEAM" && ID=$h
done
[[ -n $ID ]] || { echo "No \"$KIND\" certificate for team $TEAM on this Mac."; exit 1 }

OUT=build/release; STAGE=$OUT/dmg; mkdir -p $OUT
xcodegen generate --quiet
xcodebuild -project Swivy.xcodeproj -scheme Swivy -configuration Release -derivedDataPath $OUT/dd build 2>&1 | grep -E "error:|\*\* BUILD" | sort -u
rm -rf build/release/dmg; mkdir -p $STAGE
ditto "$OUT/dd/Build/Products/Release/Swivy 3D.app" "$STAGE/Swivy 3D.app"

# From the inside out: every part has its own signature.
APP="$STAGE/Swivy 3D.app"; EXT=$APP/Contents/PlugIns/SwivyPreview.appex
sign() { codesign --force --sign $ID --options runtime --timestamp "$@" }
sign --entitlements Preview/Loader.entitlements $EXT/Contents/XPCServices/SwivyLoader.xpc
sign --entitlements Preview/Preview.entitlements $EXT
sign $APP/Contents/Helpers/meshc
sign $APP
codesign --verify --deep --strict $APP

ln -s /Applications $STAGE/Applications
DMG=$OUT/Swivy-3D-$(defaults read "$PWD/$APP/Contents/Info" CFBundleShortVersionString)$NAME.dmg
hdiutil create -quiet -ov -volname "Swivy 3D" -srcfolder $STAGE -fs APFS -format ULFO $DMG
codesign --force --sign $ID --timestamp $DMG

# macOS must not list these build copies next to the installed app.
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -u "$PWD/$OUT/dd/Build/Products/Release/Swivy 3D.app" || true
rm -rf build/release/dmg

[[ $1 == --test ]] || notarize $DMG
echo "Ready: $DMG"
