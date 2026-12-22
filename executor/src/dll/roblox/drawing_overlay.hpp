#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace DrawingOverlay
{
    enum class Kind
    {
        Line,
        Text,
        Image,
        Circle,
        Square,
        Quad,
        Triangle
    };

    struct Vector
    {
        float X = 0;
        float Y = 0;
        bool operator==(const Vector& o) const { return X == o.X && Y == o.Y; }
        bool operator!=(const Vector& o) const { return !(*this == o); }
    };

    struct Color
    {
        float R = 1;
        float G = 1;
        float B = 1;
        bool operator==(const Color& o) const { return R == o.R && G == o.G && B == o.B; }
        bool operator!=(const Color& o) const { return !(*this == o); }
    };

    struct Object
    {
        Kind Type = Kind::Line;
        uint64_t Id = 0;
        bool Exists = true;
        bool Visible = false;
        bool Filled = false;
        bool Center = false;
        bool Outline = false;
        int ZIndex = 0;
        int Font = 0;
        int NumSides = 64;
        float Transparency = 0;
        float Thickness = 1;
        float Radius = 0;
        float TextSize = 16;
        float Rounding = 0;
        Color Tint;
        Color OutlineColor{ 0, 0, 0 };
        Vector Position;
        Vector Size;
        std::array<Vector, 4> Points{};
        std::string Text;
        std::shared_ptr<const std::string> Data;
        bool operator==(const Object& o) const
        {
            return Type == o.Type && Id == o.Id && Exists == o.Exists && Visible == o.Visible &&
                   Filled == o.Filled && Center == o.Center && Outline == o.Outline && ZIndex == o.ZIndex &&
                   Font == o.Font && NumSides == o.NumSides && Transparency == o.Transparency &&
                   Thickness == o.Thickness && Radius == o.Radius && TextSize == o.TextSize &&
                   Rounding == o.Rounding && Tint == o.Tint && OutlineColor == o.OutlineColor &&
                   Position == o.Position && Size == o.Size && Points == o.Points && Text == o.Text &&
                   Data == o.Data;
        }
        bool operator!=(const Object& o) const { return !(*this == o); }
    };

    class Renderer
    {
      public:
        Renderer();
        ~Renderer();
        void Start();
        void Stop();
        std::shared_ptr<Object> Create(Kind type);
        void Update(const std::shared_ptr<Object>& target, Object value);
        void Remove(const std::shared_ptr<Object>& target);
        void Clear();
        std::mutex& Mutex();
        Vector Measure(const Object& value);
        void SetCaptureExcluded(bool excluded);
        bool IsCaptureExcluded() const;

      private:
        class Implementation;
        std::unique_ptr<Implementation> m_impl;
    };
}
