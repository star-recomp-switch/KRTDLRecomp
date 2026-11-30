set -e

cd "/d/Claude Stuff/KirbyRecomp/vendor/lz4"
/opt/devkitpro/msys2/usr/bin/cmake.exe -DCMAKE_INSTALL_LOCAL_ONLY=1 -P cmake_install.cmake
