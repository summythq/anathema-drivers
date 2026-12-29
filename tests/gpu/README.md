<!-- SPDX-License-Identifier: MIT -->
# Optional console diagnostics

Run `bash tests/gpu/run.sh` from the repository root with a C++17 compiler.
Use `CXX=clang++ SAN=1 bash tests/gpu/run.sh` for ASan and UBSan.

The host tests exercise geometry bounds, three synthetic PCI apertures and
the diagnostic call through AnathemaFB's existing policy decision. They
cover an absent `anfb` option and values 0 through 5, with diagnostics off
and on, a missing BAR, an unavailable console and a short physical segment.
They stop before device startup. No hardware or SDK is required.

See [the boot options](../../AnathemaFB/NAVI31.md) and [MIT license](LICENSE.md).
