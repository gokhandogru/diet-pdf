# Diet PDF

A small native PDF reader for Windows 10 22H2 and Windows 11 on Intel/AMD x64 PCs.

Open a PDF using the Open button, drag a PDF into the window, or use Windows Open with. Scroll through pages, enter a page number, and use the zoom or Fit width controls. Drag over existing text and press Ctrl+C to copy it. Scanned pages display normally; text selection requires an existing text layer. Copying follows the PDF's copy permissions.

The installer adds a Start menu entry and registers Diet PDF as an available PDF application. To make it your default reader, choose it in Windows Settings > Apps > Default apps. The installer does not change your current PDF default automatically.

Diet PDF 1.0.1 replaces the former Tiny PDF Reader name and logo. An update keeps the existing installation folder and PDF default, and replaces the old Start menu entry with Diet PDF.

PDFs remain unchanged. Existing ordinary form values and annotations are displayed without editing tools. Passwords are used only to open the current document. Links, embedded actions and JavaScript are inactive. XFA form content is unsupported and reported explicitly.

PDF parsing and rendering run in a restricted Windows AppContainer process. A per-user TinyPdf.Reader profile is created when needed and removed during uninstall. The application does not need an Internet connection to read files.

Close every reader window before installing an update or uninstalling. Remove the app from Windows Settings > Apps > Installed apps. Uninstallation removes the reader, its own registration and sandbox profile; it does not delete your PDFs.

Third-party notices are in the licenses folder. PDFium build information is in pdfium-manifest.json. The installer is built with Inno Setup (https://jrsoftware.org/).
