#!/bin/bash

if [ ! -d "artifacts" ]; then
  echo "No artifacts found."
  exit 2
fi
# x86_64 or aarch64
ARCH=$1

rm -rf appimages

mkdir -p appimages/artifacts

wget -nc https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-$ARCH.AppImage
chmod +x ./appimagetool-$ARCH.AppImage

cd appimages
for file in ../artifacts/*; do
  if [[ -f "$file" && "$file" != *.so ]]; then
    appName=$(basename "$file")
    echo $appName
    # prepare AppDir
    mkdir -p $appName.AppDir/usr/{bin,lib}
    cp ../AppRun $appName.AppDir/AppRun
    sed -i "s/app/$appName/g" $appName.AppDir/AppRun
    chmod +x ./$appName.AppDir/AppRun
    printf '[Desktop Entry]\nName='$appName'\nExec='$appName'\nIcon='$appName'\nType=Application\nCategories=Utility;\n' > $appName.AppDir/$appName.desktop
    cp ../ton.png $appName.AppDir/$appName.png
    cp $file $appName.AppDir/usr/bin/
    cp /lib/$ARCH-linux-gnu/libatomic.so.1 \
      /lib/$ARCH-linux-gnu/libreadline.so.8 \
      /lib/$ARCH-linux-gnu/libstdc++.so.6 \
      /lib/$ARCH-linux-gnu/libgsl.so.27 \
      /lib/$ARCH-linux-gnu/libblas.so.3 \
      /lib/$ARCH-linux-gnu/libgslcblas.so.0 \
      /lib/$ARCH-linux-gnu/libjemalloc.so.2 \
      $appName.AppDir/usr/lib/ || exit 1

    chmod +x ./$appName.AppDir/usr/bin/$appName
    # These command-line tools ship without AppStream catalog entries.
    "../appimagetool-$ARCH.AppImage" --no-appstream -l "$appName.AppDir" || exit 1
    mv $appName-$ARCH.AppImage artifacts/$appName
  fi
done

ls -larth artifacts
cp -r ../artifacts/{smartcont,lib} artifacts/
pwd
ls -larth artifacts
