# Vengeance recompiled host preview

This source and tools preview requires a locally prepared Vengeance mod installation,
and a compatible CL guest image. This review archive includes the generated build input (gen.zip).
The archive contains host source, build tools, and C lifted from the game executable.
The lifted code is included for review. This package does not assert a license to
redistribute that code. Game executables and assets must come from a local installation.

## Build and stage on Windows

Use Python 3 and a compatible x86_64 LLVM-MinGW toolchain. With the included gen.zip alongside build_win.py, set MW4X64_CC to the absolute path of
x86_64-w64-mingw32-clang.exe, and run py -3 build_win.py.

Run py -3 stage_portable.py GAME_FOLDER CL_GUEST_IMAGE from this folder. GAME_FOLDER
must be a prepared copy with Resource/clx.mw4 and mw4x. Open MW4x64.exe in that copy.
This path uses the local game folder and does not require a registry import.

The embedded PL_MPEG header retains its upstream attribution and MIT notice.
