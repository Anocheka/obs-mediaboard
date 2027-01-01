#!/bin/zsh
# Manual build (no CMake/Xcode) against the installed OBS.app.
# DEPS must contain obs-src/obs-studio-<OBS_VERSION> (default 33.0.3), qt6 (obs-deps 2026-10-23), simde-0.8.2
# miniaudio/miniaudio.h and rtmidi/RtMidi.cpp + .h (the versions are in CMakeLists.txt).
set -e
setopt shwordsplit
DEPS=${DEPS:?set DEPS to a folder with obs-src/obs-studio-<version>, qt6, simde-0.8.2, miniaudio and rtmidi}
SRC=$(cd "$(dirname "$0")" && pwd)/src
OBS=$DEPS/obs-src/obs-studio-${OBS_VERSION:-33.0.3}
QT=$DEPS/qt6
FW=/Applications/OBS.app/Contents/Frameworks
B=${BUILD_DIR:-$PWD/build_local}
rm -rf $B && mkdir -p $B/gen

cat > $B/gen/obsconfig.h <<EOF
#pragma once
#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
EOF
sed -e 's/@CMAKE_PROJECT_NAME@/obs-mediaboard/' -e 's/@CMAKE_PROJECT_VERSION@/5.0.0/' \
  $SRC/plugin-support.c.in > $B/gen/plugin-support.c

for f in Mediaboard MediaEdit MediaControls; do
  $QT/libexec/uic $SRC/forms/$f.ui -o $B/gen/ui_$f.h
done

QTINC="-F$QT/lib -iframework $QT/lib -I$QT/lib/QtCore.framework/Headers -I$QT/lib/QtGui.framework/Headers -I$QT/lib/QtWidgets.framework/Headers"
for h in Mediaboard components/MediaControls components/BoardTabs components/MediaStrips components/SceneTree components/AbsoluteSlider \
         components/SliderIgnorewheel components/ClickableLabel dialogs/MediaEdit models/MediaData; do
  n=$(basename $h)
  grep -q Q_OBJECT $SRC/$h.hpp || continue
  $QT/libexec/moc -I$SRC -F$QT/lib $SRC/$h.hpp -o $B/gen/moc_$n.cpp
done
# moc files not #included by a .cpp are compiled on their own
EXTRA_MOC=()
for m in $B/gen/moc_*.cpp; do
  n=$(basename $m)
  grep -rq "\"$n\"" $SRC || EXTRA_MOC+=$m
done

ARCH="-arch arm64 -mmacosx-version-min=13.0" # like the OBS it is linked with
INC="-I$B/gen -I$SRC -I$DEPS/miniaudio -I$DEPS/rtmidi -I$DEPS/simde-0.8.2 -I$OBS/libobs -I$OBS/frontend/api $QTINC"
DEF="-DQT_NO_DEBUG -DQT_CORE_LIB -DQT_GUI_LIB -DQT_WIDGETS_LIB"
WARN="-Wno-quoted-include-in-framework-header -Wno-comma -w"

objs=()
for f in Mediaboard components/MediaControls components/BoardTabs components/MediaStrips components/SceneTree components/AbsoluteSlider \
         components/SliderIgnorewheel dialogs/MediaEdit models/MediaData audio/BoardOutput audio/DeviceOutput midi/MidiControl PluginSettings FileJobs; do
  o=$B/$(basename $f).o
  clang++ -std=c++17 -O2 -fPIC $ARCH $INC $DEF $WARN -c $SRC/$f.cpp -o $o; objs+=$o
done
for m in $EXTRA_MOC; do
  o=$B/$(basename $m .cpp).o
  clang++ -std=c++17 -O2 -fPIC $ARCH $INC $DEF $WARN -c $m -o $o; objs+=$o
done
clang -std=c17 -O2 -fPIC $ARCH $INC $WARN -c $B/gen/plugin-support.c -o $B/plugin-support.o; objs+=$B/plugin-support.o

clang -std=c17 -O2 -fPIC $ARCH $INC $WARN -c $SRC/audio/miniaudio.c -o $B/miniaudio.o; objs+=$B/miniaudio.o
clang++ -std=c++17 -O2 -fPIC $ARCH -D__MACOSX_CORE__ -w -c $DEPS/rtmidi/RtMidi.cpp -o $B/RtMidi.o; objs+=$B/RtMidi.o

clang++ -bundle $ARCH -o $B/obs-mediaboard $objs \
  -F$FW -framework QtCore -framework QtGui -framework QtWidgets -framework libobs \
  $FW/obs-frontend-api.dylib \
  -framework CoreFoundation -framework CoreAudio -framework CoreMIDI -framework AudioToolbox \
  -Wl,-rpath,@executable_path/../Frameworks
echo BUILD OK: $B/obs-mediaboard
