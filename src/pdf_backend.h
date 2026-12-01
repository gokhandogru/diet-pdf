#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tiny {
enum class PdfError { None, File, Password, Format, Unsupported, Restricted, Worker, Cancelled };
struct PageInfo { double width = 612; double height = 792; };
struct OpenResult {
    PdfError error = PdfError::None;
    std::wstring message;
    std::vector<PageInfo> pages;
    bool copyAllowed = true;
    bool xfaWarning = false;
    bool sandboxed = false;
    explicit operator bool() const { return error == PdfError::None; }
};
// Text boxes are normalized to the displayed page, top-left origin, including
// the PDF page's intrinsic rotation. Character order is PDFium text order.
struct Character { uint32_t unicode = 0; float left = 0, top = 0, right = 0, bottom = 0; };
struct TextResult {
    PdfError error = PdfError::None;
    std::wstring message;
    std::vector<Character> characters;
};
struct RenderResult {
    PdfError error = PdfError::None;
    std::wstring message;
    int width = 0, height = 0;
    std::vector<uint8_t> bgra; // top-down BGRA, width * height * 4 bytes
};

// All ordinary calls are made from one background execution queue. Cancel is
// the only method allowed concurrently; it must unblock a pending IPC call.
class PdfBackend {
public:
    PdfBackend();
    ~PdfBackend();
    PdfBackend(const PdfBackend&) = delete;
    PdfBackend& operator=(const PdfBackend&) = delete;
    OpenResult OpenFile(const std::wstring& path, const std::wstring& password = L"");
    RenderResult Render(int page, int width, int height);
    TextResult Text(int page);
    void Close();
    void Cancel();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Called only for the app's internal worker command line; never exposes a UI.
int PdfWorkerMain(int argc, wchar_t** argv);
}
