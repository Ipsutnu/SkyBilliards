# SkyBilliards 0.2.74

SkyBilliards adds playable 8-ball pool to Skyrim SE/AE. It supports local play,
training against the CPU, NPC opponents, and online matches and spectators.

This repository builds SkyBilliards.dll. Install the assets and BilliardsAssets.esp
from the mod release to play. Start the game via SKSE with the matching Address
Library. Use SKSE Menu Framework to place a table. Online matches require
PlayerHub and [SkyBridge](https://github.com/Ipsutnu/SkyBridge).

The DLL creates SkyBilliards.ini in Data/SKSE/Plugins on first launch and copies
settings from the old Billiards.ini if it is present.

## Build

Use Windows x64, Visual Studio 2022 with C++ and the Windows SDK, CMake
3.21 or newer, Git, and vcpkg. Run from the repository root in PowerShell with
`VCPKG_ROOT` pointing to your vcpkg installation.

```powershell
git clone --recurse-submodules https://github.com/alandtse/CommonLibSSE-NG.git extern/CommonLibSSE-NG
git -C extern/CommonLibSSE-NG checkout 9955ae3b18dd0aedbebb58fa207a4b7180eb6d67
git -C extern/CommonLibSSE-NG submodule update --init --recursive
& "$env:VCPKG_ROOT/vcpkg.exe" install spdlog directxtk rapidcsv --triplet x64-windows-static-md
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows-static-md
cmake --build build --config Release --target SkyBilliards
cmake --install build --config Release --prefix package
```

The install step puts the DLL in `package/SKSE/Plugins`. You can also point
`COMMONLIB_SOURCE_DIR` at an external checkout of the same revision.

## License

The project source is licensed under GPL-3.0-or-later. See [LICENSE](LICENSE).
CommonLibSSE-NG is an external dependency with its own licensing and notices.
