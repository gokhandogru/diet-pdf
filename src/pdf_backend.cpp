#include "pdf_backend.h"
#include <windows.h>
#include <userenv.h>
#include <aclapi.h>
#include <sddl.h>
#include <fpdfview.h>
#include <fpdf_text.h>
#include <fpdf_formfill.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <string_view>

#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "advapi32.lib")

namespace tiny {
namespace {
constexpr uint32_t kMagic = 0x31524450; // PDR1
constexpr uint32_t kMaxPages = 100000;
constexpr uint32_t kMaxCharacters = 1000000;
constexpr uint32_t kMaxPixels = 16 * 1024 * 1024;
constexpr uint32_t kMaxMessage = kMaxPixels * 4 + 4096;
constexpr wchar_t kProfile[] = L"TinyPdf.Reader";
constexpr DWORD kTimeoutMs = 60000;
enum class Command : uint32_t { Open = 1, Render = 2, Text = 3, Quit = 4 };

struct Header {
    uint32_t magic = kMagic;
    uint32_t command = 0;
    uint32_t size = 0;
    uint32_t status = 0;
};
struct OpenWire { uint32_t pages, flags; };
struct RenderWire { int32_t page, width, height; };
struct ImageWire { int32_t width, height; };
static_assert(sizeof(Character) == 20);
static_assert(sizeof(PageInfo) == 16);

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE value) : value_(value) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(other.release()) {}
    Handle& operator=(Handle&& other) noexcept { if (this != &other) reset(other.release()); return *this; }
    HANDLE get() const { return value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
    HANDLE release() { HANDLE value = value_; value_ = nullptr; return value; }
    void reset(HANDLE value = nullptr) { if (*this) CloseHandle(value_); value_ = value; }
private:
    HANDLE value_ = nullptr;
};

std::wstring WindowsError(DWORD error) {
    wchar_t* buffer = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, error, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring result = buffer ? buffer : L"Windows error " + std::to_wstring(error);
    if (buffer) LocalFree(buffer);
    while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n' || result.back() == L' ')) result.pop_back();
    return result;
}

std::wstring ExePath() {
    std::wstring path(32768, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return path;
}

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (length <= 0 || length > 4096) return {};
    std::string result(length, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
    return result;
}

bool WriteAll(HANDLE pipe, const void* data, size_t size) {
    const auto* cursor = static_cast<const uint8_t*>(data);
    while (size) {
        DWORD wrote = 0;
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(size, 65536));
        if (!WriteFile(pipe, cursor, chunk, &wrote, nullptr) || !wrote) return false;
        cursor += wrote;
        size -= wrote;
    }
    return true;
}

bool ReadAll(HANDLE pipe, void* data, size_t size) {
    auto* cursor = static_cast<uint8_t*>(data);
    while (size) {
        DWORD read = 0;
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(size, 65536));
        if (!ReadFile(pipe, cursor, chunk, &read, nullptr) || !read) return false;
        cursor += read;
        size -= read;
    }
    return true;
}

bool Send(HANDLE pipe, Command command, PdfError error, const void* data, size_t size) {
    if (size > kMaxMessage) return false;
    Header header{kMagic, static_cast<uint32_t>(command), static_cast<uint32_t>(size), static_cast<uint32_t>(error)};
    return WriteAll(pipe, &header, sizeof(header)) && (!size || WriteAll(pipe, data, size));
}

bool SendError(HANDLE pipe, Command command, PdfError error, const std::wstring& message) {
    return Send(pipe, command, error, message.data(), std::min<size_t>(message.size(), 2048) * sizeof(wchar_t));
}

template<typename T> void Append(std::vector<uint8_t>& destination, const T& value) {
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&value);
    destination.insert(destination.end(), bytes, bytes + sizeof(T));
}

bool GrantReadExecute(const std::wstring& path, PSID sid, bool directory, DWORD& error) {
    PACL oldAcl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    error = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                 nullptr, nullptr, &oldAcl, nullptr, &descriptor);
    if (error != ERROR_SUCCESS) return false;
    // Installed files keep this SID-specific grant. Checking it avoids rewriting
    // the directory ACL (and propagating it to license files) on every launch.
    if (oldAcl) {
        for (DWORD i = 0; i < oldAcl->AceCount; ++i) {
            void* raw = nullptr;
            if (!GetAce(oldAcl, i, &raw)) continue;
            auto* header = static_cast<ACE_HEADER*>(raw);
            if (header->AceType != ACCESS_ALLOWED_ACE_TYPE || (header->AceFlags & INHERIT_ONLY_ACE)) continue;
            auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(raw);
            const DWORD needed = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
            const bool rights = (allowed->Mask & needed) == needed
                || (allowed->Mask & (GENERIC_READ | GENERIC_EXECUTE)) == (GENERIC_READ | GENERIC_EXECUTE);
            const bool inheritance = !directory || (header->AceFlags & (CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE))
                == (CONTAINER_INHERIT_ACE | OBJECT_INHERIT_ACE);
            if (rights && inheritance && EqualSid(sid, &allowed->SidStart)) {
                LocalFree(descriptor);
                return true;
            }
        }
    }
    // SET_ACCESS replaces this principal's prior entry instead of growing the
    // ACL on every launch. Nothing is granted to other principals.
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = directory ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
    access.Trustee.ptstrName = static_cast<LPWSTR>(sid);
    PACL newAcl = nullptr;
    error = SetEntriesInAclW(1, &access, oldAcl, &newAcl);
    if (error == ERROR_SUCCESS) {
        error = SetNamedSecurityInfoW(const_cast<LPWSTR>(path.c_str()), SE_FILE_OBJECT,
                                     DACL_SECURITY_INFORMATION, nullptr, nullptr, newAcl, nullptr);
    }
    if (newAcl) LocalFree(newAcl);
    LocalFree(descriptor);
    return error == ERROR_SUCCESS;
}

bool IsAppContainer() {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    Handle token(raw);
    DWORD isContainer = 0, returned = 0;
    if (!GetTokenInformation(token.get(), TokenIsAppContainer, &isContainer, sizeof(isContainer), &returned) || !isContainer) return false;
    GetTokenInformation(token.get(), TokenCapabilities, nullptr, 0, &returned);
    if (!returned || returned > 65536) return false;
    std::vector<uint8_t> capabilities(returned);
    if (!GetTokenInformation(token.get(), TokenCapabilities, capabilities.data(), returned, &returned)
        || reinterpret_cast<TOKEN_GROUPS*>(capabilities.data())->GroupCount != 0) return false;
    GetTokenInformation(token.get(), TokenIntegrityLevel, nullptr, 0, &returned);
    if (!returned || returned > 65536) return false;
    std::vector<uint8_t> integrity(returned);
    if (!GetTokenInformation(token.get(), TokenIntegrityLevel, integrity.data(), returned, &returned)) return false;
    PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(integrity.data())->Label.Sid;
    if (!IsValidSid(sid) || !*GetSidSubAuthorityCount(sid)) return false;
    DWORD level = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    return level <= SECURITY_MANDATORY_LOW_RID;
}

struct WorkerDocument {
    HANDLE file = nullptr;
    FPDF_DOCUMENT document = nullptr;
    FPDF_FORMHANDLE form = nullptr;
    FPDF_FORMFILLINFO formInfo{};
    FPDF_PAGE currentPage = nullptr;
    int currentIndex = -1;
    int pageCount = 0;
    bool copyAllowed = true;

    WorkerDocument() {
        formInfo.version = 1;
        formInfo.FFI_Invalidate = [](FPDF_FORMFILLINFO*, FPDF_PAGE, double, double, double, double) {};
        formInfo.FFI_SetCursor = [](FPDF_FORMFILLINFO*, int) {};
        formInfo.FFI_SetTimer = [](FPDF_FORMFILLINFO*, int, TimerCallback) -> int { return 0; };
        formInfo.FFI_KillTimer = [](FPDF_FORMFILLINFO*, int) {};
        formInfo.FFI_GetLocalTime = [](FPDF_FORMFILLINFO*) -> FPDF_SYSTEMTIME { return {}; };
        formInfo.FFI_GetPage = [](FPDF_FORMFILLINFO*, FPDF_DOCUMENT, int) -> FPDF_PAGE { return nullptr; };
        formInfo.FFI_GetRotation = [](FPDF_FORMFILLINFO*, FPDF_PAGE) -> int { return 0; };
        formInfo.FFI_ExecuteNamedAction = [](FPDF_FORMFILLINFO*, FPDF_BYTESTRING) {};
        formInfo.m_pJsPlatform = nullptr;
    }
    void ClosePage() {
        if (currentPage) {
            if (form) FORM_OnBeforeClosePage(currentPage, form);
            FPDF_ClosePage(currentPage);
            currentPage = nullptr;
            currentIndex = -1;
        }
    }
    void Close() {
        ClosePage();
        if (form) { FPDFDOC_ExitFormFillEnvironment(form); form = nullptr; }
        if (document) { FPDF_CloseDocument(document); document = nullptr; }
        pageCount = 0;
    }
    ~WorkerDocument() { Close(); }
    FPDF_PAGE Page(int index) {
        if (index < 0 || index >= pageCount) return nullptr;
        if (currentPage && currentIndex == index) return currentPage;
        ClosePage();
        currentPage = FPDF_LoadPage(document, index);
        currentIndex = currentPage ? index : -1;
        if (currentPage && form) FORM_OnAfterLoadPage(currentPage, form);
        return currentPage;
    }
};

int ReadPdf(void* context, unsigned long position, unsigned char* buffer, unsigned long size) {
    HANDLE file = static_cast<WorkerDocument*>(context)->file;
    LARGE_INTEGER offset{};
    offset.QuadPart = position;
    DWORD read = 0;
    return SetFilePointerEx(file, offset, nullptr, FILE_BEGIN) && ReadFile(file, buffer, size, &read, nullptr) && read == size;
}

bool WorkerOpen(WorkerDocument& state, HANDLE output, const std::vector<uint8_t>& payload) {
    state.Close();
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(state.file, &length) || length.QuadPart <= 0 || length.QuadPart > UINT32_MAX)
        return SendError(output, Command::Open, PdfError::Unsupported, L"This file is empty or exceeds the supported 4 GB PDF size.");
    if (payload.size() > 4096 || std::find(payload.begin(), payload.end(), uint8_t{0}) != payload.end())
        return SendError(output, Command::Open, PdfError::Password, L"The PDF password is not valid.");
    std::string password(payload.begin(), payload.end());
    FPDF_FILEACCESS access{};
    access.m_FileLen = static_cast<unsigned long>(length.QuadPart);
    access.m_GetBlock = ReadPdf;
    access.m_Param = &state;
    state.document = FPDF_LoadCustomDocument(&access, password.empty() ? nullptr : password.c_str());
    if (!password.empty()) SecureZeroMemory(password.data(), password.size());
    if (!state.document) {
        auto code = FPDF_GetLastError();
        if (code == FPDF_ERR_PASSWORD) return SendError(output, Command::Open, PdfError::Password, L"This PDF needs a password, or the password is incorrect.");
        if (code == FPDF_ERR_SECURITY) return SendError(output, Command::Open, PdfError::Unsupported, L"This PDF uses unsupported encryption.");
        if (code == FPDF_ERR_FILE) return SendError(output, Command::Open, PdfError::File, L"The PDF could not be read.");
        return SendError(output, Command::Open, PdfError::Format, L"This file is not a readable PDF, or it is damaged.");
    }
    const int formType = FPDF_GetFormType(state.document);
    if (formType == FORMTYPE_XFA_FULL) {
        state.Close();
        return SendError(output, Command::Open, PdfError::Unsupported, L"This PDF requires dynamic XFA forms, which this reader does not support.");
    }
    state.pageCount = FPDF_GetPageCount(state.document);
    if (state.pageCount <= 0 || state.pageCount > static_cast<int>(kMaxPages)) {
        state.Close();
        return SendError(output, Command::Open, PdfError::Unsupported, L"This PDF has no readable pages or exceeds the supported page count.");
    }
    state.copyAllowed = (FPDF_GetDocPermissions(state.document) & 0x10) != 0;
    state.form = FPDFDOC_InitFormFillEnvironment(state.document, &state.formInfo);
    std::vector<uint8_t> result;
    result.reserve(sizeof(OpenWire) + static_cast<size_t>(state.pageCount) * sizeof(PageInfo));
    OpenWire info{static_cast<uint32_t>(state.pageCount), (state.copyAllowed ? 1u : 0u) | (formType == FORMTYPE_XFA_FOREGROUND ? 2u : 0u) | 4u};
    Append(result, info);
    for (int page = 0; page < state.pageCount; ++page) {
        FS_SIZEF size{};
        if (!FPDF_GetPageSizeByIndexF(state.document, page, &size) || !std::isfinite(size.width) || !std::isfinite(size.height)
            || size.width <= 0 || size.height <= 0 || size.width > 100000 || size.height > 100000) {
            state.Close();
            return SendError(output, Command::Open, PdfError::Format, L"A page has invalid dimensions or could not be loaded.");
        }
        Append(result, PageInfo{size.width, size.height});
    }
    return Send(output, Command::Open, PdfError::None, result.data(), result.size());
}

bool WorkerRender(WorkerDocument& state, HANDLE output, const std::vector<uint8_t>& payload) {
    if (payload.size() != sizeof(RenderWire)) return false;
    RenderWire request{};
    std::memcpy(&request, payload.data(), sizeof(request));
    if (request.width < 1 || request.height < 1 || request.width > 16384 || request.height > 16384
        || static_cast<uint64_t>(request.width) * request.height > kMaxPixels)
        return SendError(output, Command::Render, PdfError::Restricted, L"The requested page image is too large. Reduce the zoom level.");
    FPDF_PAGE page = state.Page(request.page);
    if (!page) return SendError(output, Command::Render, PdfError::Format, L"This PDF page could not be loaded.");
    const size_t byteCount = static_cast<size_t>(request.width) * request.height * 4;
    std::vector<uint8_t> result(sizeof(ImageWire) + byteCount, 255);
    ImageWire dimensions{request.width, request.height};
    std::memcpy(result.data(), &dimensions, sizeof(dimensions));
    FPDF_BITMAP bitmap = FPDFBitmap_CreateEx(request.width, request.height, FPDFBitmap_BGRA,
                                           result.data() + sizeof(ImageWire), request.width * 4);
    if (!bitmap) return SendError(output, Command::Render, PdfError::Worker, L"There is not enough memory to display this page.");
    FPDFBitmap_FillRect(bitmap, 0, 0, request.width, request.height, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(bitmap, page, 0, 0, request.width, request.height, 0, FPDF_ANNOT | FPDF_LCD_TEXT);
    if (state.form) FPDF_FFLDraw(state.form, bitmap, page, 0, 0, request.width, request.height, 0, FPDF_ANNOT | FPDF_LCD_TEXT);
    FPDFBitmap_Destroy(bitmap);
    return Send(output, Command::Render, PdfError::None, result.data(), result.size());
}

bool WorkerText(WorkerDocument& state, HANDLE output, const std::vector<uint8_t>& payload) {
    if (payload.size() != sizeof(int32_t)) return false;
    int32_t index = 0;
    std::memcpy(&index, payload.data(), sizeof(index));
    FPDF_PAGE page = state.Page(index);
    if (!page) return SendError(output, Command::Text, PdfError::Format, L"This PDF page could not be loaded.");
    FPDF_TEXTPAGE text = FPDFText_LoadPage(page);
    if (!text) return SendError(output, Command::Text, PdfError::Format, L"The text on this page could not be read.");
    const int count = FPDFText_CountChars(text);
    if (count < 0 || count > static_cast<int>(kMaxCharacters)) {
        FPDFText_ClosePage(text);
        return SendError(output, Command::Text, PdfError::Restricted, L"This page contains too much text to select safely.");
    }
    std::vector<Character> characters(static_cast<size_t>(count));
    constexpr int extent = 1000000;
    for (int i = 0; i < count; ++i) {
        Character character{};
        character.unicode = FPDFText_GetUnicode(text, i);
        if (character.unicode > 0x10FFFF || (character.unicode >= 0xD800 && character.unicode <= 0xDFFF)) character.unicode = 0xFFFD;
        double left = 0, right = 0, bottom = 0, top = 0;
        if (FPDFText_GetCharBox(text, i, &left, &right, &bottom, &top)
            && std::isfinite(left) && std::isfinite(right) && std::isfinite(bottom) && std::isfinite(top)) {
            int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            if (FPDF_PageToDevice(page, 0, 0, extent, extent, 0, left, bottom, &x1, &y1)
                && FPDF_PageToDevice(page, 0, 0, extent, extent, 0, right, top, &x2, &y2)) {
                character.left = static_cast<float>(std::min(x1, x2)) / extent;
                character.top = static_cast<float>(std::min(y1, y2)) / extent;
                character.right = static_cast<float>(std::max(x1, x2)) / extent;
                character.bottom = static_cast<float>(std::max(y1, y2)) / extent;
            }
        }
        characters[static_cast<size_t>(i)] = character;
    }
    FPDFText_ClosePage(text);
    return Send(output, Command::Text, PdfError::None, characters.data(), characters.size() * sizeof(Character));
}
} // namespace

struct PdfBackend::Impl {
    std::mutex handleMutex;
    Handle process, job, sendPipe, receivePipe;
    std::atomic<bool> cancelled{false};
    std::wstring failure;

    void Stop() {
        std::lock_guard lock(handleMutex);
        cancelled.store(true, std::memory_order_release);
        if (job) TerminateJobObject(job.get(), ERROR_CANCELLED);
        else if (process) TerminateProcess(process.get(), ERROR_CANCELLED);
    }
    void Clear() {
        Stop();
        if (process) WaitForSingleObject(process.get(), 2000);
        std::lock_guard lock(handleMutex);
        receivePipe.reset(); sendPipe.reset(); process.reset(); job.reset();
    }
    bool Read(void* data, size_t bytes, ULONGLONG deadline) {
        auto* position = static_cast<uint8_t*>(data);
        while (bytes) {
            if (cancelled.load(std::memory_order_acquire)) { failure = L"Opening was cancelled."; return false; }
            if (GetTickCount64() >= deadline) { failure = L"This PDF took too long to process. Try a different document."; Stop(); return false; }
            DWORD available = 0;
            if (!PeekNamedPipe(receivePipe.get(), nullptr, 0, nullptr, &available, nullptr)) {
                failure = L"The PDF renderer stopped while processing this document."; return false;
            }
            if (available) {
                DWORD read = 0;
                DWORD amount = static_cast<DWORD>(std::min<size_t>({bytes, available, 65536}));
                if (!ReadFile(receivePipe.get(), position, amount, &read, nullptr) || !read) {
                    failure = L"The PDF renderer stopped while processing this document."; return false;
                }
                bytes -= read; position += read;
            } else {
                if (WaitForSingleObject(process.get(), 1) != WAIT_TIMEOUT) {
                    failure = L"The PDF renderer stopped while processing this document."; return false;
                }
            }
        }
        return true;
    }
    bool Exchange(Command command, const void* payload, size_t bytes, PdfError& error, std::wstring& message, std::vector<uint8_t>& result) {
        if (!process || cancelled.load()) { error = PdfError::Cancelled; message = L"The document is closed."; return false; }
        Header request{kMagic, static_cast<uint32_t>(command), static_cast<uint32_t>(bytes), 0};
        // Requests are at most 4 KB and there is only one outstanding request.
        // The anonymous pipe buffer is 64 KB, so an unresponsive worker cannot
        // make the broker block indefinitely while sending a request.
        if (bytes > 4096 || !WriteAll(sendPipe.get(), &request, sizeof(request)) || (bytes && !WriteAll(sendPipe.get(), payload, bytes))) {
            error = PdfError::Worker; message = L"The PDF renderer is unavailable."; return false;
        }
        Header response{};
        auto deadline = GetTickCount64() + kTimeoutMs;
        if (!Read(&response, sizeof(response), deadline)) {
            error = failure == L"Opening was cancelled." ? PdfError::Cancelled : PdfError::Worker;
            message = failure; return false;
        }
        const uint32_t limit = command == Command::Open ? 8 + kMaxPages * sizeof(PageInfo)
            : command == Command::Text ? kMaxCharacters * sizeof(Character) : kMaxMessage;
        if (response.magic != kMagic || response.command != static_cast<uint32_t>(command)
            || response.size > limit || response.status > static_cast<uint32_t>(PdfError::Cancelled)) {
            error = PdfError::Worker; message = L"The PDF renderer returned invalid data."; Stop(); return false;
        }
        result.resize(response.size);
        if (response.size && !Read(result.data(), result.size(), deadline)) {
            error = failure == L"Opening was cancelled." ? PdfError::Cancelled : PdfError::Worker; message = failure; return false;
        }
        error = static_cast<PdfError>(response.status);
        if (error != PdfError::None) {
            if ((result.size() % sizeof(wchar_t)) != 0 || result.size() > 4096) { message = L"The PDF could not be processed."; return false; }
            message.assign(reinterpret_cast<const wchar_t*>(result.data()), result.size() / sizeof(wchar_t));
            return false;
        }
        return true;
    }

    bool Start(const std::wstring& path, PdfError& error, std::wstring& message) {
        Clear();
        cancelled.store(false, std::memory_order_release);
        const std::wstring exe = ExePath();
        const size_t slash = exe.find_last_of(L"\\/");
        if (slash == std::wstring::npos) { error = PdfError::Worker; message = L"The reader's executable path is unavailable."; return false; }
        const std::wstring folder = exe.substr(0, slash);
        PSID sid = nullptr;
        HRESULT hr = CreateAppContainerProfile(kProfile, L"Diet PDF", L"Read-only PDF rendering worker", nullptr, 0, &sid);
        if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) hr = DeriveAppContainerSidFromAppContainerName(kProfile, &sid);
        if (FAILED(hr) || !sid) {
            error = PdfError::Restricted; message = L"Windows could not create the protected PDF renderer. " + WindowsError(HRESULT_CODE(hr)); return false;
        }
        struct SidCleanup { PSID sid; ~SidCleanup() { FreeSid(sid); } } sidCleanup{sid};
        DWORD aclError = 0;
        if (!GrantReadExecute(folder, sid, true, aclError) || !GrantReadExecute(exe, sid, false, aclError)
            || !GrantReadExecute(folder + L"\\pdfium.dll", sid, false, aclError)) {
            error = PdfError::Restricted; message = L"The protected renderer cannot access its installed files. " + WindowsError(aclError); return false;
        }
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
        Handle pdf(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               &attributes, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr));
        if (!pdf) { error = PdfError::File; message = L"This PDF could not be opened. " + WindowsError(GetLastError()); return false; }
        if (GetFileType(pdf.get()) != FILE_TYPE_DISK) { error = PdfError::File; message = L"Only local PDF files can be opened."; return false; }
        HANDLE childReadRaw = nullptr, parentWriteRaw = nullptr, parentReadRaw = nullptr, childWriteRaw = nullptr;
        if (!CreatePipe(&childReadRaw, &parentWriteRaw, &attributes, 65536)) {
            error = PdfError::Worker; message = L"The renderer communication channel could not be created."; return false;
        }
        Handle childRead(childReadRaw), parentWrite(parentWriteRaw);
        if (!CreatePipe(&parentReadRaw, &childWriteRaw, &attributes, 1024 * 1024)) {
            error = PdfError::Worker; message = L"The renderer communication channel could not be created."; return false;
        }
        Handle parentRead(parentReadRaw), childWrite(childWriteRaw);
        SetHandleInformation(parentRead.get(), HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(parentWrite.get(), HANDLE_FLAG_INHERIT, 0);
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
        std::vector<uint8_t> listStorage(bytes);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(listStorage.data());
        if (!InitializeProcThreadAttributeList(list, 2, 0, &bytes)) {
            error = PdfError::Restricted; message = L"Windows could not prepare the protected renderer."; return false;
        }
        struct ListCleanup { LPPROC_THREAD_ATTRIBUTE_LIST list; ~ListCleanup() { DeleteProcThreadAttributeList(list); } } listCleanup{list};
        SECURITY_CAPABILITIES capabilities{};
        capabilities.AppContainerSid = sid;
        std::array<HANDLE, 3> inherited{pdf.get(), childRead.get(), childWrite.get()};
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &capabilities, sizeof(capabilities), nullptr, nullptr)
            || !UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), sizeof(inherited), nullptr, nullptr)) {
            error = PdfError::Restricted; message = L"Windows could not apply the renderer restrictions. " + WindowsError(GetLastError()); return false;
        }
        Handle newJob(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
        limits.BasicLimitInformation.ActiveProcessLimit = 1;
        limits.ProcessMemoryLimit = 768ull * 1024 * 1024;
        if (!newJob || !SetInformationJobObject(newJob.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
            error = PdfError::Restricted; message = L"Windows could not apply the renderer resource limits."; return false;
        }
        std::wstring command = L"\"" + exe + L"\" --pdf-worker " + std::to_wstring(reinterpret_cast<uintptr_t>(pdf.get()))
            + L" " + std::to_wstring(reinterpret_cast<uintptr_t>(childRead.get())) + L" " + std::to_wstring(reinterpret_cast<uintptr_t>(childWrite.get()));
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
        startup.StartupInfo.wShowWindow = SW_HIDE;
        startup.lpAttributeList = list;
        PROCESS_INFORMATION information{};
        if (cancelled.load()) { error = PdfError::Cancelled; message = L"Opening was cancelled."; return false; }
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW,
                            nullptr, folder.c_str(), &startup.StartupInfo, &information)) {
            error = PdfError::Restricted; message = L"Windows could not start the protected PDF renderer. " + WindowsError(GetLastError()); return false;
        }
        Handle newProcess(information.hProcess), thread(information.hThread);
        if (!AssignProcessToJobObject(newJob.get(), newProcess.get())) {
            TerminateProcess(newProcess.get(), ERROR_ACCESS_DENIED);
            error = PdfError::Restricted; message = L"Windows could not isolate the PDF renderer's lifetime."; return false;
        }
        {
            std::lock_guard lock(handleMutex);
            process = std::move(newProcess); job = std::move(newJob);
            sendPipe = std::move(parentWrite); receivePipe = std::move(parentRead);
            if (cancelled.load()) { TerminateJobObject(job.get(), ERROR_CANCELLED); error = PdfError::Cancelled; message = L"Opening was cancelled."; return false; }
            ResumeThread(thread.get());
        }
        return true;
    }
};

PdfBackend::PdfBackend() : impl_(std::make_unique<Impl>()) {}
PdfBackend::~PdfBackend() { impl_->Clear(); }
void PdfBackend::Close() { impl_->Clear(); }
void PdfBackend::Cancel() { impl_->Stop(); }

OpenResult PdfBackend::OpenFile(const std::wstring& path, const std::wstring& password) {
    OpenResult result;
    if (password.size() > 1024) { result.error = PdfError::Password; result.message = L"The password is too long."; return result; }
    if (!impl_->Start(path, result.error, result.message)) return result;
    std::string encoded = Utf8(password);
    std::vector<uint8_t> payload;
    bool ok = impl_->Exchange(Command::Open, encoded.data(), encoded.size(), result.error, result.message, payload);
    if (!encoded.empty()) SecureZeroMemory(encoded.data(), encoded.size());
    if (!ok) return result;
    OpenWire info{};
    if (payload.size() < sizeof(info)) { result.error = PdfError::Worker; result.message = L"The renderer returned an invalid document."; impl_->Stop(); return result; }
    std::memcpy(&info, payload.data(), sizeof(info));
    if (!info.pages || info.pages > kMaxPages || payload.size() != sizeof(info) + static_cast<size_t>(info.pages) * sizeof(PageInfo) || !(info.flags & 4)) {
        result.error = PdfError::Worker; result.message = L"The renderer returned an invalid document."; impl_->Stop(); return result;
    }
    result.pages.resize(info.pages);
    std::memcpy(result.pages.data(), payload.data() + sizeof(info), result.pages.size() * sizeof(PageInfo));
    for (const auto& page : result.pages) {
        if (!std::isfinite(page.width) || !std::isfinite(page.height) || page.width <= 0 || page.height <= 0 || page.width > 100000 || page.height > 100000) {
            result.pages.clear(); result.error = PdfError::Worker; result.message = L"The renderer returned invalid page dimensions."; impl_->Stop(); return result;
        }
    }
    result.copyAllowed = (info.flags & 1) != 0;
    result.xfaWarning = (info.flags & 2) != 0;
    result.sandboxed = true;
    return result;
}

RenderResult PdfBackend::Render(int page, int width, int height) {
    RenderResult result;
    if (page < 0 || width < 1 || height < 1 || width > 16384 || height > 16384 || static_cast<uint64_t>(width) * height > kMaxPixels) {
        result.error = PdfError::Restricted; result.message = L"The requested page image is too large. Reduce the zoom level."; return result;
    }
    RenderWire request{page, width, height};
    std::vector<uint8_t> payload;
    if (!impl_->Exchange(Command::Render, &request, sizeof(request), result.error, result.message, payload)) return result;
    ImageWire dimensions{};
    if (payload.size() < sizeof(dimensions)) { result.error = PdfError::Worker; result.message = L"The renderer returned an invalid page image."; impl_->Stop(); return result; }
    std::memcpy(&dimensions, payload.data(), sizeof(dimensions));
    if (dimensions.width != width || dimensions.height != height || payload.size() != sizeof(dimensions) + static_cast<size_t>(width) * height * 4) {
        result.error = PdfError::Worker; result.message = L"The renderer returned an invalid page image."; impl_->Stop(); return result;
    }
    result.width = width; result.height = height;
    result.bgra.assign(payload.begin() + sizeof(dimensions), payload.end());
    return result;
}

TextResult PdfBackend::Text(int page) {
    TextResult result;
    int32_t index = page;
    std::vector<uint8_t> payload;
    if (!impl_->Exchange(Command::Text, &index, sizeof(index), result.error, result.message, payload)) return result;
    if (payload.size() % sizeof(Character) || payload.size() / sizeof(Character) > kMaxCharacters) {
        result.error = PdfError::Worker; result.message = L"The renderer returned invalid text."; impl_->Stop(); return result;
    }
    result.characters.resize(payload.size() / sizeof(Character));
    if (!payload.empty()) std::memcpy(result.characters.data(), payload.data(), payload.size());
    for (auto& c : result.characters) {
        if (!std::isfinite(c.left) || !std::isfinite(c.right) || !std::isfinite(c.top) || !std::isfinite(c.bottom)
            || c.left > c.right || c.top > c.bottom || std::abs(c.left) > 100 || std::abs(c.right) > 100 || std::abs(c.top) > 100 || std::abs(c.bottom) > 100
            || c.unicode > 0x10FFFF || (c.unicode >= 0xD800 && c.unicode <= 0xDFFF)) {
            result.characters.clear(); result.error = PdfError::Worker; result.message = L"The renderer returned invalid text geometry."; impl_->Stop(); return result;
        }
    }
    return result;
}

int PdfWorkerMain(int argc, wchar_t** argv) {
    if (argc != 5 || std::wstring_view(argv[1]) != L"--pdf-worker" || !IsAppContainer()) return ERROR_ACCESS_DENIED;
    auto parseHandle = [](const wchar_t* value) -> HANDLE {
        wchar_t* end = nullptr;
        unsigned long long parsed = wcstoull(value, &end, 10);
        if (!parsed || !end || *end) return nullptr;
        return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(parsed));
    };
    Handle file(parseHandle(argv[2])), input(parseHandle(argv[3])), output(parseHandle(argv[4]));
    if (!file || !input || !output || GetFileType(file.get()) != FILE_TYPE_DISK
        || GetFileType(input.get()) != FILE_TYPE_PIPE || GetFileType(output.get()) != FILE_TYPE_PIPE) return ERROR_INVALID_HANDLE;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    FPDF_LIBRARY_CONFIG config{};
    config.version = 2;
    FPDF_InitLibraryWithConfig(&config);
    int result = 0;
    {
        WorkerDocument state;
        state.file = file.get();
        for (;;) {
            Header request{};
            if (!ReadAll(input.get(), &request, sizeof(request))) break;
            if (request.magic != kMagic || request.status != 0 || request.size > 4096) { result = ERROR_INVALID_DATA; break; }
            std::vector<uint8_t> payload(request.size);
            if (request.size && !ReadAll(input.get(), payload.data(), payload.size())) break;
            Command command = static_cast<Command>(request.command);
            if (command == Command::Quit) break;
            bool sent = false;
            try {
                if (command == Command::Open) sent = WorkerOpen(state, output.get(), payload);
                else if (!state.document) sent = SendError(output.get(), command, PdfError::File, L"No PDF is open.");
                else if (command == Command::Render) sent = WorkerRender(state, output.get(), payload);
                else if (command == Command::Text) sent = WorkerText(state, output.get(), payload);
            } catch (const std::bad_alloc&) {
                sent = SendError(output.get(), command, PdfError::Restricted, L"This PDF needs more memory than the reader allows.");
            } catch (...) {
                sent = SendError(output.get(), command, PdfError::Worker, L"This PDF could not be processed.");
            }
            if (command == Command::Open && !payload.empty()) SecureZeroMemory(payload.data(), payload.size());
            if (!sent) break;
        }
    }
    FPDF_DestroyLibrary();
    return result;
}
} // namespace tiny
