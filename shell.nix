# Build and test dependencies (NixOS / Nix users). ESP-IDF is not included:
# install it separately. Other distributions: see docs/building.md.
{ pkgs ? import <nixpkgs> { } }:

pkgs.mkShell {
  nativeBuildInputs = with pkgs; [
    pkg-config
    ninja
    python312
    flex
    bison
    git
    cmake
    bubblewrap
  ];
  buildInputs = with pkgs; [
    glib
    pixman
    libgcrypt
    libgpg-error
    libseccomp
    zlib
    dtc
  ];
  # QEMU's own build adds the optimisation flags it wants.
  hardeningDisable = [ "fortify" ];
}
