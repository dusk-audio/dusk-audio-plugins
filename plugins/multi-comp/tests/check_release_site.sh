#!/bin/sh
# Offline check for the first public release. Run against the clean Jekyll
# output, before switching the site over. Verify actual archives separately.
set -eu
site=${1:?Pass the path to the generated _site directory}
page="$site/plugins/multi-comp-2/index.html"
test -s "$site/plugins/multi-comp/index.html" || { echo "Original Multi-Comp page missing"; exit 1; }
test -s "$page" || { echo "Multi-Comp 2 page missing"; exit 1; }
for asset in images/plugins/multi-comp-2-screenshot.webp manuals/multi-comp-2-manual.pdf; do
    test -s "$site/assets/$asset" && grep -Fq "\"/assets/$asset\"" "$page" ||
        { echo "Missing asset or link $asset"; exit 1; }
done
base=https://github.com/dusk-audio/dusk-audio-plugins/releases/download/multi-comp-2-v1.0.0
for platform in linux linux-arm64 macos windows; do
    grep -Fq "href=\"$base/multi-comp-2-$platform.zip\"" "$page" ||
        { echo "Missing download for $platform"; exit 1; }
done
echo "Both pages, screenshot, manual and four download links present"
