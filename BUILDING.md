# Building Diet PDF

Use PowerShell 7 on Windows 10 or 11 x64, Visual Studio 2022 Build Tools with the Desktop development with C++ workload, and a Windows SDK. The build script finds the installed MSVC compiler through `vswhere` and initializes its x64 developer environment. Start these commands in the repository root. Downloaded dependencies and build outputs are not committed.

```powershell
.\tools\fetch-pdfium.ps1
.\build.ps1 -Configuration Release
```

The output is `build\Release\DietPdf.exe`, `pdfium.dll`, dependency metadata, and the required license notices. MSVC's runtime is linked statically with `/MT`; the selected PDFium DLL imports only Windows system libraries. A separate Visual C++ runtime download is not required.

The application targets Windows 10+ and x64. Runtime validation on Windows 10 22H2 and supported Windows 11 releases is separate from successful compilation on the build machine.

To create `dist\DietPdf-Setup.exe` (version 1.0.1), restore the pinned installer compiler once, then package the release:

```powershell
.\installer\fetch-compiler.ps1
.\package.ps1 -SkipBuild
```

The application and installer use `src\app.ico`; the welcome screen embeds `assets\branding\diet-pdf-logo-v1.png`. The committed icon can be regenerated from its source PNG with `tools\make-app-icon.ps1`.

The installer retains its original AppId, `TinyPdf.Document` ProgID, `Software\TinyPdf` capability path, and sandbox/mutex identities so existing installations and PDF defaults survive the public rename. Legacy executable, shortcut, and application-name registrations are removed only during an in-place upgrade identified before installation by the existing AppId and matching registered path. The current-user installation folder is retained on upgrade; a fresh installation uses `%LOCALAPPDATA%\Programs\Diet PDF`.

## PDFium dependency

PDFium is pinned to version 160.0.8193.0 from the **bblanchon/pdfium-binaries** release `chromium/8193`. This is a third-party binary distribution, not an official Google binary. The archive's SHA-256 is checked against the digest published with the GitHub release asset. `third_party\pdfium-manifest.json` records the release, digest, DLL digest, and build flags.

The packaged `args.gn` records `pdf_enable_v8 = false` and `pdf_enable_xfa = false`. The archive contains the public C headers, MSVC import library, engine DLL, and third-party notices. Its complete compressed size is 4,052,362 bytes; the DLL is 7,867,392 bytes. Preserve all notices in the installer.

The `fetch-pdfium.ps1` script downloads only the exact pinned release and fails if its hash differs. It extracts only after checking archive paths. Upgrade deliberately: review the upstream release and configuration, update the pinned URL/digests, then rerun the rendering, text, compatibility, and performance checks.

- Binary distribution: https://github.com/bblanchon/pdfium-binaries
- Pinned release: https://github.com/bblanchon/pdfium-binaries/releases/tag/chromium/8193
- PDFium source and build documentation: https://pdfium.googlesource.com/pdfium/
