#include "pdf_backend.h"
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <string>
#include <thread>

using namespace tiny;
namespace fs = std::filesystem;
static int failures = 0;
static int checks = 0;
static void check(bool result, const char* name) {
    ++checks;
    if (!result) ++failures;
    std::cout << (result ? "PASS " : "FAIL ") << name << std::endl;
}
static std::u32string text(const TextResult& result) {
    std::u32string s;
    for (auto c : result.characters) if (c.unicode) s.push_back(static_cast<char32_t>(c.unicode));
    return s;
}
static bool hasText(const TextResult& r, std::u32string_view expected) {
    return r.error == PdfError::None && text(r).find(expected) != std::u32string::npos;
}
static size_t ink(const RenderResult& r) {
    size_t n = 0;
    for (size_t i = 0; i + 3 < r.bgra.size(); i += 4)
        if (r.bgra[i] < 235 || r.bgra[i+1] < 235 || r.bgra[i+2] < 235) ++n;
    return n;
}
static bool validImage(const RenderResult& r, int width, int height) {
    return r.error == PdfError::None && r.width == width && r.height == height &&
           r.bgra.size() == static_cast<size_t>(width) * height * 4;
}
static void saveBmp(const fs::path& path, const RenderResult& r) {
    if (r.error != PdfError::None || r.bgra.empty()) return;
    BITMAPFILEHEADER file{}; file.bfType=0x4d42;
    file.bfOffBits=sizeof(file)+sizeof(BITMAPINFOHEADER);
    file.bfSize=file.bfOffBits+static_cast<DWORD>(r.bgra.size());
    BITMAPINFOHEADER info{}; info.biSize=sizeof(info);
    info.biWidth=r.width; info.biHeight=-r.height; info.biPlanes=1; info.biBitCount=32; info.biCompression=BI_RGB;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file),sizeof(file));
    out.write(reinterpret_cast<const char*>(&info),sizeof(info));
    out.write(reinterpret_cast<const char*>(r.bgra.data()),static_cast<std::streamsize>(r.bgra.size()));
}

int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && std::wstring_view(argv[1]) == L"--pdf-worker") return PdfWorkerMain(argc, argv);
    if (argc < 3) { std::cerr << "Usage: backend_test.exe <fixtures> <results>\n"; return 2; }
    fs::path fixtures(argv[1]), output(argv[2]);
    fs::create_directories(output);
    PdfBackend pdf;
    auto open = [&](const wchar_t* name, const wchar_t* password=L"") {
        auto r=pdf.OpenFile((fixtures/name).wstring(),password);
        if (!r) std::wcerr << L"Open " << name << L": " << r.message << L" [" << static_cast<int>(r.error) << L"]\n";
        return r;
    };

    auto r=open(L"simple.pdf");
    check(static_cast<bool>(r),"open ordinary PDF");
    check(r.sandboxed,"worker is an AppContainer");
    check(r.pages.size()==1 && std::abs(r.pages[0].width-612)<0.1 && std::abs(r.pages[0].height-792)<0.1,"ordinary page metadata");
    if (!r) { std::cout<<"RESULT "<<checks<<" checks "<<failures<<" failed\n"; return 1; }
    auto simple=pdf.Render(0,612,792);
    check(validImage(simple,612,792) && ink(simple)>1000,"ordinary PDF renders visible pixels");
    saveBmp(output/L"simple.bmp",simple);
    auto simpleText=pdf.Text(0);
    check(hasText(simpleText,U"The quick brown fox"),"ordinary text is extractable");
    bool boxes=true; size_t visible=0;
    for (auto c:simpleText.characters) {
        if(c.right>c.left && c.bottom>c.top) {
            ++visible;
            boxes &= std::isfinite(c.left)&&std::isfinite(c.top)&&std::isfinite(c.right)&&std::isfinite(c.bottom)&&
                     c.left>=-0.01f&&c.top>=-0.01f&&c.right<=1.01f&&c.bottom<=1.01f;
        }
    }
    check(boxes && visible>40,"text boxes use finite normalized display coordinates");
    check(pdf.Render(999,612,792).error!=PdfError::None,"invalid page rejected");
    check(pdf.Render(0,0,792).error!=PdfError::None,"zero image width rejected");
    check(pdf.Render(0,100000,100000).error!=PdfError::None,"excessive bitmap allocation rejected");

    r=open(L"unicode.pdf");
    check(static_cast<bool>(r),"open embedded Unicode font PDF");
    auto unicode=pdf.Text(0);
    check(hasText(unicode,U"İstanbul") && hasText(unicode,U"ığüşöç") && hasText(unicode,U"col·laboració") && hasText(unicode,U"qüestió"),"Turkish and Catalan text survives extraction");
    saveBmp(output/L"unicode.bmp",pdf.Render(0,918,1188));
    check(static_cast<bool>(open(L"Türkçe català.pdf")),"Unicode file path opens");

    r=open(L"multipage.pdf");
    check(r && r.pages.size()==3,"mixed-size multipage PDF loads");
    check(r.pages.size()==3 && r.pages[1].width>r.pages[1].height && r.pages[2].width<500,"mixed page dimensions preserved");
    check(hasText(pdf.Text(0),U"Page 1 ends here.") && hasText(pdf.Text(1),U"Page 2 starts here."),"text on both sides of page boundary available");

    r=open(L"rotated.pdf");
    check(r && r.pages[0].width>r.pages[0].height,"intrinsic page rotation reflected in dimensions");
    auto rotated=pdf.Render(0,792,612);
    check(validImage(rotated,792,612)&&ink(rotated)>1000,"rotated page renders");
    auto rotatedText=pdf.Text(0);
    check(hasText(rotatedText,U"The quick brown fox"),"rotated page text extracts");
    boxes=true; visible=0;
    for(auto c:rotatedText.characters) if(c.right>c.left&&c.bottom>c.top) {
        ++visible; boxes &= c.left>=-0.01f&&c.top>=-0.01f&&c.right<=1.01f&&c.bottom<=1.01f;
    }
    check(boxes&&visible>40,"rotated text boxes remain in displayed page");
    saveBmp(output/L"rotated.bmp",rotated);

    r=open(L"scan.pdf");
    check(r && pdf.Text(0).characters.empty(),"image-only scan has no invented text");
    check(ink(pdf.Render(0,612,792))>1000,"image-only scan remains visible");
    r=open(L"scan_text.pdf");
    check(r&&hasText(pdf.Text(0),U"Scanned page image"),"existing invisible scan text layer extracts");

    r=open(L"form_empty.pdf"); auto empty=pdf.Render(0,612,792);
    r=open(L"form_filled.pdf"); auto filled=pdf.Render(0,612,792);
    size_t changed=0;
    if (validImage(empty,612,792)&&validImage(filled,612,792))
        for(size_t i=0;i<empty.bgra.size();i+=4)
            if(empty.bgra[i]!=filled.bgra[i]||empty.bgra[i+1]!=filled.bgra[i+1]||empty.bgra[i+2]!=filled.bgra[i+2]) ++changed;
    check(changed>200,"existing AcroForm value is visibly rendered");
    saveBmp(output/L"form_filled.bmp",filled);

    r=open(L"password.pdf");
    check(r.error==PdfError::Password,"encrypted PDF requests password");
    r=open(L"password.pdf",L"incorrect");
    check(r.error==PdfError::Password,"wrong password is distinct from file corruption");
    r=open(L"password.pdf",L"reader");
    check(r&&ink(pdf.Render(0,612,792))>1000,"correct password opens and renders");
    r=open(L"no_copy.pdf");
    check(r&&!r.copyAllowed,"PDF copy permission is reported");

    r=open(L"xfa_full.pdf");
    check(r.error==PdfError::Unsupported || (r && r.xfaWarning),"full XFA does not silently appear supported");
    r=open(L"xfa_foreground.pdf");
    check(r.error==PdfError::Unsupported || (r && r.xfaWarning),"foreground XFA is explicitly identified");
    check(!open(L"malformed.pdf"),"non-PDF bytes rejected");
    check(!open(L"truncated.pdf"),"truncated PDF rejected");
    check(!open(L"does-not-exist.pdf"),"missing file rejected");

    r=open(L"long_book.pdf");
    check(r&&r.pages.size()==400,"long book metadata loads");
    check(hasText(pdf.Text(399),U"page 400 of 400"),"last page of long book accessible");
    auto work=std::async(std::launch::async,[&]{return pdf.Render(0,4096,4096);});
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    pdf.Cancel();
    check(work.wait_for(std::chrono::seconds(3))==std::future_status::ready,"cancel unblocks a pending render");
    work.get();
    check(static_cast<bool>(open(L"simple.pdf")),"backend opens again after cancellation");
    pdf.Close();

    std::ofstream timings(output/L"backend-warm-timings.csv");
    timings<<"document,run,backend_open_render_text_ms\n";
    for(auto name:{L"simple.pdf",L"unicode.pdf",L"multipage.pdf"}) {
        for(int i=1;i<=20;++i) {
            auto start=std::chrono::steady_clock::now();
            auto opened=open(name);
            auto image=pdf.Render(0,612,792);
            auto characters=pdf.Text(0);
            double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
            std::string file=fs::path(name).string();
            timings<<file<<','<<i<<','<<ms<<'\n';
            if(!opened||image.error!=PdfError::None||characters.error!=PdfError::None) {check(false,"warm measurement operation succeeded");break;}
            pdf.Close();
        }
    }
    std::cout<<"RESULT "<<checks<<" checks "<<failures<<" failed\n";
    return failures?1:0;
}
