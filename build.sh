#!/bin/zsh
# Builds "Swivy 3D.app" into build/dd/Build/Products/Release.
cd "${0:h}"
xcodegen generate --quiet && xcodebuild -project Swivy.xcodeproj -scheme Swivy -configuration Release -derivedDataPath build/dd build 2>&1 | grep -E "error:|warning: |\*\* BUILD" | sort -u
