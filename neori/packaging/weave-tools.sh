#!/usr/bin/env bash
# Unpack Ubuntu 24.04 packages into the build cache. No root or global installs.
set -eu
dest=$1
mkdir -p "$dest"
cd "$dest"
test "$(dpkg --print-architecture)" = amd64
apt-get download clang-20 lld-20 llvm-20 libclang-common-20-dev libllvm20 \
  libclang-cpp20 libclang1-20 cmake cmake-data ninja-build libjsoncpp25 librhash0 \
  nsis=3.09-4ubuntu1 nsis-common=3.09-4ubuntu1 7zip=23.01+dfsg-11
for package in ./*.deb; do
  dpkg-deb -x "$package" .
done
ln -s clang usr/lib/llvm-20/bin/clang-cl
