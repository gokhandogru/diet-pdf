# Validation record

This report summarizes local development verification. Raw machine-specific
logs, generated fixture PDFs, and screenshots referenced below are retained in
the development workspace and intentionally excluded from the public source
repository. The test scripts and fixture generator are included so the checks
can be reproduced.

## Diet PDF 1.0.1 rename and installed upgrade

The renamed application is `DietPdf.exe`, 736,768 bytes, SHA-256 `8d538afd3acb525b2674d594d31039a7fe3041a7ebdb090777e4bbc507a7b889`. It includes the Diet PDF name and logo. The current final installer is `DietPdf-Setup.exe`, **5,433,975 bytes**, SHA-256 `4f9b77e4ee3dc337bf66ec9698aee2034ffd7ca10e0ab933e71f79675647d307`; it compiled successfully and is unsigned. The installer remains below the 20 MB target and contains no mandatory additional download.

The actual current-user upgrade retained the existing folder at `%LOCALAPPDATA%\Programs\Tiny PDF Reader`, created the Diet PDF shortcut, removed the old executable and old application-name registrations, and changed the stable PDF open command and icon to `DietPdf.exe`. The user's existing default `TinyPdf.Document` and its Windows UserChoice hash were unchanged. The AppId, capability path, sandbox profile and mutex identities remain stable. Evidence is in `tests/rebrand-results/before-install.json`, `installed.json`, and `upgrade.log`.

That initial upgrade left the old Start menu shortcut behind. It was subsequently removed through PowerShell after verifying that its exact target was the old installed executable; `tests/rebrand-results/shortcut-cleanup.json` records that separate action. The final installer now performs guarded shortcut cleanup after the new app and registry are in place, retries the exact `DeleteFileW` operation, logs its Windows errors, and verifies absence. The final package compiled and was rerun successfully with exit code 0; `tests/rebrand-results/final-upgrade.log` confirms its already-absent shortcut branch. The final installed-state checks report the old shortcut absent and the exact UserChoice hash unchanged. The new retry/deletion branch was not exercised because the old shortcut had already been removed separately.

Final real-window checks opened the Unicode fixture through the actual Windows PDF default association and verified the Diet PDF title, icon and rendered text. Launching the new Diet PDF Start menu shortcut displayed the approved wordmark and page-bite welcome artwork. The welcome window was left open for the user. No new performance benchmark is claimed for this branding-only release.

The sections below preserve the original version 1.0.0 checks and their exact hashes. Those launch measurements and lifecycle checks have not been relabeled as measurements of the renamed 1.0.1 binary.

## Version 1.0.0 reference system

The checks below ran on 1 December 2026 on Windows 11 Home Single Language 10.0.22631 x64, with an Intel Core i7-8550U (4 cores, 8 logical processors) and 15.89 GiB of installed RAM reported by Windows. The desktop used 1920 × 1080 at 125% scaling (120 DPI), and the power plan was Balanced. The installed test application and fixtures were on D:, mapped by Windows to the TOSHIBA MQ04ABF100 SATA HDD. The PC also has a TOSHIBA THNSNK128GVN8 SSD; the test executable was not on that SSD.

## Backend integration

The final hardened backend passed all **36 integration checks** using the real AppContainer worker with no capabilities and low integrity. The suite covered ordinary pages, normalized text positions, Turkish and Catalan text, Unicode paths, mixed page dimensions, intrinsic rotation, scans with and without existing text, rendered AcroForm values, password retry, copy permissions, XFA identification, invalid inputs, a 400-page document, cancellation, and opening another file afterward.

All 17 source fixture PDF hashes were unchanged. Ordinary, Unicode, rotated, and filled-form raster outputs were visually inspected and were readable. Logs and images are in `tests/host-results`; the independent Poppler fixture reference renders are in `tests/reference-renders`.

Twenty repetitions per ordinary document measured backend open, rendering, and text extraction, including worker creation:

| Document | Median | Slowest |
| --- | ---: | ---: |
| simple.pdf | 110.64 ms | 128.73 ms |
| unicode.pdf | 96.80 ms | 111.60 ms |
| multipage.pdf | 96.13 ms | 112.02 ms |

These are backend diagnostics, **not application launch-to-visible-page measurements**. Raw timings are in `tests/host-results/backend-warm-timings.csv`.

## Window interaction

The initial real-window verification on Windows 11 passed visible PDF rendering, mouse selection and clipboard copying of Turkish and Catalan text, preserving selection during zoom, jumping to page 3, selecting and copying text across all three pages with Ctrl+A and Ctrl+C, password prompting and cancellation, and closing with Ctrl+W. This verification used application SHA-256 `2db2de18a787a13fdb458789bb35f2ffb47f24dba71396d95be6f665cbb493c9`.

A subsequent real-window spot check passed on SHA-256 `12aa17b5d9a04bdbea8296ad2a97cefd48e8b69cd46de21be66422b8f0c8a748`. The native password dialog accepted the correct password with Enter and displayed the decrypted page. Mouse dragging produced a continuous selection highlight, Ctrl+C copied the expected selected sentence, and Ctrl+W closed the window.

The final optimized binary, SHA-256 `61b9187795edc5e6ae8db12c08428609fd105fce86865d74a8bf2011a4be8dd9`, also passed a real-window spot check: launching with a PDF command-line argument displayed the Unicode fixture correctly, continuous text selection remained aligned, and Ctrl+W closed the reader. A screenshot is saved as `dist/reader-preview.png`.

An idle snapshot after opening that small document recorded 23,564,288 bytes of working set for the UI and 11,292,672 bytes for its worker: approximately 33.24 MiB summed. Shared pages may be counted twice, and this is not a worst-case memory peak. Private memory at that instant was 9,506,816 and 3,325,952 bytes respectively. Raw values are in `tests/host-results/idle-memory-snapshot.json`.

## Complete launch timing baseline

Sixty complete application launches measured invocation through first-page painting and composition with text positions ready. All processes closed between runs. On SHA-256 `12aa17b5d9a04bdbea8296ad2a97cefd48e8b69cd46de21be66422b8f0c8a748`, 59 of 60 runs missed the 300 ms repeated-launch target:

| Document | Runs | External median | Main-to-page median | Slowest external | Misses above 300 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| simple.pdf | 20 | 460.175 ms | 407.793 ms | 797.380 ms | 19 |
| unicode.pdf | 20 | 449.767 ms | 398.609 ms | 691.719 ms | 20 |
| multipage.pdf | 20 | 470.610 ms | 414.116 ms | 672.062 ms | 20 |

Every raw result and fixture/release hash is preserved in `tests/startup-baseline-12aa`. The PC used its Balanced power plan. The initial runner's display readings used PowerShell's DPI context and may be virtualized; the corrected runner uses an explicit PerMonitorV2 context. Investigation and a later build's timing are separate from this retained baseline.

## Optimized complete launch timings

Application SHA-256 `61b9187795edc5e6ae8db12c08428609fd105fce86865d74a8bf2011a4be8dd9` starts document opening during window creation, requests text before the bitmap, and delays next-page prefetch until the first page is painted. The same external QPC endpoint was used for two complete 60-run datasets. Each launch used a new process; no reader stayed resident between measurements.

With one second between closed processes, outside the measured interval:

| Document | Runs | Median | Slowest | Misses above 300 ms |
| --- | ---: | ---: | ---: | ---: |
| simple.pdf | 20 | 270.078 ms | 417.968 ms | 6 |
| unicode.pdf | 20 | 220.096 ms | 396.428 ms | 3 |
| multipage.pdf | 20 | 220.073 ms | 456.482 ms | 1 |

These ordinary launches were typically fast, but **10 of 60 missed the agreed 300 ms ceiling**. The strict repeated-launch target therefore remains unmet on this reference PC. Raw data and machine conditions are in `tests/startup-settled60`.

The separate rapid-relaunch case waited only 75 ms between closed processes. Its medians were 405.031 ms, 401.896 ms, and 387.596 ms for the same three documents; maxima were 645.409 ms, 550.767 ms, and 485.534 ms. It missed 300 ms in 57 of 60 runs. This complete dataset remains in `tests/startup-results`. The nine-run investigation datasets remain in `tests/startup-diagnostic` and `tests/startup-optimized-smoke`. No misses were discarded.

## Version 1.0.0 installer lifecycle

The final current-user offline installer passed installation, upgrade, and removal checks in a project-owned test directory. App files, renderer, notices, Start menu entry, PDF capabilities, and Open with registration were verified. The current PDF default remained unchanged throughout. Uninstall removed the application's own registration, shortcut, uninstall entry, controlled installation folder, and the AppContainer profile's folder and mapping. No test installation remains registered. An earlier revision also passed reinstallation checks.

The final tested version 1.0.0 application binary was 406,528 bytes with SHA-256 `61b9187795edc5e6ae8db12c08428609fd105fce86865d74a8bf2011a4be8dd9`. Its installer was **5,174,386 bytes**, SHA-256 `73fed3dfb532cc9b1b684faaff59b2bfad168e0e1b8d6c9398ebec5e4540f4d9`. The installed footprint was **12,945,426 bytes**, including the uninstaller. Lifecycle and final registration evidence for that version is in `tests/installer-results`; `dist/installer-manifest.json` describes the current package instead. All 17 fixture PDF hashes were checked again after the original GUI and timing verification and remained unchanged.

The installer has no mandatory additional download. It is **unsigned**; no publisher signing credential was supplied or created. The compiler download itself was verified as a signed official Inno Setup 7.1.1 release, and its archive SHA-256 is pinned in the compiler-fetch script.

## Remaining release evidence

The installer-size target passed. The strict 300 ms repeated-launch ceiling did not pass on this reference PC: 10 of 60 settled launches and 57 of 60 rapid launches exceeded it. The complete launch measurements above include presentation and text readiness; the faster backend-only figures are diagnostic and do not replace them.

Windows 10 22H2 compatibility and the five first-after-restart runs per ordinary document have not been verified by this packaging/backend test session. A Windows 11 result does not establish a Windows 10 result, and a new process with a warm Windows file cache does not establish first-after-restart performance. These checks require the separate controlled sessions described in `TESTING.md`.
