# Testing Diet PDF

## Backend integration

Run the following from the repository root in PowerShell 7, after installing the C++ prerequisites in [BUILDING.md](../BUILDING.md). Python 3 and the listed packages are needed only to generate the synthetic test corpus:

```powershell
.\tools\fetch-pdfium.ps1
py -m pip install reportlab pypdf Pillow
py .\tests\generate_fixtures.py
.\tests\run-backend-tests.ps1
```

The test runner builds a separate console executable using the same backend source, launches the same AppContainer worker, and writes results to `tests\results`. Run it as your normal Windows user so Windows can create the AppContainer profile. Generated fixtures, reference renders, and machine-specific test logs stay local and are excluded from Git.

The harness checks visible rendering, metadata, normalized text geometry, Turkish and Catalan extraction, intrinsic rotation, mixed page sizes, image-only scans and existing OCR layers, visible filled AcroForm values, correct and incorrect passwords, copy permissions, XFA identification, invalid inputs, cancellation, and reopening. It also checks that every input PDF's SHA-256 hash remains unchanged.

`tests\generate_fixtures.py` reproduces the local fixtures using Python, ReportLab, pypdf, Pillow, and Windows Arial. No downloaded user documents are needed. The manifest contains each fixture's byte size and SHA-256 hash. Reference images in `tests\reference-renders` were rendered by Poppler to inspect the fixture content independently.

`backend-warm-timings.csv` measures backend open, rendering, and text extraction, including worker creation. These are diagnostic timings. They are not measurements of application launch through first visible UI presentation.

## UI and installer acceptance

Test the Release build with the same fixtures through the real window. Check Open, drag and drop, mouse and keyboard scrolling, page entry, zoom, Fit width, cross-page selection, Unicode clipboard text, password retry/cancel, and opening another file after an error. Verify text-highlight alignment after zooming and at 100%, 150%, and 200% Windows display scaling.

Build the installer with `package.ps1`. The exact installer payload is listed in `dist\installer-manifest.json`; it contains no mandatory network downloads. Install under a normal user account, open the Start menu entry and Windows Open with, optionally choose the app in Windows default-app settings, install an update, and uninstall. Verify only the app's own registrations are removed and all PDFs remain unchanged. Close every app window before upgrade or removal.

Both Windows 10 22H2 x64 and Windows 11 x64 are release test targets. A test on one operating system must not be reported as a test on the other. The finished installer is unsigned unless a real publisher signature is present in `installer-manifest.json`.

The script `tests\test-installer.ps1` exercises a current-user install, update, and removal in `build\installed-validation`, checks the registered PDF choices without changing the existing default, and verifies removal of the app's own sandbox profile. It refuses to overwrite an existing ordinary installation. `-ResumeControlledInstall` accepts only its exact project test path; `-LeaveInstalled` optionally recreates that test installation for interactive verification. Remove the test installation after verification so a later normal installation starts with the normal LocalAppData destination.

## Startup acceptance

Record CPU, RAM, storage, Windows build, display resolution/scaling, power mode, release hashes, and the fixed local ordinary-PDF corpus. Keep normal Windows security software enabled. Measure from invoking the installed reader with a PDF path until the first page is actually displayed and scrolling and selection respond; a blank window or an off-screen bitmap does not count.

For each ordinary PDF, record five first-after-restart runs and twenty complete-close/relaunch runs. Every measured first-after-restart run must meet 1 second and every repeat run must meet 300 milliseconds. Report every run, median, slowest run, any outlier, installer size, installed footprint, and memory use. Heavy scans and complex PDFs are measured separately. Do not silently discard misses or call a new-process run a cold-start measurement.

Reboot testing requires a controlled session and must not interrupt unrelated work on the user's PC. Missing cold-start or second-OS tests remain explicitly unverified rather than inferred from the backend measurements.

The script `tests\measure-startup.ps1` implements the twenty repeated launches for simple.pdf, unicode.pdf, and multipage.pdf. Run it in PowerShell 7 as the normal desktop user after closing all reader windows. The launcher records QPC immediately before starting the process, and the application records QPC after presenting a first-page bitmap with text positions ready and calling DwmFlush. Every process closes before the next run. The default pause between closed processes is one second; it is recorded in the metadata and lies outside the timed interval. Use `-SettleMilliseconds 75` for a separately labeled rapid-relaunch stress case. Keep each dataset, including all misses, in its own `-ResultDirectory`. Raw measurements, per-document summaries, exact hashes, and machine conditions are saved in tests/startup-results by default. This automates the warm repeated-launch measurement only; it does not reboot Windows or measure the first-after-restart requirement.
