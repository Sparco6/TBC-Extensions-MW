# TBC Extensions — WotLK Item Renderer

Standalone Windows **32-bit** renderer compatibility layer for World of Warcraft **2.4.3, build 8606**. It adapts WotLK **MD20/version 264** item models and their external `.skin` profiles for the TBC client at load time, with supporting animation, material, particle, ribbon and BLP texture handling.

This is a source preview extracted from the maintained MasterWoW renderer. **Implemented, runtime unverified as a standalone package.** Successful compilation and offline checks are not a claim that every item renders correctly or that all client crashes are prevented.

## Scope

- Models under `Item\ObjectComponents\…`, with the complete matching `00.skin`, `01.skin`, … profiles and any referenced `.anim` files.
- Original WotLK animation tracks, native bone palettes, supported material combinations, particle lifetime curves and ribbon priority.
- BLP2 texture compatibility, including validated raw BGRA and DXT mip chains. The large-texture path checks power-of-two dimensions up to 2048 per axis; individual validation paths can impose stricter limits. This is not arbitrary-size texture support.
- Unmarked TBC models retain their original loader/render paths. Adapted animation/particle behavior is selected by explicit private markers in the in-memory converted representation.

Retail/Cata formats, artifact physics, character texture composition, creature/world model support, gameplay features, custom UI and the rest of the private MasterWoW DLL are **not included**. Renaming a newer asset or changing its version word does not make it compatible.

The repository contains no game assets, client executable, prepatched executable, test fixtures or private project history. You must supply compatible assets and client software that you have the appropriate rights to use. Server items, display mappings and MPQ packaging remain your responsibility.

## Build

Requirements: Windows, CMake 3.25+, Visual Studio with MSVC C++20 and the Windows SDK, including the x86 build tools. MinHook source is included with its own license; no package download or private SDK is required. The source has been compiled with Visual Studio Build Tools 2026.

From a developer terminal in this repository:

```powershell
cmake -S . -B build -A Win32
cmake --build build --config Release --target TBCExtensions Patcher
```

Outputs:

```text
build/bin/Release/TBCExtensions.dll
build/bin/Release/Patcher.exe
```

Use a build directory on a drive with sufficient free space. Only Win32 is supported; an x64 build is rejected. The static MSVC runtime is selected by CMake.

## Install on a separate test client

1. Close the client and make your own backup. Use a separate test installation with the supported 8606 executable.
2. Copy the newly built `TBCExtensions.dll` beside `Wow.exe`.
3. Run the checked loader patcher from a writable working directory:

   ```powershell
   .\Patcher.exe --analyze "C:\MyTestClient\Wow.exe"
   .\Patcher.exe --apply "C:\MyTestClient\Wow.exe"
   ```

4. Install your matching model/skin/animation/texture assets in your own test patch, with the appropriate display mappings, and start the client normally.

The patcher checks PE32/x86, version 2.4.3.8606, the expected executable timestamp/image size and every loader patch region. Unsupported or conflicting regions are refused. Already-applied regions are accepted without being patched twice. Analysis writes `patch_report.json` and `patch_report.txt` in the working directory but does not modify the target executable. Application uses a verified temporary file and an atomic replacement with a timestamped backup beside the target.

To restore a recorded backup, close the game and pass both paths explicitly:

```powershell
.\Patcher.exe --restore "C:\MyTestClient\Wow.exe.backup_TIMESTAMP" "C:\MyTestClient\Wow.exe"
```

Restoration also backs up the replaced target. Existing temporary/backup paths are never overwritten. The patcher does not add LAA or disable anti-cheat checks.

**Do not overwrite a full MasterWoW/Reborn/Origin `TBCExtensions.dll` with this standalone DLL.** The filename is shared but the feature set is different. Integration with another extension DLL requires a source-level review of hook ownership. This module is intended to remain loaded for the lifetime of the client; do not hot-unload it.

## Diagnostics and limitations

The loader uses fixed addresses and verifies signatures for the supported client. A different locale/build, an existing hook or another executable modification may be incompatible. Unsupported model data or missing companions cause an explicit model-load failure; there is no universal error-cube substitution.

Diagnostics use bounded `OutputDebugStringA` messages prefixed `[TBC-Wrath]`. Model conversion is bounded to 128 MiB. Particle descriptors are immutable and bounded to 65,535 entries / 64 MiB per client process; exhaustion rejects further registrations rather than growing indefinitely. D3D9 with pixel shader 2.0 support is required for the adapted draw path. DXVK and other wrappers need separate testing.

Before distributing a compiled version, verify ordinary TBC assets, representative WotLK items, particles/ribbons, external animations, repeated equip/unequip and map changes, fullscreen/alt-tab, and your graphics wrapper. Check idle and crowded-area FPS, memory over repeated loads, and failure behavior with missing companions. Keep a working client backup available.

## License and credits

Project code is distributed under the [MIT license](LICENSE); bundled MinHook has [separate notices](third_party/minhook/LICENSE.txt). See [CREDITS.md](CREDITS.md) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

**Independent community project. Not affiliated with, endorsed by, sponsored by or supported by Blizzard Entertainment.** World of Warcraft and related trademarks belong to their respective owners. These code licenses do not grant rights to game assets or the game client. A disclaimer is not a guarantee against a legal claim or takedown. See [LEGAL.md](LEGAL.md).
