#!/bin/bash
# BtRetryFixup 一键构建：自动补依赖 -> xcodebuild Release -> 产物复制到 ~/Downloads
# 依赖布局（对照 BrcmPatchRAM 工程 BlueToolFixup target 的引用方式）：
#   ./Lilu.kext/Contents/Resources/Headers   (HEADER_SEARCH_PATHS)
#   ./MacKernelSDK/Headers, ./MacKernelSDK/Library/x86_64
set -e
cd "$(dirname "$0")"
echo "== BtRetryFixup build in $(pwd)"

if [ ! -d "MacKernelSDK/Headers" ]; then
  echo "== cloning MacKernelSDK (acidanthera/MacKernelSDK)"
  rm -rf MacKernelSDK
  git clone --depth 1 https://github.com/acidanthera/MacKernelSDK.git MacKernelSDK
else
  echo "== MacKernelSDK already present, skip"
fi

if [ ! -d "Lilu.kext/Contents/Resources/Headers" ]; then
  echo "== downloading Lilu DEBUG release (acidanthera/Lilu, headers live in the DEBUG build)"
  rm -rf Lilu.kext .lilu-dl && mkdir .lilu-dl
  URL=$(curl -fsSL https://api.github.com/repos/acidanthera/Lilu/releases/latest \
        | grep -o '"browser_download_url": *"[^"]*DEBUG[^"]*\.zip"' \
        | head -n 1 | sed 's/.*"\(https[^"]*\)"/\1/')
  if [ -z "$URL" ]; then echo "!! could not find Lilu DEBUG zip URL"; exit 1; fi
  echo "== $URL"
  curl -fL "$URL" -o .lilu-dl/lilu.zip
  unzip -q .lilu-dl/lilu.zip -d .lilu-dl
  FOUND=$(find .lilu-dl -maxdepth 3 -name "Lilu.kext" -type d | head -n 1)
  if [ -z "$FOUND" ]; then echo "!! Lilu.kext not found in release zip"; exit 1; fi
  cp -R "$FOUND" ./Lilu.kext
  rm -rf .lilu-dl
else
  echo "== Lilu.kext already present, skip"
fi

echo "== xcodebuild Release"
xcodebuild -project BtRetryFixup.xcodeproj -target BtRetryFixup -configuration Release build

PRODUCT="build/Products/Release/BtRetryFixup.kext"
if [ ! -d "$PRODUCT" ]; then
  echo "!! product not at $PRODUCT, searching:"
  find build -name "BtRetryFixup.kext" -maxdepth 4
  exit 1
fi

echo "== copying to ~/Downloads/BtRetryFixup.kext"
rm -rf ~/Downloads/BtRetryFixup.kext
cp -R "$PRODUCT" ~/Downloads/BtRetryFixup.kext
ls -l ~/Downloads/BtRetryFixup.kext/Contents/MacOS/
file ~/Downloads/BtRetryFixup.kext/Contents/MacOS/BtRetryFixup
echo "== done: ~/Downloads/BtRetryFixup.kext"
