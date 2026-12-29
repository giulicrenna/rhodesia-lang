# Rhodesia Windows Installer

Builds a Windows installer for the [Rhodesia programming language](../../README.md)
using [Inno Setup 6](https://jrsoftware.org/isinfo.php).

The installer bundles `rhodesia.exe`, compiled from your local sources, and
everything under `libs\`.

## What it produces

`installer\windows\Output\rhodesia-setup-<version>.exe` — a standard Windows installer
that, when run by an end user:

- Installs `rhodesia.exe`, the libraries (`libs\`) and metadata to
  `C:\Program Files\Rhodesia\` (configurable).
- Adds `C:\Program Files\Rhodesia\bin` to the system PATH.
- Sets `RHODESIA_LIB_PATH=C:\Program Files\Rhodesia\libs` so the
  interpreter can locate the stdlib modules.
- Registers an uninstaller in **Settings → Apps**.

## Build requirements

Build machine:

| Tool | Notes |
|------|-------|
| Windows 10/11 | 64-bit |
| PowerShell 5+ | Built into Windows 10/11 |
| Inno Setup 6 | https://jrsoftware.org/isinfo.php — adds `ISCC.exe` to `Program Files` |
| CMake, MinGW-w64, Eigen3 | To compile `rhodesia.exe` |

## Build

From the repo root:

```powershell
.\installer\windows\build-installer.ps1
```

The script compiles `rhodesia.exe`, stages it with `LICENSE`, `README.md` and
`libs\`, and invokes `ISCC.exe` on `rhodesia.iss`. The version in the file name comes from
`MyAppVersion` in `rhodesia.iss`.

It compiles in `build\portable` with `-DRHODESIA_NATIVE=OFF`, so the installed
binary runs on any 64-bit PC. A regular build in `build\` keeps
`-march=native`, which is faster but only safe on the machine that made it.

### Options

```powershell
.\build-installer.ps1 -Clean                # wipe staging/ first
.\build-installer.ps1 -InnoSetupPath <path>  # explicit ISCC.exe
```

## End-user install

Double-click `rhodesia-setup-<version>.exe`, approve the UAC prompt, accept
the MIT license, optionally tick **Create desktop icon**, and click
**Install**. The installer asks for admin rights because it writes to
`Program Files` and edits the system PATH.

### Verify in a new PowerShell window

```powershell
rhodesia -h
rhodesia -e "println(1 + 2)"
```

The second command should print `3` and exit.

## Uninstall

- **Settings → Apps → Installed apps → Rhodesia → Uninstall**, or
- Start Menu → **Rhodesia → Uninstall Rhodesia**.

The uninstaller removes `C:\Program Files\Rhodesia\`, strips the
`bin` entry from PATH, and removes the Start Menu / Desktop shortcuts.

> **Note:** `RHODESIA_LIB_PATH` is set during install but the Inno Setup
> `[Environment]` directive only auto-cleans PATH-style variables. Remove
> the lingering user/system env var manually if you want a fully clean
> slate:
> ```powershell
> [System.Environment]::SetEnvironmentVariable('RHODESIA_LIB_PATH', $null, 'User')
> ```

## Layout

```
installer/windows/
├── rhodesia.iss          # Inno Setup template (paths relative to this dir)
├── build-installer.ps1   # Orchestrator: stage -> package
├── README.md             # This file
├── staging/              # Staged binary + support files (gitignored)
└── Output/               # Generated installer (gitignored)
```

## Troubleshooting

**`CMake configuration failed` / `Compilation failed`.**
`cmake`, `g++` and `mingw32-make` must be on PATH and Eigen3 installed.

**`ISCC.exe not found`.**
Install Inno Setup 6 (default path: `C:\Program Files (x86)\Inno Setup 6\ISCC.exe`).
If you installed it elsewhere, pass `-InnoSetupPath "D:\Tools\ISCC.exe"`.

**PATH update not visible in current terminal.**
PATH changes propagate to new processes only. Open a fresh PowerShell
window (or run `$env:PATH = [System.Environment]::GetEnvironmentVariable('Path','Machine') + ';' + $env:PATH`).

**`rhodesia` not found even after opening a new PowerShell.**
Windows caches the user's environment at logon. The installer writes to
`HKCU\Environment\Path` and broadcasts `WM_SETTINGCHANGE`, but explorer.exe
may not refresh its cached env in time (or at all on some Windows builds).
Two options:

1. **Sign out and back in** — the canonical fix. New logon re-reads PATH
   from the registry. This is what Python, Git for Windows, Node.js, etc.
   require after their installers add to PATH.
2. **Refresh the current session manually:**
   ```powershell
   $env:PATH = [System.Environment]::GetEnvironmentVariable('Path','User') + ';' + [System.Environment]::GetEnvironmentVariable('Path','Machine')
   ```

**Build outputs `rhodesia.exe` but ISCC says it's missing.**
Make sure you're running `build-installer.ps1` from the `installer\windows\`
directory (or via its absolute path). The `.iss` resolves `Source:`
paths relative to its own location.
