#!/bin/zsh
# Builds Facet.app into build/dd/Build/Products/Release.
cd "${0:h}"
xcodegen generate --quiet && xcodebuild -project Facet.xcodeproj -scheme Facet -configuration Release -derivedDataPath build/dd build 2>&1 | grep -E "error:|warning: |\*\* BUILD" | sort -u
