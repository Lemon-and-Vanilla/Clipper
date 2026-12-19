#!/bin/bash
# Makes the clips libraryui.exe expects in C:\Dev\build\test-ui and points the test copy's settings.ini there.
# The window tests rename and delete clips, so run this before every run. The old settings.ini is kept as settings.ini.saved.
# Usage: tests/ui_clips.sh <a recorded clip with five tracks> <any other video, for "Minecraft">
set -e
A=/c/Dev/build/app; F=$A/ffmpeg.exe; T=/c/Dev/build/test-ui; R="$1"; M="$2"
rm -rf $T; mkdir -p $T/Roblox $T/Minecraft $T/Phasmophobia
D=$(date +%Y-%m-%d); Y=$(date -d yesterday +%Y-%m-%d)
cp "$R" "$T/Roblox/Roblox $D 01-03-59.mp4"
mk() { $F -y -v error -ss $1 -i "$2" -ss 2 -i "$R" -t $3 -map 0:v -map 1:a -c copy -map_metadata 1 -shortest "$4"; }
mk 0 "$M" 14 "$T/Minecraft/Minecraft $D 00-41-10.mp4"; mk 6 "$M" 8 "$T/Minecraft/Minecraft $Y 20-12-33.mp4"; mk 9 "$M" 5 "$T/Minecraft/village at night.mp4"
mk 4 "$R" 20 "$T/Roblox/Roblox $Y 19-02-01.mp4"; mk 10 "$R" 12 "$T/Roblox/Roblox 2026-12-08 18-00-00.mp4"; mk 12 "$R" 9 "$T/Roblox/506K drop.mp4"
mk 3 "$M" 6 "$T/Phasmophobia/Phasmophobia 2026-12-08 21-15-00.mp4"
[ -f $A/settings.ini.saved ] || cp $A/settings.ini $A/settings.ini.saved
printf 'clips_folder=C:\\Dev\\build\\test-ui\ndiscord_limit_mb=1000\nclip_seconds=30\nhotkey=Alt+S\n' > $A/settings.ini
rm -f $A/favorites.txt $A/edits.json
echo "Ready. Afterwards: mv $A/settings.ini.saved $A/settings.ini"
