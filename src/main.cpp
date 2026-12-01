#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <userenv.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cwctype>
#include <deque>
#include <fstream>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include "pdf_backend.h"

using namespace tiny;
namespace {
constexpr wchar_t AppName[] = L"Diet PDF";
constexpr UINT WM_RESULT = WM_APP + 1, WM_PREFETCH = WM_APP + 2;
constexpr int ID_OPEN = 100, ID_PAGE = 101, ID_MINUS = 102, ID_PLUS = 103, ID_FIT = 104;
constexpr size_t BitmapBudget = 96u * 1024u * 1024u;
constexpr size_t TextBudget = 24u * 1024u * 1024u;
HINSTANCE instance;
std::chrono::steady_clock::time_point started;
std::wstring benchmarkPath;
std::wstring initialPath;
bool benchmarkWritten = false;
double startupPhases[9]{};
double ElapsedMs() { return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count(); }

struct Location { int page = -1; int character = -1; };
bool operator<(const Location& a, const Location& b) {
    return std::tie(a.page, a.character) < std::tie(b.page, b.character);
}
struct Job {
    enum Kind { Open, Render, Text, Copy } kind = Open;
    uint64_t generation = 0;
    int page = 0, width = 0, height = 0;
    std::wstring path, password;
    Location first, last;
};
struct Result {
    Job job;
    OpenResult opened;
    RenderResult rendered;
    TextResult text;
    std::wstring copied, error;
};

class Service {
    HWND recipient_;
    PdfBackend backend_;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    bool stopping_ = false;
    std::atomic<uint64_t> generation_{0};
    void Run() {
        for (;;) {
            Job j;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [&]{ return stopping_ || !jobs_.empty(); });
                if (stopping_) return;
                j = std::move(jobs_.front()); jobs_.pop_front();
            }
            if (j.generation != generation_) continue;
            auto r = std::make_unique<Result>(); r->job = j;
            try {
                if (j.kind == Job::Open) {
                    r->opened = backend_.OpenFile(j.path, j.password);
                    if (!j.password.empty()) SecureZeroMemory(j.password.data(), j.password.size() * sizeof(wchar_t));
                    if (!r->job.password.empty()) SecureZeroMemory(r->job.password.data(), r->job.password.size() * sizeof(wchar_t));
                    r->job.password.clear();
                } else if (j.kind == Job::Render) {
                    r->rendered = backend_.Render(j.page, j.width, j.height);
                } else if (j.kind == Job::Text) {
                    r->text = backend_.Text(j.page);
                } else {
                    for (int page = j.first.page; page <= j.last.page; ++page) {
                        if (j.generation != generation_) break;
                        auto t = backend_.Text(page);
                        if (t.error != PdfError::None) { r->error = t.message; break; }
                        int begin = page == j.first.page ? j.first.character : 0;
                        int end = page == j.last.page ? j.last.character : static_cast<int>(t.characters.size()) - 1;
                        begin = std::max(0, begin);
                        end = std::min(end, static_cast<int>(t.characters.size()) - 1);
                        if (page != j.first.page && !r->copied.empty()) r->copied += L"\r\n";
                        for (int n = begin; n <= end; ++n) {
                            uint32_t c = t.characters[n].unicode;
                            if (!c || c > 0x10ffff) continue;
                            if (c <= 0xffff) r->copied.push_back(static_cast<wchar_t>(c));
                            else {
                                c -= 0x10000;
                                r->copied.push_back(static_cast<wchar_t>(0xd800 + (c >> 10)));
                                r->copied.push_back(static_cast<wchar_t>(0xdc00 + (c & 1023)));
                            }
                            if (r->copied.size() > 8u * 1024u * 1024u) {
                                r->error = L"This selection is too large to copy at once. Select a smaller section.";
                                break;
                            }
                        }
                        if (!r->error.empty()) break;
                    }
                }
            } catch (...) { r->error = L"The document could not be processed."; }
            if (j.generation == generation_ &&
                PostMessageW(recipient_, WM_RESULT, 0, reinterpret_cast<LPARAM>(r.get()))) r.release();
        }
    }
public:
    explicit Service(HWND recipient) : recipient_(recipient) {
        thread_ = std::thread([this]{ Run(); });
    }
    ~Service() {
        { std::lock_guard lock(mutex_); stopping_ = true; jobs_.clear(); }
        ++generation_; backend_.Cancel(); cv_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
    void Open(Job j) {
        generation_ = j.generation;
        backend_.Cancel();
        { std::lock_guard lock(mutex_); jobs_.clear(); jobs_.push_back(std::move(j)); }
        cv_.notify_one();
    }
    void Queue(Job j, bool priority = false) {
        { std::lock_guard lock(mutex_); if (stopping_) return;
          if (priority) jobs_.push_front(std::move(j)); else jobs_.push_back(std::move(j)); }
        cv_.notify_one();
    }
    void DiscardViews() {
        std::lock_guard lock(mutex_);
        std::erase_if(jobs_, [](const Job& j){ return j.kind == Job::Render || j.kind == Job::Text; });
    }
};

struct PageLayout { double y = 0, width = 0, height = 0; };
struct CachedBitmap { RenderResult image; uint64_t used = 0; };
struct CachedText { TextResult text; uint64_t used = 0; };
using RenderKey = std::tuple<int,int,int>;
struct App {
    HWND frame = nullptr, canvas = nullptr, open = nullptr, pageLabel = nullptr, pageEdit = nullptr;
    HWND countLabel = nullptr, minus = nullptr, plus = nullptr, zoomLabel = nullptr, fit = nullptr;
    HFONT font = nullptr, largeFont = nullptr;
    HBITMAP brandLogo = nullptr;
    UINT brandWidth = 0, brandHeight = 0;
    bool brandLoadAttempted = false;
    int dpi = 96, viewportW = 0, viewportH = 0;
    uint64_t generation = 0, clock = 0;
    std::unique_ptr<Service> service;
    std::wstring path, status = L"Open a PDF", detail = L"Choose Open or drop a PDF into this window.";
    std::vector<PageInfo> pages;
    std::vector<PageLayout> layout;
    std::map<RenderKey, CachedBitmap> bitmaps;
    std::map<int, CachedText> texts;
    std::set<RenderKey> pendingRenders, failedRenders;
    std::set<int> pendingTexts, failedTexts;
    std::vector<int> scheduledPages;
    double scrollY = 0, scrollX = 0, totalHeight = 0, totalWidth = 0, zoom = 1.0;
    bool fitWidth = true, copyAllowed = true, xfaWarning = false, opening = false;
    bool selecting = false, selection = false, copying = false, relayout = false, firstPagePainted = false;
    Location anchor, caret;
    POINT mouseDown{};
    int currentPage = 0;
    int Scale(int n) const { return MulDiv(n, dpi, 96); }
    int Margin() const { return Scale(22); }
    int Toolbar() const { return Scale(44); }
    void LoadBrandLogo() {
        if(brandLoadAttempted)return;
        brandLoadAttempted=true;
        HRSRC resource=FindResourceW(instance,MAKEINTRESOURCEW(103),RT_RCDATA);
        if(!resource)return;
        DWORD length=SizeofResource(instance,resource);
        auto* bytes=static_cast<BYTE*>(LockResource(LoadResource(instance,resource)));
        if(!bytes||!length)return;
        using Microsoft::WRL::ComPtr;
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> logoFrame;
        ComPtr<IWICBitmapScaler> scaler;
        ComPtr<IWICFormatConverter> converter;
        if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(factory.GetAddressOf())))||
            FAILED(factory->CreateStream(stream.GetAddressOf()))||
            FAILED(stream->InitializeFromMemory(bytes,length))||
            FAILED(factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnLoad,decoder.GetAddressOf()))||
            FAILED(decoder->GetFrame(0,logoFrame.GetAddressOf())))return;
        UINT width=0,height=0;
        if(FAILED(logoFrame->GetSize(&width,&height))||!width||!height||width>4096||height>4096)return;
        brandWidth=std::min(width,960u);brandHeight=std::max(1u,height*brandWidth/width);
        if(FAILED(factory->CreateBitmapScaler(scaler.GetAddressOf()))||
            FAILED(scaler->Initialize(logoFrame.Get(),brandWidth,brandHeight,WICBitmapInterpolationModeFant))||
            FAILED(factory->CreateFormatConverter(converter.GetAddressOf()))||
            FAILED(converter->Initialize(scaler.Get(),GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom)))return;
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=static_cast<LONG>(brandWidth);info.bmiHeader.biHeight=-static_cast<LONG>(brandHeight);
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        void* pixels=nullptr;
        HBITMAP bitmap=CreateDIBSection(nullptr,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        if(!bitmap)return;
        if(FAILED(converter->CopyPixels(nullptr,brandWidth*4,brandWidth*brandHeight*4,static_cast<BYTE*>(pixels)))){DeleteObject(bitmap);return;}
        brandLogo=bitmap;
    }
    int PageAt(double y) const {
        if (layout.empty()) return -1;
        auto it = std::upper_bound(layout.begin(), layout.end(), y,
            [](double pos, const PageLayout& p){ return pos < p.y; });
        if (it == layout.begin()) return 0;
        return static_cast<int>((it - layout.begin()) - 1);
    }
    double PageX(int page) const {
        const auto& p = layout[page];
        return p.width + Margin()*2 <= viewportW ? (viewportW-p.width)/2.0 : Margin()-scrollX;
    }
    RECT PageRect(int page) const {
        const auto& p = layout[page];
        return { static_cast<LONG>(std::lround(PageX(page))), static_cast<LONG>(std::lround(p.y-scrollY)),
                 static_cast<LONG>(std::lround(PageX(page)+p.width)), static_cast<LONG>(std::lround(p.y-scrollY+p.height)) };
    }
    RenderKey Key(int n) const {
        double w = layout[n].width, h = layout[n].height;
        double reduction = std::min({1.0, 8192.0/std::max(w,h), std::sqrt(12000000.0/std::max(1.0,w*h))});
        return { n, std::max(1, static_cast<int>(std::ceil(w*reduction))), std::max(1, static_cast<int>(std::ceil(h*reduction))) };
    }
    std::vector<int> Visible() const {
        std::vector<int> out;
        if (layout.empty()) return out;
        int n = std::max(0, PageAt(scrollY));
        for (; n < static_cast<int>(layout.size()) && layout[n].y < scrollY+viewportH; ++n)
            if (layout[n].y+layout[n].height >= scrollY) out.push_back(n);
        return out;
    }
    void TrimCache() {
        size_t bytes = 0;
        for (auto& [k,c] : bitmaps) bytes += c.image.bgra.size();
        auto visible = Visible();
        while (bytes > BitmapBudget && bitmaps.size() > 1) {
            auto oldest = bitmaps.end();
            for (auto it = bitmaps.begin(); it != bitmaps.end(); ++it) {
                bool onScreen = std::find(visible.begin(), visible.end(), std::get<0>(it->first)) != visible.end() && it->first == Key(std::get<0>(it->first));
                if (!onScreen && (oldest == bitmaps.end() || it->second.used < oldest->second.used)) oldest = it;
            }
            if (oldest == bitmaps.end()) break;
            bytes -= oldest->second.image.bgra.size(); bitmaps.erase(oldest);
        }
        bytes = 0; for (auto& [n,t] : texts) bytes += t.text.characters.size()*sizeof(Character);
        while ((bytes > TextBudget || texts.size() > 48) && !texts.empty()) {
            auto oldest = texts.end();
            for (auto it = texts.begin(); it != texts.end(); ++it)
                if (std::find(visible.begin(),visible.end(),it->first)==visible.end() &&
                    (oldest == texts.end() || it->second.used < oldest->second.used)) oldest=it;
            if (oldest==texts.end()) {
                for (auto it=texts.begin();it!=texts.end();++it)
                    if (oldest==texts.end() || it->second.used<oldest->second.used) oldest=it;
            }
            bytes -= oldest->second.text.characters.size()*sizeof(Character); texts.erase(oldest);
        }
    }
    void Request(int n, bool render = true) {
        if (n < 0 || n >= static_cast<int>(pages.size())) return;
        // Text is cheap and makes the first rendered bitmap immediately selectable.
        if (!texts.contains(n) && !pendingTexts.contains(n) && !failedTexts.contains(n)) {
            Job j; j.kind=Job::Text; j.generation=generation; j.page=n;
            pendingTexts.insert(n); service->Queue(std::move(j));
        }
        auto key = Key(n);
        if (render && !bitmaps.contains(key) && !pendingRenders.contains(key) && !failedRenders.contains(key)) {
            Job j; j.kind=Job::Render; j.generation=generation; j.page=n;
            j.width=std::get<1>(key); j.height=std::get<2>(key);
            pendingRenders.insert(key); service->Queue(std::move(j));
        }
    }
    void Schedule() {
        auto visible = Visible();
        if (visible != scheduledPages) {
            service->DiscardViews();
            pendingRenders.clear(); pendingTexts.clear();
            scheduledPages = visible;
        }
        for (int n : visible) Request(n);
        // Prefetch only one following page, keeping the queue and cache small.
        if (firstPagePainted && !visible.empty()) Request(visible.back()+1);
        TrimCache();
    }
    void UpdateToolbar() {
        int n = pages.empty() ? 0 : std::clamp(PageAt(scrollY+Scale(8)),0,static_cast<int>(pages.size())-1);
        currentPage = n;
        if (GetFocus()!=pageEdit) SetWindowTextW(pageEdit, pages.empty()?L"":std::to_wstring(n+1).c_str());
        std::wstring count = pages.empty()?L"/ —":L"/ "+std::to_wstring(pages.size());
        SetWindowTextW(countLabel,count.c_str());
        double z=zoom;
        if (!layout.empty() && fitWidth) z=layout[n].width/pages[n].width*72.0/dpi;
        std::wstring percent=std::to_wstring(static_cast<int>(std::lround(z*100)))+L"%";
        SetWindowTextW(zoomLabel,percent.c_str());
        for (HWND h : {pageEdit,minus,plus,fit}) EnableWindow(h,!pages.empty());
    }
    void UpdateScrollbars() {
        auto set=[&](int bar,double offset,double content,int view) {
            constexpr int range=1000000;
            SCROLLINFO si{sizeof(si), SIF_RANGE|SIF_PAGE|SIF_POS|SIF_DISABLENOSCROLL};
            si.nMin=0; si.nMax=range;
            si.nPage=static_cast<UINT>(std::clamp(content>0?view/content*range:static_cast<double>(range),1.0,static_cast<double>(range)));
            double maximum=std::max(0.0,content-view);
            si.nPos=maximum>0?static_cast<int>(offset/maximum*(range-si.nPage+1)):0;
            SetScrollInfo(canvas,bar,&si,TRUE);
        };
        set(SB_VERT,scrollY,totalHeight,viewportH);
        set(SB_HORZ,scrollX,totalWidth,viewportW);
    }
    void Layout(bool preserve = false) {
        if (relayout) return;
        relayout=true;
        int oldPage=PageAt(scrollY);
        double fraction=oldPage>=0?(scrollY-layout[oldPage].y)/std::max(1.0,layout[oldPage].height):0;
        RECT r{}; GetClientRect(canvas,&r);
        viewportW=r.right; viewportH=r.bottom;
        layout.resize(pages.size());
        double top=Margin()+(xfaWarning?Scale(32):0), widest=0;
        for (size_t n=0;n<pages.size();++n) {
            double factor=fitWidth?std::max(40.0,viewportW-Margin()*2.0)/pages[n].width:zoom*dpi/72.0;
            layout[n]={top,pages[n].width*factor,pages[n].height*factor};
            top+=layout[n].height+Margin();
            widest=std::max(widest,layout[n].width);
        }
        totalHeight=pages.empty()?0:top; totalWidth=widest+Margin()*2;
        if (preserve && oldPage>=0 && oldPage<static_cast<int>(layout.size()))
            scrollY=layout[oldPage].y+fraction*layout[oldPage].height;
        scrollY=std::clamp(scrollY,0.0,std::max(0.0,totalHeight-viewportH));
        scrollX=std::clamp(scrollX,0.0,std::max(0.0,totalWidth-viewportW));
        UpdateScrollbars(); UpdateToolbar();
        relayout=false;
        Schedule(); InvalidateRect(canvas,nullptr,FALSE);
    }
    void Scroll(double y,double x) {
        scrollY=std::clamp(y,0.0,std::max(0.0,totalHeight-viewportH));
        scrollX=std::clamp(x,0.0,std::max(0.0,totalWidth-viewportW));
        UpdateScrollbars(); UpdateToolbar(); Schedule(); InvalidateRect(canvas,nullptr,FALSE);
    }
    void ChangeZoom(double factor, bool fitMode = false) {
        if (pages.empty()) return;
        if (fitWidth) zoom=layout[currentPage].width/pages[currentPage].width*72.0/dpi;
        fitWidth=fitMode;
        zoom=std::clamp(zoom*factor,0.25,4.0);
        service->DiscardViews(); pendingRenders.clear(); pendingTexts.clear(); failedRenders.clear();
        Layout(true);
    }
    void Jump() {
        wchar_t value[32]{}; GetWindowTextW(pageEdit,value,32);
        if (pages.empty()) return;
        wchar_t* end=nullptr; long n=wcstol(value,&end,10);
        if (end!=value && !*end && n>=1 && n<=static_cast<long>(pages.size())) Scroll(layout[n-1].y,scrollX);
        SetFocus(canvas); UpdateToolbar();
    }
    void OpenPath(const std::wstring& filename,const std::wstring& password=L"") {
        ++generation;
        path=filename; pages.clear(); layout.clear(); bitmaps.clear(); texts.clear();
        pendingRenders.clear(); pendingTexts.clear(); failedRenders.clear(); failedTexts.clear(); scheduledPages.clear();
        selection=selecting=copying=false; firstPagePainted=false; scrollY=scrollX=0; xfaWarning=false; opening=true;
        status=L"Opening PDF…"; detail=L"";
        std::wstring name=path.substr(path.find_last_of(L"\\/")+1)+L" — "+AppName;
        SetWindowTextW(frame,name.c_str());
        Job j; j.kind=Job::Open; j.generation=generation; j.path=path; j.password=password;
        service->Open(std::move(j));
        if(canvas){Layout(); SetFocus(canvas);}
    }
    void ChooseFile() {
        std::vector<wchar_t> filename(32768);
        OPENFILENAMEW ofn{sizeof(ofn)}; ofn.hwndOwner=frame;
        ofn.lpstrFilter=L"PDF documents (*.pdf)\0*.pdf\0";
        ofn.lpstrFile=filename.data(); ofn.nMaxFile=static_cast<DWORD>(filename.size());
        ofn.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_EXPLORER|OFN_NOCHANGEDIR;
        ofn.lpstrTitle=L"Open PDF";
        if (GetOpenFileNameW(&ofn)) OpenPath(filename.data());
    }
    Location Hit(int x,int y,bool nearest) {
        if (layout.empty()) return {};
        int page=PageAt(y+scrollY);
        if (page<0) return {};
        auto r=PageRect(page);
        if (!nearest && (x<r.left || x>r.right || y<r.top || y>r.bottom)) return {};
        auto it=texts.find(page);
        if (it==texts.end()) { Request(page,false); return {}; }
        it->second.used=++clock;
        double px=(x-r.left)/layout[page].width, py=(y-r.top)/layout[page].height;
        double best=1e30; int chosen=-1;
        for (int i=0;i<static_cast<int>(it->second.text.characters.size());++i) {
            const auto& c=it->second.text.characters[i];
            if (c.right<=c.left || c.bottom<=c.top || c.unicode<32) continue;
            double dx=std::max({static_cast<double>(c.left)-px,0.0,px-c.right});
            double dy=std::max({static_cast<double>(c.top)-py,0.0,py-c.bottom});
            // Vertical proximity dominates, so dragging past a line end stays on that line.
            double distance=dx*dx+dy*dy*100;
            if (distance<best) { best=distance; chosen=i; }
        }
        if (!nearest && best>0.0007) return {};
        return {page,chosen};
    }
    void CopySelection() {
        if (!selection || copying) return;
        if (!copyAllowed) {
            MessageBoxW(frame,L"This PDF does not allow copying text.",L"Copy text",MB_OK|MB_ICONINFORMATION);
            return;
        }
        auto a=anchor,b=caret; if(b<a)std::swap(a,b);
        Job j; j.kind=Job::Copy;j.generation=generation;j.first=a;j.last=b;
        copying=true; service->Queue(std::move(j),true);
    }
    void SelectAll() {
        if (pages.empty()) return;
        anchor={0,0};caret={static_cast<int>(pages.size())-1,INT_MAX};selection=true;
        InvalidateRect(canvas,nullptr,FALSE);
    }
};
std::unique_ptr<App> app;

void DrawCentered(HDC dc,RECT r,const std::wstring& text,HFONT font,COLORREF color,UINT flags=DT_CENTER|DT_VCENTER|DT_SINGLELINE) {
    auto old=SelectObject(dc,font);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
    DrawTextW(dc,text.c_str(),static_cast<int>(text.size()),&r,flags);SelectObject(dc,old);
}
void DrawSelection(HDC dc,App& a,int page,const RECT& rect) {
    if (!a.selection) return;
    auto first=a.anchor,last=a.caret;if(last<first)std::swap(first,last);
    if(page<first.page||page>last.page)return;
    auto it=a.texts.find(page);if(it==a.texts.end())return;
    const auto& chars=it->second.text.characters;
    int begin=page==first.page?first.character:0;
    int end=page==last.page?last.character:static_cast<int>(chars.size())-1;
    end=std::min(end,static_cast<int>(chars.size())-1);
    auto brush=CreateSolidBrush(RGB(179,210,255));auto old=SelectObject(dc,brush);
    auto oldPen=SelectObject(dc,GetStockObject(NULL_PEN));int oldRop=SetROP2(dc,R2_MASKPEN);
    RECT run{};bool haveRun=false;
    auto flush=[&]{if(haveRun)Rectangle(dc,run.left,run.top-1,run.right,run.bottom+1);};
    for(int i=std::max(0,begin);i<=end;++i) {
        const auto& c=chars[i];if(c.right<=c.left||c.bottom<=c.top)continue;
        int x=rect.left+static_cast<int>(std::floor(c.left*a.layout[page].width));
        int y=rect.top+static_cast<int>(std::floor(c.top*a.layout[page].height));
        int right=rect.left+static_cast<int>(std::ceil(c.right*a.layout[page].width));
        int bottom=rect.top+static_cast<int>(std::ceil(c.bottom*a.layout[page].height));
        RECT next{x,y,std::max(x+1,right),std::max(y+1,bottom)};
        if(!haveRun){run=next;haveRun=true;continue;}
        double h=std::max(1L,std::min(run.bottom-run.top,next.bottom-next.top));
        double w=std::max(1L,std::min(run.right-run.left,next.right-next.left));
        double overlapY=std::min(run.bottom,next.bottom)-std::max(run.top,next.top);
        double overlapX=std::min(run.right,next.right)-std::max(run.left,next.left);
        double gapX=std::max(0L,std::max(run.left,next.left)-std::min(run.right,next.right));
        double gapY=std::max(0L,std::max(run.top,next.top)-std::min(run.bottom,next.bottom));
        if((overlapY>=h*.45&&gapX<=std::max(4.0,h*.9)) ||
           (overlapX>=w*.45&&gapY<=std::max(4.0,w*.9))) {
            run.left=std::min(run.left,next.left);run.top=std::min(run.top,next.top);
            run.right=std::max(run.right,next.right);run.bottom=std::max(run.bottom,next.bottom);
        } else {flush();run=next;}
    }
    flush();
    SetROP2(dc,oldRop);SelectObject(dc,oldPen);SelectObject(dc,old);DeleteObject(brush);
}
void MaybeWriteBenchmark(App& a) {
    if(benchmarkPath.empty()||benchmarkWritten||a.pages.empty())return;
    auto key=a.Key(0);
    if(!a.bitmaps.contains(key)||!a.texts.contains(0))return;
    benchmarkWritten=true;
    startupPhases[8]=ElapsedMs();
    // Include composition in the instrumented endpoint. The launcher uses the
    // absolute QPC value below to include process creation and loader time.
    HMODULE dwm=LoadLibraryExW(L"dwmapi.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(dwm){auto flush=reinterpret_cast<HRESULT(WINAPI*)()>(GetProcAddress(dwm,"DwmFlush"));if(flush)flush();FreeLibrary(dwm);}
    LARGE_INTEGER tick{},frequency{};QueryPerformanceCounter(&tick);QueryPerformanceFrequency(&frequency);
    double elapsed=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count();
    std::ofstream out{std::filesystem::path(benchmarkPath)};
    out<<"{\"main_to_page_ms\":"<<elapsed<<",\"present_qpc\":"<<tick.QuadPart<<",\"qpc_frequency\":"<<frequency.QuadPart
       <<",\"pages\":"<<a.pages.size()<<",\"phases_ms\":[";
    for(size_t n=0;n<std::size(startupPhases);++n){if(n)out<<",";out<<startupPhases[n];}
    out<<"],\"endpoint\":\"paint and composition completed; bitmap and text ready\"}\n";
    out.close();
    PostMessageW(a.frame,WM_CLOSE,0,0);
}
void PaintCanvas(HWND hwnd,App& a) {
    PAINTSTRUCT ps{};HDC target=BeginPaint(hwnd,&ps);
    RECT bounds{};GetClientRect(hwnd,&bounds);
    if(bounds.right<=0||bounds.bottom<=0){EndPaint(hwnd,&ps);return;}
    HDC dc=CreateCompatibleDC(target);HBITMAP buffer=CreateCompatibleBitmap(target,bounds.right,bounds.bottom);
    auto old=SelectObject(dc,buffer);
    bool paintedPage=false;
    auto background=CreateSolidBrush(RGB(234,236,238));FillRect(dc,&bounds,background);DeleteObject(background);
    if(a.pages.empty()) {
        // Decode the embedded branding only for the empty welcome window;
        // opening a PDF directly does not load it on the first-page path.
        if(a.path.empty()&&bounds.bottom>=a.Scale(270)) {
            a.LoadBrandLogo();
            if(a.brandLogo) {
                int width=std::min(a.Scale(360),static_cast<int>(bounds.right)-a.Scale(60));
                int height=MulDiv(width,static_cast<int>(a.brandHeight),static_cast<int>(a.brandWidth));
                HDC logoDC=CreateCompatibleDC(dc);auto previous=SelectObject(logoDC,a.brandLogo);
                BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
                AlphaBlend(dc,(bounds.right-width)/2,bounds.bottom/2-a.Scale(70)-height,width,height,
                    logoDC,0,0,static_cast<int>(a.brandWidth),static_cast<int>(a.brandHeight),blend);
                SelectObject(logoDC,previous);DeleteDC(logoDC);
            }
        }
        RECT title{a.Scale(24),bounds.bottom/2-a.Scale(45),bounds.right-a.Scale(24),bounds.bottom/2};
        DrawCentered(dc,title,a.status,a.largeFont,RGB(55,60,65));
        RECT detail{a.Scale(38),bounds.bottom/2+a.Scale(8),bounds.right-a.Scale(38),bounds.bottom/2+a.Scale(80)};
        DrawCentered(dc,detail,a.detail,a.font,RGB(100,105,110),DT_CENTER|DT_WORDBREAK);
    } else {
        for(int page:a.Visible()) {
            auto r=a.PageRect(page);
            RECT shadow{r.left+a.Scale(2),r.top+a.Scale(2),r.right+a.Scale(2),r.bottom+a.Scale(2)};
            auto b=CreateSolidBrush(RGB(210,213,216));FillRect(dc,&shadow,b);DeleteObject(b);
            FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
            auto key=a.Key(page);auto found=a.bitmaps.find(key);
            if(found!=a.bitmaps.end()) {
                paintedPage=true;
                auto& image=found->second.image;found->second.used=++a.clock;
                BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth=image.width;info.bmiHeader.biHeight=-image.height;
                info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
                SetStretchBltMode(dc,COLORONCOLOR);
                StretchDIBits(dc,r.left,r.top,r.right-r.left,r.bottom-r.top,0,0,image.width,image.height,
                    image.bgra.data(),&info,DIB_RGB_COLORS,SRCCOPY);
                DrawSelection(dc,a,page,r);
            } else {
                RECT label=r;label.top=std::max(0L,r.top);label.bottom=std::min(bounds.bottom,r.bottom);
                DrawCentered(dc,label,a.failedRenders.contains(key)?L"This page could not be displayed.":L"Loading page…",a.font,RGB(120,125,130));
            }
        }
        if(a.xfaWarning) {
            RECT banner{0,0,bounds.right,a.Scale(30)};
            auto b=CreateSolidBrush(RGB(255,244,210));FillRect(dc,&banner,b);DeleteObject(b);
            DrawCentered(dc,banner,L"XFA form content is unsupported. Available PDF page content is shown.",a.font,RGB(100,75,25));
        }
    }
    BitBlt(target,0,0,bounds.right,bounds.bottom,dc,0,0,SRCCOPY);
    SelectObject(dc,old);DeleteObject(buffer);DeleteDC(dc);EndPaint(hwnd,&ps);
    if(paintedPage&&!a.firstPagePainted){a.firstPagePainted=true;PostMessageW(a.frame,WM_PREFETCH,0,0);}
    GdiFlush();MaybeWriteBenchmark(a);
}

struct PasswordState { std::wstring password; };
INT_PTR CALLBACK PasswordProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    auto* s=reinterpret_cast<PasswordState*>(GetWindowLongPtrW(hwnd,DWLP_USER));
    if(msg==WM_INITDIALOG) {
        s=reinterpret_cast<PasswordState*>(lp);SetWindowLongPtrW(hwnd,DWLP_USER,lp);
        RECT owner{},dialog{};GetWindowRect(GetParent(hwnd),&owner);GetWindowRect(hwnd,&dialog);
        SetWindowPos(hwnd,nullptr,owner.left+(owner.right-owner.left-(dialog.right-dialog.left))/2,
            owner.top+(owner.bottom-owner.top-(dialog.bottom-dialog.top))/2,0,0,SWP_NOSIZE|SWP_NOZORDER);
        SendDlgItemMessageW(hwnd,10,EM_SETLIMITTEXT,4096,0);
        return TRUE;
    }
    if(!s)return FALSE;
    if(msg==WM_COMMAND) {
        if(LOWORD(wp)==IDOK) {
            HWND edit=GetDlgItem(hwnd,10);
            int n=GetWindowTextLengthW(edit);std::vector<wchar_t> value(static_cast<size_t>(n)+1);
            GetWindowTextW(edit,value.data(),n+1);s->password=value.data();
            SecureZeroMemory(value.data(),value.size()*sizeof(wchar_t));
            EndDialog(hwnd,IDOK);return TRUE;
        }
        if(LOWORD(wp)==IDCANCEL){EndDialog(hwnd,IDCANCEL);return TRUE;}
    }
    if(msg==WM_CLOSE){EndDialog(hwnd,IDCANCEL);return TRUE;}
    return FALSE;
}
bool AskPassword(App& a,std::wstring& password) {
    PasswordState s;
    INT_PTR result=DialogBoxParamW(instance,MAKEINTRESOURCEW(102),a.frame,PasswordProc,reinterpret_cast<LPARAM>(&s));
    if(result==-1) {
        MessageBoxW(a.frame,L"The password window could not be opened.",AppName,MB_OK|MB_ICONERROR);
        return false;
    }
    password=std::move(s.password);
    if(IsWindow(a.canvas))SetFocus(a.canvas);
    return result==IDOK;
}
void AcceptResult(App& a,std::unique_ptr<Result> r) {
    if(r->job.generation!=a.generation)return;
    if(r->job.kind==Job::Open) {
        startupPhases[5]=ElapsedMs();
        a.opening=false;
        if(!r->opened || !r->error.empty()) {
            a.status=L"Could not open this PDF";
            a.detail=!r->error.empty()?r->error:r->opened.message;
            if(a.detail.empty())a.detail=L"The file is unavailable, damaged, or unsupported.";
            a.Layout();
            if(r->opened.error==PdfError::Password) {
                std::wstring password;
                if(AskPassword(a,password))a.OpenPath(a.path,password);
                if(!password.empty())SecureZeroMemory(password.data(),password.size()*sizeof(wchar_t));
            }
            return;
        }
        a.pages=std::move(r->opened.pages);a.copyAllowed=r->opened.copyAllowed;a.xfaWarning=r->opened.xfaWarning;
        a.status=L"Empty PDF";a.detail=L"This document contains no pages.";
        a.fitWidth=true;a.zoom=1.0;a.Layout();SetFocus(a.canvas);
    } else if(r->job.kind==Job::Render) {
        if(r->job.page==0)startupPhases[6]=ElapsedMs();
        RenderKey key{r->job.page,r->job.width,r->job.height};a.pendingRenders.erase(key);
        if(r->rendered.error==PdfError::None&&!r->rendered.bgra.empty()&&r->error.empty())
            a.bitmaps[key]={std::move(r->rendered),++a.clock};
        else a.failedRenders.insert(key);
        a.TrimCache();InvalidateRect(a.canvas,nullptr,FALSE);
    } else if(r->job.kind==Job::Text) {
        if(r->job.page==0)startupPhases[7]=ElapsedMs();
        a.pendingTexts.erase(r->job.page);
        if(r->text.error==PdfError::None&&r->error.empty()&&r->text.characters.size()*sizeof(Character)<=TextBudget)
            a.texts[r->job.page]={std::move(r->text),++a.clock};
        else a.failedTexts.insert(r->job.page);
        a.TrimCache();InvalidateRect(a.canvas,nullptr,FALSE);
    } else {
        a.copying=false;
        if(!r->error.empty()){MessageBoxW(a.frame,r->error.c_str(),L"Copy text",MB_OK|MB_ICONINFORMATION);return;}
        if(r->copied.empty())return;
        if(OpenClipboard(a.frame)) {
            size_t bytes=(r->copied.size()+1)*sizeof(wchar_t);HGLOBAL data=GlobalAlloc(GMEM_MOVEABLE,bytes);
            if(data){void* mem=GlobalLock(data);if(mem){memcpy(mem,r->copied.c_str(),bytes);GlobalUnlock(data);
                EmptyClipboard();if(!SetClipboardData(CF_UNICODETEXT,data))GlobalFree(data);}else GlobalFree(data);}
            CloseClipboard();
        }
    }
}
void KeyAction(App& a,WPARAM key,bool ctrl) {
    if(ctrl) {
        if(key=='O'){a.ChooseFile();return;}
        if(key=='C'){a.CopySelection();return;}
        if(key=='A'){a.SelectAll();return;}
        if(key=='W'){SendMessageW(a.frame,WM_CLOSE,0,0);return;}
        if(key==VK_ADD||key==VK_OEM_PLUS){a.ChangeZoom(1.2);return;}
        if(key==VK_SUBTRACT||key==VK_OEM_MINUS){a.ChangeZoom(1/1.2);return;}
        if(key=='0'||key==VK_NUMPAD0){a.ChangeZoom(1,true);return;}
    }
    switch(key) {
    case VK_DOWN:a.Scroll(a.scrollY+a.Scale(40),a.scrollX);break;
    case VK_UP:a.Scroll(a.scrollY-a.Scale(40),a.scrollX);break;
    case VK_LEFT:a.Scroll(a.scrollY,a.scrollX-a.Scale(40));break;
    case VK_RIGHT:a.Scroll(a.scrollY,a.scrollX+a.Scale(40));break;
    case VK_NEXT:case VK_SPACE:a.Scroll(a.scrollY+a.viewportH*.9,a.scrollX);break;
    case VK_PRIOR:a.Scroll(a.scrollY-a.viewportH*.9,a.scrollX);break;
    case VK_HOME:a.Scroll(0,0);break;
    case VK_END:a.Scroll(a.totalHeight,a.scrollX);break;
    case VK_ESCAPE:a.selection=false;InvalidateRect(a.canvas,nullptr,FALSE);break;
    }
}
LRESULT CALLBACK CanvasProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(!app)return DefWindowProcW(hwnd,msg,wp,lp);auto& a=*app;
    switch(msg) {
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:PaintCanvas(hwnd,a);return 0;
    case WM_SIZE:a.Layout(true);return 0;
    case WM_GETDLGCODE:return DLGC_WANTARROWS|DLGC_WANTCHARS;
    case WM_KEYDOWN:KeyAction(a,wp,(GetKeyState(VK_CONTROL)&0x8000)!=0);return 0;
    case WM_MOUSEWHEEL:{
        double delta=GET_WHEEL_DELTA_WPARAM(wp)/120.0;
        if(GET_KEYSTATE_WPARAM(wp)&MK_CONTROL)a.ChangeZoom(std::pow(1.2,delta));
        else if(GET_KEYSTATE_WPARAM(wp)&MK_SHIFT)a.Scroll(a.scrollY,a.scrollX-delta*a.Scale(90));
        else a.Scroll(a.scrollY-delta*a.Scale(90),a.scrollX);
        return 0;}
    case WM_MOUSEHWHEEL:a.Scroll(a.scrollY,a.scrollX+GET_WHEEL_DELTA_WPARAM(wp)/120.0*a.Scale(90));return 0;
    case WM_VSCROLL:case WM_HSCROLL:{
        bool vertical=msg==WM_VSCROLL;double offset=vertical?a.scrollY:a.scrollX;
        double length=vertical?a.totalHeight:a.totalWidth;int view=vertical?a.viewportH:a.viewportW;
        switch(LOWORD(wp)) {
        case SB_LINEUP:offset-=a.Scale(40);break;case SB_LINEDOWN:offset+=a.Scale(40);break;
        case SB_PAGEUP:offset-=view*.9;break;case SB_PAGEDOWN:offset+=view*.9;break;
        case SB_TOP:offset=0;break;case SB_BOTTOM:offset=length;break;
        case SB_THUMBTRACK:case SB_THUMBPOSITION:{
            SCROLLINFO si{sizeof(si),SIF_ALL};GetScrollInfo(hwnd,vertical?SB_VERT:SB_HORZ,&si);
            offset=static_cast<double>(si.nTrackPos)/std::max(1,si.nMax-static_cast<int>(si.nPage)+1)*std::max(0.0,length-view);break;}
        }
        if(vertical)a.Scroll(offset,a.scrollX);else a.Scroll(a.scrollY,offset);return 0;}
    case WM_LBUTTONDOWN:{
        SetFocus(hwnd);a.selection=false;
        a.anchor=a.caret=a.Hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp),false);
        if(a.anchor.character<0) {
            int page=a.PageAt(GET_Y_LPARAM(lp)+a.scrollY);
            if(a.failedTexts.contains(page))MessageBoxW(a.frame,L"Text selection is unavailable on this page. Its text data is unsupported or exceeds the reader's memory limit.",L"Select text",MB_OK|MB_ICONINFORMATION);
        }
        a.selecting=a.anchor.character>=0;a.mouseDown={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        if(a.selecting){SetCapture(hwnd);SetTimer(hwnd,1,30,nullptr);}
        InvalidateRect(hwnd,nullptr,FALSE);return 0;}
    case WM_MOUSEMOVE:{
        if(a.selecting) {
            auto loc=a.Hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp),true);
            if(loc.character>=0)a.caret=loc;
            if(std::abs(GET_X_LPARAM(lp)-a.mouseDown.x)+std::abs(GET_Y_LPARAM(lp)-a.mouseDown.y)>a.Scale(3))a.selection=true;
            InvalidateRect(hwnd,nullptr,FALSE);
        }
        auto hit=a.Hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp),false);
        SetCursor(LoadCursorW(nullptr,hit.character>=0?IDC_IBEAM:IDC_ARROW));return 0;}
    case WM_TIMER:{
        if(wp==1&&a.selecting){POINT p{};GetCursorPos(&p);ScreenToClient(hwnd,&p);
            double delta=p.y<0?std::max(-a.Scale(70),static_cast<int>(p.y)):p.y>a.viewportH?std::min(a.Scale(70),static_cast<int>(p.y)-a.viewportH):0;
            if(delta){a.Scroll(a.scrollY+delta,a.scrollX);auto loc=a.Hit(p.x,p.y,true);
                if(loc.character>=0){a.caret=loc;a.selection=true;}InvalidateRect(hwnd,nullptr,FALSE);}}
        return 0;}
    case WM_LBUTTONUP:a.selecting=false;KillTimer(hwnd,1);if(GetCapture()==hwnd)ReleaseCapture();return 0;
    case WM_CAPTURECHANGED:a.selecting=false;KillTimer(hwnd,1);return 0;
    case WM_LBUTTONDBLCLK:{
        auto loc=a.Hit(GET_X_LPARAM(lp),GET_Y_LPARAM(lp),false);
        if(loc.character<0)return 0;auto& chars=a.texts[loc.page].text.characters;
        auto word=[](uint32_t c){return c>=128||iswalnum(static_cast<wint_t>(c))||c=='_';};
        int first=loc.character,last=loc.character;
        if(word(chars[first].unicode)){while(first>0&&word(chars[first-1].unicode))--first;
            while(last+1<static_cast<int>(chars.size())&&word(chars[last+1].unicode))++last;}
        a.anchor={loc.page,first};a.caret={loc.page,last};a.selection=true;InvalidateRect(hwnd,nullptr,FALSE);return 0;}
    case WM_CONTEXTMENU:{
        HMENU menu=CreatePopupMenu();AppendMenuW(menu,MF_STRING|((a.selection&&a.copyAllowed)?MF_ENABLED:MF_GRAYED),1,L"Copy\tCtrl+C");
        POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};if(p.x==-1){p={a.Scale(30),a.Scale(30)};ClientToScreen(hwnd,&p);}
        if(TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,hwnd,nullptr)==1)a.CopySelection();
        DestroyMenu(menu);return 0;}
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
LRESULT CALLBACK PageEditProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR) {
    if(app&&msg==WM_KEYDOWN&&wp==VK_RETURN){app->Jump();return 0;}
    if(app&&msg==WM_KEYDOWN&&wp==VK_ESCAPE){SetFocus(app->canvas);app->UpdateToolbar();return 0;}
    return DefSubclassProc(hwnd,msg,wp,lp);
}
void CreateFonts(App& a) {
    if(a.font)DeleteObject(a.font);if(a.largeFont)DeleteObject(a.largeFont);
    a.font=CreateFontW(-a.Scale(14),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    a.largeFont=CreateFontW(-a.Scale(23),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    for(HWND h:{a.open,a.pageLabel,a.pageEdit,a.countLabel,a.minus,a.plus,a.zoomLabel,a.fit})
        if(h)SendMessageW(h,WM_SETFONT,reinterpret_cast<WPARAM>(a.font),TRUE);
}
void Arrange(App& a) {
    RECT r{};GetClientRect(a.frame,&r);int y=a.Scale(8),h=a.Scale(28),x=a.Scale(10);
    auto place=[&](HWND v,int w){MoveWindow(v,x,y,a.Scale(w),h,TRUE);x+=a.Scale(w);};
    place(a.open,60);x+=a.Scale(18);place(a.pageLabel,36);place(a.pageEdit,46);x+=a.Scale(5);place(a.countLabel,62);
    x+=a.Scale(16);place(a.minus,28);place(a.zoomLabel,52);place(a.plus,28);x+=a.Scale(12);place(a.fit,76);
    MoveWindow(a.canvas,0,a.Toolbar(),r.right,std::max(0L,r.bottom-a.Toolbar()),TRUE);
}
void DrawButton(const DRAWITEMSTRUCT& d,App& a) {
    HDC dc=d.hDC;RECT r=d.rcItem;bool down=d.itemState&ODS_SELECTED,disabled=d.itemState&ODS_DISABLED;
    COLORREF background=down?RGB(223,230,236):RGB(250,250,250);
    auto brush=CreateSolidBrush(background);FillRect(dc,&r,brush);DeleteObject(brush);
    wchar_t text[64]{};GetWindowTextW(d.hwndItem,text,64);
    DrawCentered(dc,r,text,a.font,disabled?RGB(165,168,170):RGB(40,44,48));
    if(d.itemState&ODS_FOCUS){InflateRect(&r,-2,-2);DrawFocusRect(dc,&r);}
}
LRESULT CALLBACK FrameProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_CREATE:{
        app=std::make_unique<App>();auto& a=*app;a.frame=hwnd;a.dpi=GetDpiForWindow(hwnd);
        a.service=std::make_unique<Service>(hwnd);
        // Overlap sandbox/document startup with constructing and showing the UI.
        if(!initialPath.empty()){a.OpenPath(initialPath);startupPhases[4]=ElapsedMs();initialPath.clear();}
        auto child=[&](const wchar_t* cls,const wchar_t* text,DWORD style,int id,DWORD ex=0) {
            return CreateWindowExW(ex,cls,text,WS_CHILD|WS_VISIBLE|style,0,0,0,0,hwnd,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),instance,nullptr);
        };
        a.open=child(L"BUTTON",L"Open",WS_TABSTOP|BS_OWNERDRAW,ID_OPEN);
        a.pageLabel=child(L"STATIC",L"Page",SS_CENTERIMAGE,0);
        a.pageEdit=child(L"EDIT",L"",WS_TABSTOP|ES_NUMBER|ES_CENTER|ES_AUTOHSCROLL,ID_PAGE,WS_EX_CLIENTEDGE);
        SendMessageW(a.pageEdit,EM_SETLIMITTEXT,8,0);
        SetWindowSubclass(a.pageEdit,PageEditProc,1,0);
        a.countLabel=child(L"STATIC",L"/ —",SS_CENTERIMAGE,0);
        a.minus=child(L"BUTTON",L"−",WS_TABSTOP|BS_OWNERDRAW,ID_MINUS);
        a.zoomLabel=child(L"STATIC",L"100%",SS_CENTER|SS_CENTERIMAGE,0);
        a.plus=child(L"BUTTON",L"+",WS_TABSTOP|BS_OWNERDRAW,ID_PLUS);
        a.fit=child(L"BUTTON",L"Fit width",WS_TABSTOP|BS_OWNERDRAW,ID_FIT);
        a.canvas=child(L"TinyPdfCanvas",L"PDF document",WS_TABSTOP|WS_VSCROLL|WS_HSCROLL,0);
        CreateFonts(a);Arrange(a);a.UpdateToolbar();DragAcceptFiles(hwnd,TRUE);
        return 0;}
    case WM_SIZE:if(app)Arrange(*app);return 0;
    case WM_GETMINMAXINFO:{
        auto* m=reinterpret_cast<MINMAXINFO*>(lp);int dpi=app?app->dpi:96;
        m->ptMinTrackSize={MulDiv(530,dpi,96),MulDiv(320,dpi,96)};return 0;}
    case WM_DPICHANGED:if(app){app->dpi=HIWORD(wp);CreateFonts(*app);auto* r=reinterpret_cast<RECT*>(lp);
        for(int size:{ICON_BIG,ICON_SMALL}) {
            int cx=GetSystemMetricsForDpi(size==ICON_BIG?SM_CXICON:SM_CXSMICON,app->dpi);
            int cy=GetSystemMetricsForDpi(size==ICON_BIG?SM_CYICON:SM_CYSMICON,app->dpi);
            SendMessageW(hwnd,WM_SETICON,size,reinterpret_cast<LPARAM>(LoadImageW(instance,MAKEINTRESOURCEW(101),IMAGE_ICON,cx,cy,LR_SHARED)));
        }
        SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);Arrange(*app);}return 0;
    case WM_COMMAND:if(app) {
        switch(LOWORD(wp)) {
        case ID_OPEN:app->ChooseFile();break;
        case ID_MINUS:app->ChangeZoom(1/1.2);SetFocus(app->canvas);break;
        case ID_PLUS:app->ChangeZoom(1.2);SetFocus(app->canvas);break;
        case ID_FIT:app->ChangeZoom(1,true);SetFocus(app->canvas);break;
        }
        return 0;}break;
    case WM_DRAWITEM:if(app){DrawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp),*app);return TRUE;}break;
    case WM_CTLCOLORSTATIC:{
        auto dc=reinterpret_cast<HDC>(wp);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(60,64,68));
        static HBRUSH b=CreateSolidBrush(RGB(250,250,250));return reinterpret_cast<LRESULT>(b);}
    case WM_ERASEBKGND:{
        RECT r{};GetClientRect(hwnd,&r);r.bottom=app?app->Toolbar():44;
        auto b=CreateSolidBrush(RGB(250,250,250));FillRect(reinterpret_cast<HDC>(wp),&r,b);DeleteObject(b);return 1;}
    case WM_DROPFILES:if(app) {
        HDROP drop=reinterpret_cast<HDROP>(wp);UINT count=DragQueryFileW(drop,0xffffffff,nullptr,0);
        for(UINT n=0;n<count;++n){UINT len=DragQueryFileW(drop,n,nullptr,0);std::vector<wchar_t> path(len+1);
            DragQueryFileW(drop,n,path.data(),len+1);
            if(n==0)app->OpenPath(path.data());
            else {wchar_t exe[32768]{};GetModuleFileNameW(nullptr,exe,32768);std::wstring args=L"\""+std::wstring(path.data())+L"\"";
                ShellExecuteW(hwnd,L"open",exe,args.c_str(),nullptr,SW_SHOWNORMAL);}
        }
        DragFinish(drop);return 0;}break;
    case WM_RESULT:if(app){AcceptResult(*app,std::unique_ptr<Result>(reinterpret_cast<Result*>(lp)));return 0;}break;
    case WM_PREFETCH:if(app){app->Schedule();return 0;}break;
    case WM_CLOSE:DestroyWindow(hwnd);return 0;
    case WM_DESTROY:if(app){app->service.reset();if(app->font)DeleteObject(app->font);if(app->largeFont)DeleteObject(app->largeFont);if(app->brandLogo)DeleteObject(app->brandLogo);}
        PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
}

int WINAPI wWinMain(HINSTANCE hInstance,HINSTANCE,PWSTR,int show) {
    started=std::chrono::steady_clock::now();instance=hInstance;
    int argc=0;wchar_t** argv=CommandLineToArgvW(GetCommandLineW(),&argc);
    if(argc>1&&wcscmp(argv[1],L"--pdf-worker")==0){int rc=PdfWorkerMain(argc,argv);LocalFree(argv);return rc;}
    if(argc>1&&wcscmp(argv[1],L"--cleanup-profile")==0){HRESULT hr=DeleteAppContainerProfile(L"TinyPdf.Reader");LocalFree(argv);return FAILED(hr)?1:0;}
    if(argc>1&&wcscmp(argv[1],L"--benchmark")==0&&argc>=4){initialPath=argv[2];benchmarkPath=argv[3];}
    else if(argc>1)initialPath=argv[1];
    LocalFree(argv);
    HANDLE running=CreateMutexW(nullptr,FALSE,L"Local\\TinyPdf.Reader.Running");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    startupPhases[0]=ElapsedMs();
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_STANDARD_CLASSES};InitCommonControlsEx(&controls);
    startupPhases[1]=ElapsedMs();
    int dpi=GetDpiForSystem();
    WNDCLASSEXW wc{sizeof(wc)};wc.hInstance=instance;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.hIcon=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(101),IMAGE_ICON,GetSystemMetricsForDpi(SM_CXICON,dpi),GetSystemMetricsForDpi(SM_CYICON,dpi),LR_SHARED));
    if(!wc.hIcon)wc.hIcon=LoadIconW(nullptr,IDI_APPLICATION);
    wc.hIconSm=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(101),IMAGE_ICON,GetSystemMetricsForDpi(SM_CXSMICON,dpi),GetSystemMetricsForDpi(SM_CYSMICON,dpi),LR_SHARED));
    wc.lpfnWndProc=FrameProc;wc.lpszClassName=L"TinyPdfFrame";RegisterClassExW(&wc);
    wc.hIcon=nullptr;wc.hIconSm=nullptr;wc.lpfnWndProc=CanvasProc;wc.lpszClassName=L"TinyPdfCanvas";wc.style=CS_DBLCLKS;RegisterClassExW(&wc);
    int w=MulDiv(960,dpi,96),h=MulDiv(800,dpi,96);
    RECT work{};SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    w=std::min(w,static_cast<int>(work.right-work.left)-40);h=std::min(h,static_cast<int>(work.bottom-work.top)-40);
    HWND frame=CreateWindowExW(0,L"TinyPdfFrame",AppName,WS_OVERLAPPEDWINDOW,
        work.left+(work.right-work.left-w)/2,work.top+(work.bottom-work.top-h)/2,w,h,nullptr,nullptr,instance,nullptr);
    if(!frame)return 1;
    startupPhases[2]=ElapsedMs();
    ShowWindow(frame,show==SW_HIDE?SW_SHOWNORMAL:show);UpdateWindow(frame);
    startupPhases[3]=ElapsedMs();
    SetFocus(app->canvas);
    MSG msg{};
    while(GetMessageW(&msg,nullptr,0,0)>0) {
        bool ctrl=(GetKeyState(VK_CONTROL)&0x8000)!=0;
        if(app&&msg.message==WM_KEYDOWN&&ctrl&&(msg.wParam=='O'||msg.wParam=='W')){KeyAction(*app,msg.wParam,true);continue;}
        if(app&&msg.message==WM_KEYDOWN&&msg.wParam==VK_TAB) {
            HWND next=GetNextDlgTabItem(frame,GetFocus(),(GetKeyState(VK_SHIFT)&0x8000)!=0);
            if(next){SetFocus(next);continue;}
        }
        TranslateMessage(&msg);DispatchMessageW(&msg);
    }
    // Drain posted results after the background queue has stopped.
    while(PeekMessageW(&msg,frame,WM_RESULT,WM_RESULT,PM_REMOVE))delete reinterpret_cast<Result*>(msg.lParam);
    app.reset();if(running)CloseHandle(running);CoUninitialize();return static_cast<int>(msg.wParam);
}
