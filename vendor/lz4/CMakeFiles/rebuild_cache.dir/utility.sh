set -e

cd "/d/Claude Stuff/KirbyRecomp/vendor/lz4"
/opt/devkitpro/msys2/usr/bin/cmake.exe --regenerate-during-build -S$(CMAKE_SOURCE_DIR) -B$(CMAKE_BINARY_DIR)
