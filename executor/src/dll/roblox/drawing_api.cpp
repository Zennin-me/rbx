#include "../vm/api.hpp"
#include "drawing_overlay.hpp"
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace {

std::mutex g_drawMutex;
std::unique_ptr<DrawingOverlay::Renderer> g_drawRenderer;
std::unordered_map<uint64_t, std::shared_ptr<DrawingOverlay::Object>> g_drawObjects;

DrawingOverlay::Renderer* EnsureDrawRenderer() {
    if (!g_drawRenderer) {
        g_drawRenderer = std::make_unique<DrawingOverlay::Renderer>();
        g_drawRenderer->Start();
    }
    return g_drawRenderer.get();
}

bool DrawNumberArg(int idx, double& out) {
    TValue* a = Arg(idx);
    if (!a || a->tt != TT_NUMBER) return false;
    memcpy(&out, &a->val, 8);
    return true;
}

std::shared_ptr<DrawingOverlay::Object> FindDrawObject(uint64_t id) {
    auto it = g_drawObjects.find(id);
    if (it == g_drawObjects.end()) return nullptr;
    return it->second;
}

bool UpdateDrawObject(uint64_t id, void (*fn)(DrawingOverlay::Object&, int, double, double, const std::string&),
                      int field, double a = 0, double b = 0, const std::string& s = std::string()) {
    std::lock_guard<std::mutex> lock(g_drawMutex);
    auto ptr = FindDrawObject(id);
    if (!ptr || !g_drawRenderer) return false;
    DrawingOverlay::Object value;
    {
        std::lock_guard<std::mutex> objLock(g_drawRenderer->Mutex());
        if (!ptr->Exists) return false;
        value = *ptr;
    }
    fn(value, field, a, b, s);
    g_drawRenderer->Update(ptr, std::move(value));
    return true;
}

void SetNumberField(DrawingOverlay::Object& o, int field, double a, double, const std::string&) {
    switch (field) {
    case 1: o.ZIndex = (int)a; break;
    case 2: o.Transparency = (float)a; break;
    case 3: o.Thickness = (float)a; break;
    case 4: o.Radius = (float)a; break;
    case 5: o.TextSize = (float)a; break;
    case 6: o.Rounding = (float)a; break;
    case 7: o.Font = (int)a; break;
    case 8: {
        int n = (int)a;
        if (n < 3) n = 3;
        if (n > 4096) n = 4096;
        o.NumSides = n;
        break;
    }
    default: break;
    }
}

void SetBoolField(DrawingOverlay::Object& o, int field, double a, double, const std::string&) {
    bool v = a != 0;
    switch (field) {
    case 1: o.Visible = v; break;
    case 2: o.Filled = v; break;
    case 3: o.Center = v; break;
    case 4: o.Outline = v; break;
    default: break;
    }
}

void SetColorField(DrawingOverlay::Object& o, int field, double r, double g, double b, double) {
    DrawingOverlay::Color c{ (float)r, (float)g, (float)b };
    if (field == 1) o.Tint = c;
    else if (field == 2) o.OutlineColor = c;
}

void SetVecField(DrawingOverlay::Object& o, int field, double x, double y, const std::string&) {
    DrawingOverlay::Vector v{ (float)x, (float)y };
    switch (field) {
    case 1: o.Position = v; break;
    case 2: o.Size = v; break;
    case 3: o.Points[0] = v; break;
    case 4: o.Points[1] = v; break;
    case 5: o.Points[0] = v; break;
    case 6: o.Points[1] = v; break;
    case 7: o.Points[2] = v; break;
    case 8: o.Points[3] = v; break;
    default: break;
    }
}

void SetStringField(DrawingOverlay::Object& o, int field, double, double, const std::string& s) {
    if (field == 1) o.Text = s;
    else if (field == 2) o.Data = std::make_shared<const std::string>(s);
}

} // namespace

void ResetDrawingOverlay() {
    std::lock_guard<std::mutex> lock(g_drawMutex);
    g_drawObjects.clear();
    if (g_drawRenderer) g_drawRenderer->Clear();
}

int __fastcall fn_ns_draw_create(void*) {
    std::string kind = ArgStr(1);
    DrawingOverlay::Kind k;
    if (kind == "Line") k = DrawingOverlay::Kind::Line;
    else if (kind == "Text") k = DrawingOverlay::Kind::Text;
    else if (kind == "Image") k = DrawingOverlay::Kind::Image;
    else if (kind == "Circle") k = DrawingOverlay::Kind::Circle;
    else if (kind == "Square") k = DrawingOverlay::Kind::Square;
    else if (kind == "Quad") k = DrawingOverlay::Kind::Quad;
    else if (kind == "Triangle") k = DrawingOverlay::Kind::Triangle;
    else return RaiseLuaError("invalid Drawing type");
    std::lock_guard<std::mutex> lock(g_drawMutex);
    auto* renderer = EnsureDrawRenderer();
    auto obj = renderer->Create(k);
    if (!obj) LRET(tvNum(0));
    g_drawObjects[obj->Id] = obj;
    LRET(tvNum((double)obj->Id));
}

int __fastcall fn_ns_draw_destroy(void*) {
    double idD = 0;
    if (!DrawNumberArg(1, idD)) return 0;
    uint64_t id = (uint64_t)idD;
    std::lock_guard<std::mutex> lock(g_drawMutex);
    auto it = g_drawObjects.find(id);
    if (it != g_drawObjects.end()) {
        if (g_drawRenderer) g_drawRenderer->Remove(it->second);
        g_drawObjects.erase(it);
    }
    return 0;
}

int __fastcall fn_ns_draw_clear(void*) {
    ResetDrawingOverlay();
    return 0;
}

int __fastcall fn_ns_draw_set_number(void*) {
    double idD = 0, fieldD = 0, valD = 0;
    if (!DrawNumberArg(1, idD) || !DrawNumberArg(2, fieldD) || !DrawNumberArg(3, valD) || !std::isfinite(valD))
        LRET(tvBool(false));
    bool ok = UpdateDrawObject((uint64_t)idD, SetNumberField, (int)fieldD, valD);
    LRET(tvBool(ok));
}

int __fastcall fn_ns_draw_set_bool(void*) {
    double idD = 0, fieldD = 0;
    if (!DrawNumberArg(1, idD) || !DrawNumberArg(2, fieldD)) LRET(tvBool(false));
    TValue* v = Arg(3);
    bool b = v && v->tt == TT_BOOL && (uint32_t)v->val != 0;
    bool ok = UpdateDrawObject((uint64_t)idD, SetBoolField, (int)fieldD, b ? 1.0 : 0.0);
    LRET(tvBool(ok));
}

int __fastcall fn_ns_draw_set_color(void*) {
    double idD = 0, fieldD = 0, r = 0, g = 0, b = 0;
    if (!DrawNumberArg(1, idD) || !DrawNumberArg(2, fieldD) || !DrawNumberArg(3, r) ||
        !DrawNumberArg(4, g) || !DrawNumberArg(5, b))
        LRET(tvBool(false));
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(g_drawMutex);
        auto ptr = FindDrawObject((uint64_t)idD);
        if (ptr && g_drawRenderer) {
            DrawingOverlay::Object value;
            {
                std::lock_guard<std::mutex> objLock(g_drawRenderer->Mutex());
                if (ptr->Exists) value = *ptr;
            }
            SetColorField(value, (int)fieldD, r, g, b, 0);
            g_drawRenderer->Update(ptr, std::move(value));
            ok = true;
        }
    }
    LRET(tvBool(ok));
}

int __fastcall fn_ns_draw_set_vec(void*) {
    double idD = 0, fieldD = 0, x = 0, y = 0;
    if (!DrawNumberArg(1, idD) || !DrawNumberArg(2, fieldD) || !DrawNumberArg(3, x) || !DrawNumberArg(4, y))
        LRET(tvBool(false));
    bool ok = UpdateDrawObject((uint64_t)idD, SetVecField, (int)fieldD, x, y);
    LRET(tvBool(ok));
}

int __fastcall fn_ns_draw_set_string(void*) {
    double idD = 0, fieldD = 0;
    if (!DrawNumberArg(1, idD) || !DrawNumberArg(2, fieldD)) LRET(tvBool(false));
    std::string s = ArgStr(3);
    bool ok = UpdateDrawObject((uint64_t)idD, SetStringField, (int)fieldD, 0, 0, s);
    LRET(tvBool(ok));
}

int __fastcall fn_ns_draw_measure(void*) {
    double idD = 0;
    if (!DrawNumberArg(1, idD)) LRET(tvNil());
    std::lock_guard<std::mutex> lock(g_drawMutex);
    auto ptr = FindDrawObject((uint64_t)idD);
    if (!ptr || !g_drawRenderer) {
        PushTV(tvNum(0));
        PushTV(tvNum(0));
        return 2;
    }
    DrawingOverlay::Object snapshot;
    {
        std::lock_guard<std::mutex> objLock(g_drawRenderer->Mutex());
        if (!ptr->Exists) {
            PushTV(tvNum(0));
            PushTV(tvNum(0));
            return 2;
        }
        snapshot = *ptr;
    }
    auto size = g_drawRenderer->Measure(snapshot);
    PushTV(tvNum((double)size.X));
    PushTV(tvNum((double)size.Y));
    return 2;
}

int __fastcall fn_ns_draw_set_capture_excluded(void*) {
    std::lock_guard<std::mutex> lock(g_drawMutex);
    auto* renderer = EnsureDrawRenderer();
    TValue* v = Arg(1);
    bool excluded = !v || v->tt != TT_BOOL || (uint32_t)v->val != 0;
    renderer->SetCaptureExcluded(excluded);
    LRET(tvNil());
}

int __fastcall fn_ns_draw_is_capture_excluded(void*) {
    std::lock_guard<std::mutex> lock(g_drawMutex);
    auto* renderer = EnsureDrawRenderer();
    LRET(tvBool(renderer->IsCaptureExcluded()));
}
