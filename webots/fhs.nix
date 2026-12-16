# An FHS shell for running the Webots tarball on NixOS (webots/run-webots.sh).
# Webots bundles Qt and most of its libraries; this adds the system ones it
# still expects in /usr/lib, and ffmpeg for recording movies.
{ pkgs ? import <nixpkgs> { } }:

pkgs.buildFHSEnv {
  name = "webots-fhs";
  targetPkgs = pkgs: with pkgs; [
    stdenv.cc.cc.lib # libstdc++, libgcc_s
    libGL
    libGLU
    glib
    dbus
    expat
    zlib
    fontconfig
    freetype
    brotli
    krb5
    libuuid
    libx11
    libxcb
    libxext
    libxcb-util
    libxkbcommon
    sndio # needed by the bundled OpenAL
    ffmpeg # Webots calls it to encode movies
  ];
  runScript = "bash";
}
