# Diet PDF

<img src="assets/branding/diet-pdf-logo-preview-v1.png" alt="Diet PDF logo" width="360">

A native Windows PDF reader with a small toolbar and one document per window.
It reads PDFs, scrolls and zooms, jumps to pages, and selects and copies existing
text. Documents stay read-only.

**[Download Diet PDF for Windows](https://diet-pdf.gokhan-dogru.chatgpt.site)**

## Install and open

Download **DietPdf-Setup.exe** from the [latest GitHub release](https://github.com/gokhandogru/diet-pdf/releases/latest)
and run it. The installer works for the current Windows user
and includes the PDF engine; it does not download a runtime while installing.
Open the reader from the Start menu, choose **Open**, or drop a PDF into its
window. Opening another PDF from Windows creates another reader window.

To make it your default reader, choose **Diet PDF** for PDF files in
Windows **Settings > Apps > Default apps**. Installation registers the choice
without changing your current default. Uninstall through Windows Settings.

Version 1.0.1 introduces the Diet PDF name and logo. Upgrading from Tiny PDF
Reader keeps the existing installation folder and PDF default, and replaces
the old Start menu entry with **Diet PDF**.

The target systems are Windows 10 22H2 and Windows 11 on 64-bit Intel/AMD PCs.
See [the validation report](docs/VALIDATION.md) for which systems were actually tested.
The current installer is unsigned. Release assets include a SHA-256 checksum file.

## Controls

| Action | Control |
|---|---|
| Open a PDF | Open button or Ctrl+O |
| Scroll | Mouse wheel, arrow keys, Page Up, Page Down, Space |
| First or last page | Home or End |
| Zoom | − / + buttons or Ctrl+mouse wheel |
| Fit to window width | Fit width or Ctrl+0 |
| Jump to a page | Type a number in the page box and press Enter |
| Select text | Drag across text; double-click a word |
| Select all available text | Ctrl+A |
| Copy selected text | Ctrl+C or right-click > Copy |
| Clear selection | Escape |
| Pan a wide zoomed page | Horizontal scrollbar, left/right arrows, Shift+wheel |
| Close a window | Ctrl+W |

Password-protected files prompt for a password, which is not saved. Existing
annotations and ordinary filled forms are displayed without editing tools.
PDF links, scripts, and embedded actions are inactive.

Image-only scans remain readable but have no selectable text. Scans with an
existing text layer can be selectable. Copying follows the PDF's copy
permissions and depends on the quality of its text mappings. XFA form content
is unsupported; the reader reports this and shows ordinary page content when
available.

## Build

See [BUILDING.md](BUILDING.md) for the pinned compiler/dependency setup and
verification. From this folder, run:

```powershell
.\tools\fetch-pdfium.ps1
.\build.ps1
.\installer\fetch-compiler.ps1
.\package.ps1 -SkipBuild
```

The application is C++20 with Win32 controls and PDFium. It uses a separate
AppContainer process for parsing and rendering, a bounded page cache, and a
single PDFium execution queue. The worker receives read-only access to the
chosen PDF and has no network capabilities.

The installer includes PDFium's license notices and dependency version record.
The development toolchain, test fixtures, and source files are not included in
the application download.

## Verification

The test fixtures and backend suite are under `tests/`. The [release validation
report](docs/VALIDATION.md) records measured sizes and timings, checks performed, and any remaining
limits. The design targets are a complete download no larger than 20 MB,
a usable first page within 1 second after restarting Windows, and within
300 milliseconds on repeat launches on the reference PC. Targets are not
claims about unmeasured computers or every possible PDF.

## License

The application source is licensed under [Apache-2.0](LICENSE). PDFium and its
dependencies retain their own licenses; the build packages their notices with
the application.
