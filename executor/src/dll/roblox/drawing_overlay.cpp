#include "drawing_overlay.hpp"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <d2d1.h>
#include <dwrite.h>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <wincodec.h>
#include <wrl/client.h>
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")

namespace DrawingOverlay
{
    using Microsoft::WRL::ComPtr;

    namespace
    {
        std::wstring Wide(const std::string& value)
        {
            int length = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
            std::wstring result(static_cast<size_t>(length), L'\0');
            if (length > 0)
                MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), length);
            return result;
        }

        D2D1_POINT_2F Point(Vector value)
        {
            return D2D1::Point2F(value.X, value.Y);
        }

        template <typename T>
        void EraseIf(std::vector<T>& vec, bool (*pred)(const T&))
        {
            vec.erase(std::remove_if(vec.begin(), vec.end(), pred), vec.end());
        }
    }

    class Renderer::Implementation
    {
      public:
        std::mutex ObjectsMutex;
        std::mutex TextMutex;
        std::vector<std::shared_ptr<Object>> Objects;
        std::atomic<bool> Running{ false };
        std::atomic<bool> ExcludeCapture{ true };
        std::atomic<bool> CaptureExcluded{ false };
        std::thread Thread;
        uint64_t NextId = 0;
        uint64_t Revision = 0;
        uint64_t Lifetime = 0;

        struct TextEntry
        {
            std::string Text;
            int Font = -1;
            float Size = 0;
            ComPtr<IDWriteTextLayout> Layout;
            Vector Bounds;
        };
        std::unordered_map<uint64_t, TextEntry> Texts;
        ComPtr<IDWriteFactory> TextFactory;

        Implementation()
        {
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                reinterpret_cast<IUnknown**>(TextFactory.GetAddressOf()));
        }

        ComPtr<IDWriteTextLayout> Layout(IDWriteFactory* factory, const Object& value)
        {
            const wchar_t* fonts[] = { L"Arial", L"Arial", L"Segoe UI", L"Consolas" };
            int fontIdx = value.Font;
            if (fontIdx < 0 || fontIdx > 3) fontIdx = 0;
            ComPtr<IDWriteTextFormat> format;
            ComPtr<IDWriteTextLayout> result;
            if (!factory ||
                FAILED(factory->CreateTextFormat(fonts[fontIdx], nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                                 DWRITE_FONT_STRETCH_NORMAL, (std::max)(1.0f, value.TextSize), L"en-us", &format)))
                return result;
            format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            std::wstring text = Wide(value.Text);
            factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.Get(), 1048576, 1048576, &result);
            return result;
        }

        TextEntry& TextLayout(const Object& value)
        {
            auto& entry = Texts[value.Id];
            if (entry.Font != value.Font || entry.Size != value.TextSize || entry.Text != value.Text)
            {
                entry.Text = value.Text;
                entry.Font = value.Font;
                entry.Size = value.TextSize;
                entry.Layout = Layout(TextFactory.Get(), value);
                DWRITE_TEXT_METRICS metrics{};
                if (entry.Layout) entry.Layout->GetMetrics(&metrics);
                entry.Bounds = { metrics.widthIncludingTrailingWhitespace, metrics.height };
            }
            return entry;
        }

        Vector Measure(const Object& value)
        {
            std::lock_guard<std::mutex> lock(TextMutex);
            return TextLayout(value).Bounds;
        }

        void Run()
        {
            using SetAwareness = HANDLE(WINAPI*)(HANDLE);
            const auto setDpi = reinterpret_cast<SetAwareness>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
            if (setDpi) setDpi(reinterpret_cast<HANDLE>(-4));
            HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            {
                ComPtr<ID2D1Factory> factory;
                ComPtr<IWICImagingFactory> images;
                D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf());
                CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&images));
                if (factory) RenderLoop(factory.Get(), images.Get());
            }
            if (SUCCEEDED(apartment)) CoUninitialize();
        }

        struct Image
        {
            std::shared_ptr<const std::string> Data;
            ComPtr<ID2D1Bitmap> Bitmap;
        };
        struct Shape
        {
            Kind Type = Kind::Line;
            int Sides = 0;
            float Radius = -1;
            std::array<Vector, 4> Points{};
            ComPtr<ID2D1PathGeometry> Geometry;
        };

        static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
        {
            if (message == WM_NCHITTEST) return HTTRANSPARENT;
            if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
            return DefWindowProcW(window, message, wParam, lParam);
        }

        static HWND GameWindow(HWND current)
        {
            if (IsWindow(current)) return current;
            HWND result = nullptr;
            EnumWindows([](HWND window, LPARAM context) -> BOOL {
                DWORD process = 0;
                GetWindowThreadProcessId(window, &process);
                wchar_t cls[64];
                if (process == GetCurrentProcessId() && GetClassNameW(window, cls, 64) && wcscmp(cls, L"WINDOWSCLIENT") == 0)
                {
                    *reinterpret_cast<HWND*>(context) = window;
                    return FALSE;
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&result));
            return result;
        }

        static void Report(const char* operation, DWORD error)
        {
            char message[160];
            sprintf_s(message, "Drawing: %s failed (%lu)", operation, error);
            OutputDebugStringA(message);
        }

        static ComPtr<ID2D1PathGeometry> Polygon(ID2D1Factory* factory, const std::vector<D2D1_POINT_2F>& points)
        {
            ComPtr<ID2D1PathGeometry> geometry;
            ComPtr<ID2D1GeometrySink> sink;
            if (points.empty() || FAILED(factory->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink)))
                return {};
            sink->SetFillMode(D2D1_FILL_MODE_WINDING);
            sink->BeginFigure(points.front(), D2D1_FIGURE_BEGIN_FILLED);
            if (points.size() > 1) sink->AddLines(points.data() + 1, static_cast<UINT32>(points.size() - 1));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            if (FAILED(sink->Close())) return {};
            return geometry;
        }

        static ComPtr<ID2D1Bitmap> Decode(IWICImagingFactory* factory, ID2D1RenderTarget* target, const std::string& data)
        {
            ComPtr<ID2D1Bitmap> bitmap;
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapDecoder> decoder;
            ComPtr<IWICBitmapFrameDecode> frame;
            ComPtr<IWICFormatConverter> converter;
            if (!factory || data.empty() || data.size() > 32 * 1024 * 1024 || FAILED(factory->CreateStream(&stream)))
                return bitmap;
            if (FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(data.data())), static_cast<DWORD>(data.size()))) ||
                FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
                FAILED(decoder->GetFrame(0, &frame)))
                return bitmap;
            UINT width = 0, height = 0;
            if (FAILED(frame->GetSize(&width, &height)) || !width || !height || width > 8192 || height > 8192 ||
                static_cast<uint64_t>(width) * height > 16777216)
                return bitmap;
            if (SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
                SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
                target->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap);
            return bitmap;
        }

        void Draw(ID2D1Factory* factory, IWICImagingFactory* images, ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                  const Object& value, std::unordered_map<uint64_t, Image>& cache, std::unordered_map<uint64_t, Shape>& shapes)
        {
            const float alpha = 1 - value.Transparency;
            brush->SetColor(D2D1::ColorF(value.Tint.R, value.Tint.G, value.Tint.B, alpha));
            switch (value.Type)
            {
            case Kind::Line:
                if (value.Thickness > 0)
                    target->DrawLine(Point(value.Points[0]), Point(value.Points[1]), brush, value.Thickness);
                break;
            case Kind::Square:
            {
                auto rect = D2D1::RectF(value.Position.X, value.Position.Y, value.Position.X + value.Size.X, value.Position.Y + value.Size.Y);
                if (value.Filled) target->FillRectangle(rect, brush);
                else if (value.Thickness > 0) target->DrawRectangle(rect, brush, value.Thickness);
                break;
            }
            case Kind::Circle:
            case Kind::Triangle:
            case Kind::Quad:
            {
                auto& shape = shapes[value.Id];
                bool circle = value.Type == Kind::Circle;
                if (!shape.Geometry || shape.Type != value.Type ||
                    (circle ? (shape.Radius != value.Radius || shape.Sides != value.NumSides) : shape.Points != value.Points))
                {
                    std::vector<D2D1_POINT_2F> points;
                    if (circle)
                    {
                        int sides = value.NumSides;
                        if (sides < 3) sides = 3;
                        if (sides > 4096) sides = 4096;
                        points.reserve(static_cast<size_t>(sides));
                        for (int i = 0; i < sides; ++i)
                        {
                            float angle = i * 6.28318530718f / sides;
                            points.push_back(D2D1::Point2F(std::cos(angle) * value.Radius, std::sin(angle) * value.Radius));
                        }
                    }
                    else
                    {
                        points.reserve(4);
                        for (int i = 0; i < (value.Type == Kind::Quad ? 4 : 3); ++i)
                            points.push_back(Point(value.Points[i]));
                    }
                    shape.Type = value.Type;
                    shape.Radius = value.Radius;
                    shape.Sides = value.NumSides;
                    shape.Points = value.Points;
                    shape.Geometry = Polygon(factory, points);
                }
                if (shape.Geometry)
                {
                    if (circle) target->SetTransform(D2D1::Matrix3x2F::Translation(value.Position.X, value.Position.Y));
                    if (value.Filled) target->FillGeometry(shape.Geometry.Get(), brush);
                    else if (value.Thickness > 0) target->DrawGeometry(shape.Geometry.Get(), brush, value.Thickness);
                    if (circle) target->SetTransform(D2D1::Matrix3x2F::Identity());
                }
                break;
            }
            case Kind::Text:
            {
                ComPtr<IDWriteTextLayout> text;
                Vector bounds;
                {
                    std::lock_guard<std::mutex> lock(TextMutex);
                    const auto& entry = TextLayout(value);
                    text = entry.Layout;
                    bounds = entry.Bounds;
                }
                if (!text) break;
                auto origin = Point(value.Position);
                if (value.Center) origin.x -= bounds.X / 2;
                if (value.Outline)
                {
                    brush->SetColor(D2D1::ColorF(value.OutlineColor.R, value.OutlineColor.G, value.OutlineColor.B, alpha));
                    for (int y = -1; y <= 1; ++y)
                        for (int x = -1; x <= 1; ++x)
                            if (x || y) target->DrawTextLayout(D2D1::Point2F(origin.x + x, origin.y + y), text.Get(), brush);
                    brush->SetColor(D2D1::ColorF(value.Tint.R, value.Tint.G, value.Tint.B, alpha));
                }
                target->DrawTextLayout(origin, text.Get(), brush);
                break;
            }
            case Kind::Image:
            {
                if (!value.Data) break;
                auto& image = cache[value.Id];
                if (image.Data != value.Data)
                {
                    image.Data = value.Data;
                    image.Bitmap = Decode(images, target, *value.Data);
                }
                if (image.Bitmap)
                {
                    auto rect = D2D1::RectF(value.Position.X, value.Position.Y, value.Position.X + value.Size.X, value.Position.Y + value.Size.Y);
                    ComPtr<ID2D1RoundedRectangleGeometry> clip;
                    ComPtr<ID2D1Layer> layer;
                    if (value.Rounding > 0 &&
                        SUCCEEDED(factory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(rect, value.Rounding, value.Rounding), &clip)) &&
                        SUCCEEDED(target->CreateLayer(nullptr, &layer)))
                    {
                        D2D1_RECT_F infinite{ -1e9f, -1e9f, 1e9f, 1e9f };
                        target->PushLayer(D2D1::LayerParameters(infinite, clip.Get()), layer.Get());
                    }
                    target->DrawBitmap(image.Bitmap.Get(), rect, alpha);
                    if (layer) target->PopLayer();
                }
                break;
            }
            }
        }

        void RenderLoop(ID2D1Factory* factory, IWICImagingFactory* images)
        {
            wchar_t className[80];
            swprintf_s(className, L"BewstDrawing.%lu.%p", GetCurrentProcessId(), this);
            WNDCLASSW cls{};
            cls.lpfnWndProc = WindowProcedure;
            cls.hInstance = GetModuleHandleW(nullptr);
            cls.lpszClassName = className;
            if (!RegisterClassW(&cls)) return;
            HWND window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                          className, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, cls.hInstance, nullptr);
            bool appliedCapture = false;
            bool captureFailed = false;
            HWND game = nullptr;
            bool presentFailed = false;
            HDC surface = CreateCompatibleDC(nullptr);
            HBITMAP bitmap = nullptr;
            HGDIOBJ previous = nullptr;
            SIZE size{};
            ComPtr<ID2D1DCRenderTarget> target;
            ComPtr<ID2D1SolidColorBrush> brush;
            std::unordered_map<uint64_t, Image> cache;
            std::unordered_map<uint64_t, Shape> shapes;
            std::vector<Object> snapshot;
            std::vector<const Object*> ordered;
            uint64_t snapshotRevision = ~uint64_t(0);
            uint64_t snapshotLifetime = ~uint64_t(0);
            POINT lastPosition{};
            bool presentedFrame = false;
            while (Running && window && surface)
            {
                const bool requestedCapture = ExcludeCapture.load();
                if (requestedCapture != appliedCapture)
                {
                    if (SetWindowDisplayAffinity(window, requestedCapture ? 0x11 : WDA_NONE))
                    {
                        appliedCapture = requestedCapture;
                        CaptureExcluded = requestedCapture;
                        captureFailed = false;
                    }
                    else if (!captureFailed)
                    {
                        captureFailed = true;
                        OutputDebugStringA("Drawing capture exclusion is unavailable");
                    }
                }
                auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(16);
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                HWND candidate = GameWindow(game);
                if (candidate != game)
                {
                    SetLastError(ERROR_SUCCESS);
                    SetWindowLongPtrW(window, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(candidate));
                    DWORD error = GetLastError();
                    if (error) Report("assigning window owner", error);
                    else game = candidate;
                }
                RECT client{};
                if (!game || !IsWindowVisible(game) || IsIconic(game) ||
                    GetAncestor(GetForegroundWindow(), GA_ROOTOWNER) != game ||
                    !GetClientRect(game, &client) || client.right <= 0 || client.bottom <= 0)
                {
                    if (IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
                    std::this_thread::sleep_until(deadline);
                    continue;
                }
                bool changed = false;
                std::unordered_set<uint64_t> alive;
                bool prune = false;
                {
                    std::lock_guard<std::mutex> lock(ObjectsMutex);
                    changed = snapshotRevision != Revision;
                    prune = snapshotLifetime != Lifetime;
                    if (prune)
                    {
                        Objects.erase(std::remove_if(Objects.begin(), Objects.end(),
                                                     [](const std::shared_ptr<Object>& v) { return !v->Exists; }),
                                      Objects.end());
                        alive.reserve(Objects.size());
                        for (const auto& v : Objects) alive.insert(v->Id);
                        snapshotLifetime = Lifetime;
                    }
                    if (changed)
                    {
                        size_t count = 0;
                        for (const auto& v : Objects)
                        {
                            if (!v->Visible || v->Transparency >= 1) continue;
                            if (count == snapshot.size()) snapshot.push_back(*v);
                            else snapshot[count] = *v;
                            ++count;
                        }
                        snapshot.resize(count);
                        snapshotRevision = Revision;
                    }
                }
                if (prune)
                {
                    for (auto it = cache.begin(); it != cache.end();)
                        if (!alive.count(it->first)) it = cache.erase(it); else ++it;
                    for (auto it = shapes.begin(); it != shapes.end();)
                        if (!alive.count(it->first)) it = shapes.erase(it); else ++it;
                    std::lock_guard<std::mutex> lock(TextMutex);
                    for (auto it = Texts.begin(); it != Texts.end();)
                        if (!alive.count(it->first)) it = Texts.erase(it); else ++it;
                }
                if (snapshot.empty())
                {
                    if (IsWindowVisible(window)) ShowWindow(window, SW_HIDE);
                    presentedFrame = false;
                    std::this_thread::sleep_until(deadline);
                    continue;
                }
                POINT position{}, source{};
                ClientToScreen(game, &position);
                bool redraw = changed || !presentedFrame || client.right != size.cx || client.bottom != size.cy || !target;
                if (!redraw && !presentFailed)
                {
                    if (position.x != lastPosition.x || position.y != lastPosition.y || !IsWindowVisible(window))
                    {
                        if (!SetWindowPos(window, HWND_TOPMOST, position.x, position.y, 0, 0,
                                          SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW))
                            presentFailed = true;
                        else lastPosition = position;
                    }
                    std::this_thread::sleep_until(deadline);
                    continue;
                }
                if (client.right != size.cx || client.bottom != size.cy || !target)
                {
                    cache.clear();
                    brush.Reset();
                    target.Reset();
                    if (previous) SelectObject(surface, previous);
                    if (bitmap) DeleteObject(bitmap);
                    size = { client.right, client.bottom };
                    BITMAPINFO info{};
                    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    info.bmiHeader.biWidth = size.cx;
                    info.bmiHeader.biHeight = -size.cy;
                    info.bmiHeader.biPlanes = 1;
                    info.bmiHeader.biBitCount = 32;
                    info.bmiHeader.biCompression = BI_RGB;
                    void* pixels = nullptr;
                    bitmap = CreateDIBSection(surface, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
                    if (!bitmap) break;
                    previous = SelectObject(surface, bitmap);
                    auto props = D2D1::RenderTargetProperties(
                        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                        96, 96, D2D1_RENDER_TARGET_USAGE_GDI_COMPATIBLE);
                    if (FAILED(factory->CreateDCRenderTarget(&props, &target)) ||
                        FAILED(target->BindDC(surface, &client)) ||
                        FAILED(target->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &brush)))
                        break;
                    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                }
                if (changed)
                {
                    ordered.clear();
                    ordered.reserve(snapshot.size());
                    for (const auto& v : snapshot) ordered.push_back(&v);
                    std::sort(ordered.begin(), ordered.end(), [](const Object* a, const Object* b) {
                        return a->ZIndex == b->ZIndex ? a->Id < b->Id : a->ZIndex < b->ZIndex;
                    });
                }
                target->BeginDraw();
                target->Clear(D2D1::ColorF(0, 0, 0, 0));
                for (const Object* v : ordered)
                    Draw(factory, images, target.Get(), brush.Get(), *v, cache, shapes);
                HRESULT result = target->EndDraw();
                if (FAILED(result))
                {
                    target.Reset();
                    continue;
                }
                BLENDFUNCTION blend{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                BOOL presented = UpdateLayeredWindow(window, nullptr, &position, &size, surface, &source, 0, &blend, ULW_ALPHA);
                DWORD error = presented ? ERROR_SUCCESS : GetLastError();
                if (presented && (!IsWindowVisible(window) || !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST)) &&
                    !SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW))
                {
                    presented = FALSE;
                    error = GetLastError();
                }
                if (!presented)
                {
                    if (!presentFailed) Report("presenting overlay", error);
                    ShowWindow(window, SW_HIDE);
                }
                presentFailed = !presented;
                presentedFrame = presented;
                lastPosition = position;
                std::this_thread::sleep_until(deadline);
            }
            cache.clear();
            brush.Reset();
            target.Reset();
            if (previous) SelectObject(surface, previous);
            if (bitmap) DeleteObject(bitmap);
            if (surface) DeleteDC(surface);
            if (window) DestroyWindow(window);
            UnregisterClassW(className, cls.hInstance);
            CaptureExcluded = false;
        }
    };

    Renderer::Renderer() : m_impl(std::make_unique<Implementation>()) {}
    Renderer::~Renderer() { Stop(); }

    void Renderer::Start()
    {
        if (!m_impl->Running.exchange(true))
            m_impl->Thread = std::thread([this] { m_impl->Run(); });
    }

    void Renderer::Stop()
    {
        m_impl->Running = false;
        if (m_impl->Thread.joinable()) m_impl->Thread.join();
        Clear();
    }

    std::shared_ptr<Object> Renderer::Create(Kind type)
    {
        std::lock_guard<std::mutex> lock(m_impl->ObjectsMutex);
        auto value = std::make_shared<Object>();
        value->Type = type;
        value->Id = ++m_impl->NextId;
        m_impl->Objects.push_back(value);
        ++m_impl->Lifetime;
        return value;
    }

    void Renderer::Update(const std::shared_ptr<Object>& target, Object value)
    {
        std::lock_guard<std::mutex> lock(m_impl->ObjectsMutex);
        if (!target->Exists || *target == value) return;
        if (target->Visible || value.Visible) ++m_impl->Revision;
        *target = std::move(value);
    }

    void Renderer::Remove(const std::shared_ptr<Object>& target)
    {
        {
            std::lock_guard<std::mutex> lock(m_impl->ObjectsMutex);
            if (!target->Exists) return;
            target->Exists = false;
            target->Visible = false;
            ++m_impl->Revision;
            ++m_impl->Lifetime;
        }
        std::lock_guard<std::mutex> lock(m_impl->TextMutex);
        m_impl->Texts.erase(target->Id);
    }

    void Renderer::Clear()
    {
        std::lock_guard<std::mutex> lock(m_impl->ObjectsMutex);
        for (const auto& value : m_impl->Objects) value->Exists = false;
        m_impl->Objects.clear();
        ++m_impl->Revision;
        ++m_impl->Lifetime;
        std::lock_guard<std::mutex> textLock(m_impl->TextMutex);
        m_impl->Texts.clear();
    }

    std::mutex& Renderer::Mutex() { return m_impl->ObjectsMutex; }
    Vector Renderer::Measure(const Object& value) { return m_impl->Measure(value); }
    void Renderer::SetCaptureExcluded(bool excluded) { m_impl->ExcludeCapture = excluded; }
    bool Renderer::IsCaptureExcluded() const { return m_impl->CaptureExcluded.load(); }
}
