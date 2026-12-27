# Drakengard 3 RPC (dod3-recomp)

A lightweight, standalone C++ `.asi` plugin that adds **Discord Rich Presence** to the **Drakengard 3** PC static recompilation port (`dod3-recomp`).

It connects directly to Discord's local IPC named pipe (`\\.\pipe\discord-ipc-*`) with zero external SDK dependencies and displays your elapsed playtime alongside the game cover art.

## Features
- **Zero external dependencies:** No `discord-rpc.dll` or VC++ Redistributable required.
- **Minimalist presence:** Displays only the elapsed session timer and cover art.
- **Plug-and-play:** Automatically starts and cleans up with `dod3.exe`.
- **Statically linked (`/MT`):** Built with no CPU-specific instruction extensions (`Not Set`) for broad compatibility.

## Platform Support
> **Platform Support:** Tested on **Windows (x64)** only. Linux and Steam Deck are not officially supported, and functionality under Wine/Proton is not guaranteed.

## Installation
1. Download the latest release `.zip` from the [Releases](../../releases) page.
2. Extract the contents (`Drakengard3_RPC.asi` and the included x64 ASI loader DLL) directly into the same folder as **`dod3.exe`**.
3. Launch the game as usual.

## Troubleshooting
- **Rich Presence is not showing:**
  - Make sure Discord is running before or while playing.
  - Run both Discord and `dod3.exe` at the **same privilege level** (both as a normal user, not one as Administrator and the other normally), otherwise Windows will block named pipe communication.
  - Verify that you are using the **x64** ASI loader DLL included in the release.

## Building from Source
1. Open the project in Visual Studio.
2. Set the configuration to **`Release | x64`**.
3. Confirm the following project settings:
   - **Configuration Properties → Advanced → Target File Extension:** `.asi`
   - **C/C++ → Code Generation → Runtime Library:** `Multi-threaded (/MT)`
   - **C/C++ → Code Generation → Enable Enhanced Instruction Set:** `Not Set`
4. Replace `kClientId` in `dllmain.cpp` with your own Discord Application ID if you want to use a custom Discord app/art asset.
5. Build the solution (`Ctrl + Shift + B`). The output will be generated in `x64\Release\Drakengard3_RPC.asi`.

## License
Provided as-is for personal use.
