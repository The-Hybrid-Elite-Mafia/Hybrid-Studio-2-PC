#include "PartsArt.h"
#include "HEMLookAndFeel.h"
#include "HEMPartsData.h"
#include <map>

namespace hem::parts
{
namespace
{
    constexpr float kPi = juce::MathConstants<float>::pi;

    juce::Image load (const void* data, int size)
    {
        return juce::ImageFileFormat::loadFrom (data, (size_t) size).convertedToFormat (juce::Image::ARGB);
    }

    struct Knob { juce::Image base, ring, pointer; };

    struct Sources
    {
        Knob cyan  { load (HEMParts::knobcyanbase_png,  HEMParts::knobcyanbase_pngSize),
                     load (HEMParts::knobcyanring_png,  HEMParts::knobcyanring_pngSize),
                     load (HEMParts::knobcyanpointer_png, HEMParts::knobcyanpointer_pngSize) };
        Knob amber { load (HEMParts::knobamberbase_png, HEMParts::knobamberbase_pngSize),
                     load (HEMParts::knobamberring_png, HEMParts::knobamberring_pngSize),
                     load (HEMParts::knobamberpointer_png, HEMParts::knobamberpointer_pngSize) };
        juce::Image squareOff { load (HEMParts::squareoff_png, HEMParts::squareoff_pngSize) },
                    squareOn  { load (HEMParts::squareon_png,  HEMParts::squareon_pngSize) },
                    powerOff  { load (HEMParts::poweroff_png,  HEMParts::poweroff_pngSize) },
                    powerOn   { load (HEMParts::poweron_png,   HEMParts::poweron_pngSize) };
    };

    /** Everything already resampled for a size. Message thread only (all painting is). */
    struct Cache : public juce::DeletedAtShutdown
    {
        ~Cache() override { instance = nullptr; }
        static Cache& get() { if (instance == nullptr) instance = new Cache(); return *instance; }

        template <typename Make>
        const juce::Image& image (const juce::String& key, Make&& make)
        {
            auto& e = items[key];
            e.used = ++clock;
            if (e.img.isNull())
            {
                e.img = make();
                bytes += (juce::int64) e.img.getWidth() * e.img.getHeight() * 4;
                while (bytes > 96 * 1024 * 1024 && items.size() > 1)      // resizing the window leaves old sizes behind
                {
                    auto oldest = items.end();
                    for (auto it = items.begin(); it != items.end(); ++it)
                        if (it->first != key && (oldest == items.end() || it->second.used < oldest->second.used)) oldest = it;
                    if (oldest == items.end()) break;
                    bytes -= (juce::int64) oldest->second.img.getWidth() * oldest->second.img.getHeight() * 4;
                    items.erase (oldest);
                }
            }
            return e.img;
        }

        Sources src;
        struct Entry { juce::Image img; juce::uint64 used = 0; };
        std::map<juce::String, Entry> items;
        juce::int64 bytes = 0;
        juce::uint64 clock = 0;
        static Cache* instance;
    };
    Cache* Cache::instance = nullptr;

    float zoomOf (juce::Graphics& g) { return juce::jlimit (0.25f, 8.0f, g.getInternalContext().getPhysicalPixelScaleFactor()); }

    bool isCyan (juce::Colour c) { return c.getHue() > 0.48f && c.getHue() < 0.62f && c.getSaturation() > 0.3f; }
    /** Black words need a light face, white words a deeper one (red). */
    bool wantsWhiteText (juce::Colour accent) { return accent.getPerceivedBrightness() < 0.62f && accent.getGreen() < 100; }

    /** Frame thickness: the art's own proportion on big buttons, slimmer on small ones so the words keep their room. */
    float frameOf (float w, float h)
    {
        const float s = juce::jmin (w, h);
        return s * juce::jmap (juce::jlimit (18.0f, 64.0f, s), 18.0f, 64.0f, 0.14f, 0.175f);
    }

    juce::Image buildButton (int w, int h, float frame, bool on, juce::Colour accent)
    {
        auto& src = Cache::get().src;
        const auto& art = on ? src.squareOn : src.squareOff;
        const int S = art.getWidth(), sb = S * 30 / 128;                     // where the face starts in the art
        const int b = juce::jlimit (2, juce::jmax (2, juce::jmin (w, h) / 2 - 1), juce::roundToInt (frame));
        juce::Image out (juce::Image::ARGB, w, h, true);
        {
            juce::Graphics g (out);
            const int sx[] = { 0, sb, S - sb, S }, dx[] = { 0, b, w - b, w }, dy[] = { 0, b, h - b, h };
            for (int j = 0; j < 3; ++j)
                for (int i = 0; i < 3; ++i)
                {
                    const int dw = dx[i + 1] - dx[i], dh = dy[j + 1] - dy[j];
                    if (dw > 0 && dh > 0)
                        g.drawImageAt (resized (art, { sx[i], sx[j], sx[i + 1] - sx[i], sx[j + 1] - sx[j] }, dw, dh), dx[i], dy[j]);
                }
        }
        if (! on) return out;

        const bool white = wantsWhiteText (accent), keep = isCyan (accent);
        const float hue = accent.getHue(), sat = accent.getSaturation();
        juce::Image::BitmapData px (out, juce::Image::BitmapData::readWrite);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const auto c = px.getPixelColour (x, y);
                float hh, s, v;
                c.getHSB (hh, s, v);
                if (! keep) s *= sat;
                const bool face = x >= b && x < w - b && y >= b && y < h - b;
                if (face)   // even enough to read words on: light under black words, deep under white ones
                {
                    v = white ? 0.42f + 0.30f * v : 0.80f + 0.20f * v;
                    s = white ? juce::jmax (s, 0.86f * sat + 0.1f) : juce::jmin (s, 0.94f);
                }
                px.setPixelColour (x, y, juce::Colour::fromHSV (keep ? hh : hue, s, v, c.getFloatAlpha()));
            }
        return out;
    }
}

//==============================================================================
juce::Image resized (const juce::Image& source, juce::Rectangle<int> part, int width, int height)
{
    width = juce::jmax (1, width); height = juce::jmax (1, height);
    const auto src = source.convertedToFormat (juce::Image::ARGB);
    struct Tap { int first; std::vector<float> w; };
    auto taps = [] (int from, int to)
    {
        const double ratio = (double) from / to, scale = juce::jmax (1.0, ratio), radius = 3.0 * scale;
        std::vector<Tap> t ((size_t) to);
        for (int i = 0; i < to; ++i)
        {
            const double c = (i + 0.5) * ratio - 0.5;
            const int a = (int) std::ceil (c - radius), b = (int) std::floor (c + radius);
            auto& tap = t[(size_t) i];
            tap.first = a;
            double sum = 0.0;
            for (int k = a; k <= b; ++k)
            {
                const double x = (k - c) / scale, p = juce::MathConstants<double>::pi * x;
                const double v = std::abs (x) < 1.0e-9 ? 1.0 : (std::abs (x) >= 3.0 ? 0.0 : 3.0 * std::sin (p) * std::sin (p / 3.0) / (p * p));
                tap.w.push_back ((float) v);
                sum += v;
            }
            for (auto& v : tap.w) v = (float) (v / sum);
        }
        return t;
    };
    const auto tx = taps (part.getWidth(), width), ty = taps (part.getHeight(), height);
    const juce::Image::BitmapData in (src, juce::Image::BitmapData::readOnly);
    std::vector<float> mid ((size_t) (width * part.getHeight() * 4));
    for (int y = 0; y < part.getHeight(); ++y)
    {
        const auto* line = in.getLinePointer (part.getY() + y);              // premultiplied bytes
        for (int x = 0; x < width; ++x)
        {
            float acc[4] {};
            const auto& t = tx[(size_t) x];
            for (size_t k = 0; k < t.w.size(); ++k)
            {
                const auto* p = line + (part.getX() + juce::jlimit (0, part.getWidth() - 1, t.first + (int) k)) * in.pixelStride;
                for (int c = 0; c < 4; ++c) acc[c] += t.w[k] * (float) p[c];
            }
            std::copy (acc, acc + 4, mid.begin() + (ptrdiff_t) ((y * width + x) * 4));
        }
    }
    juce::Image out (juce::Image::ARGB, width, height, false);
    juce::Image::BitmapData px (out, juce::Image::BitmapData::writeOnly);
    for (int y = 0; y < height; ++y)
    {
        auto* line = px.getLinePointer (y);
        const auto& t = ty[(size_t) y];
        for (int x = 0; x < width; ++x)
        {
            float acc[4] {};
            for (size_t k = 0; k < t.w.size(); ++k)
            {
                const auto* p = &mid[(size_t) ((juce::jlimit (0, part.getHeight() - 1, t.first + (int) k) * width + x) * 4)];
                for (int c = 0; c < 4; ++c) acc[c] += t.w[k] * p[c];
            }
            auto* pixel = reinterpret_cast<juce::PixelARGB*> (line + x * px.pixelStride);
            const juce::uint8 a = (juce::uint8) juce::jlimit (0, 255, juce::roundToInt (acc[juce::PixelARGB::indexA]));
            auto byte = [&] (int c) { return (juce::uint8) juce::jlimit (0, (int) a, juce::roundToInt (acc[c])); };
            pixel->setARGB (a, byte (juce::PixelARGB::indexR), byte (juce::PixelARGB::indexG), byte (juce::PixelARGB::indexB));
        }
    }
    return out;
}

//==============================================================================
void drawKnob (juce::Graphics& g, juce::Point<float> c, float diameter, float startAngle, float endAngle,
               float fromAngle, float angle, KnobLight light, bool hot)
{
    auto& cache = Cache::get();
    const float zoom = zoomOf (g);
    const int px = juce::jmax (8, juce::roundToInt (diameter * zoom));
    const auto area = juce::Rectangle<float> (diameter, diameter).withCentre (c);
    auto layer = [&] (bool cyan, const char* what, const juce::Image& art) -> const juce::Image&
    {
        return cache.image (juce::String (cyan ? "kc" : "ka") + what + juce::String (px),
                            [&] { return resized (art, art.getBounds(), px, px); });
    };
    const bool mainCyan = light != KnobLight::amber;
    const auto& main = mainCyan ? cache.src.cyan : cache.src.amber;
    g.setOpacity (1.0f);
    g.drawImage (layer (mainCyan, "b", main.base), area);

    // light ring: only the stretch between the start (or 0) and the value
    const float a0 = juce::jmin (fromAngle, angle), a1 = juce::jmax (fromAngle, angle), mid = 0.5f * (startAngle + endAngle);
    const float ringR = diameter * 0.406f;
    auto arc = [&] (float from, float to, bool cyan)
    {
        if (to - from < 0.004f) return;
        {
            juce::Graphics::ScopedSaveState save (g);
            juce::Path pie;
            pie.addPieSegment (area.expanded (2.0f), from, to, 0.0f);
            g.reduceClipRegion (pie);
            const auto& k = cyan ? cache.src.cyan : cache.src.amber;
            g.setOpacity (1.0f);
            g.drawImage (layer (cyan, "r", k.ring), area);
        }
        // on small knobs his thin segments need help to be seen from a normal distance
        const float help = juce::jlimit (0.0f, 1.0f, (72.0f - diameter) / 36.0f);
        if (help > 0.0f || hot)
        {
            juce::Path p;
            p.addCentredArc (c.x, c.y, ringR, ringR, 0.0f, from, to, true);
            const auto col = cyan ? juce::Colour (0xff25d8ff) : juce::Colour (0xffff9a26);
            g.setColour (col.withAlpha (juce::jmax (0.22f * help, hot ? 0.30f : 0.0f)));
            g.strokePath (p, juce::PathStrokeType (diameter * 0.13f));
            if (help > 0.0f)
            {
                g.setColour (col.withAlpha (0.85f * help));
                g.strokePath (p, juce::PathStrokeType (diameter * 0.055f));
            }
        }
    };
    if (light == KnobLight::twoTone)
    {
        arc (a0, juce::jmin (a1, mid), true);
        arc (juce::jmax (a0, mid), a1, false);
    }
    else arc (a0, a1, mainCyan);

    // pointer: his, turned to the value; a little wider on small knobs
    const bool pointerCyan = light == KnobLight::twoTone ? angle <= mid : mainCyan;
    const auto& pointer = layer (pointerCyan, "p", (pointerCyan ? cache.src.cyan : cache.src.amber).pointer);
    const float s = diameter / (float) px, wide = juce::jlimit (1.0f, 2.0f, 60.0f / diameter);
    g.setOpacity (1.0f);
    g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
    g.drawImageTransformed (pointer, juce::AffineTransform::translation (-0.5f * (float) px, -0.5f * (float) px)
                                         .scaled (s * wide, s).rotated (angle).translated (c.x, c.y));
}

//==============================================================================
juce::Rectangle<float> faceOf (juce::Rectangle<float> r) { return r.reduced (frameOf (r.getWidth(), r.getHeight())); }

juce::Colour textColour (bool on, juce::Colour accent)
{
    if (! on) return juce::Colour (0xffeaf2f8);
    return wantsWhiteText (accent) ? juce::Colours::white : juce::Colour (0xff020406);
}

void drawButton (juce::Graphics& g, juce::Rectangle<float> r, bool on, bool over, bool down, juce::Colour accent)
{
    const float zoom = zoomOf (g);
    const int w = juce::jmax (4, juce::roundToInt (r.getWidth() * zoom)), h = juce::jmax (4, juce::roundToInt (r.getHeight() * zoom));
    const float frame = frameOf (r.getWidth(), r.getHeight());
    const auto& img = Cache::get().image ("b" + juce::String (w) + "x" + juce::String (h) + (on ? accent.toString() : juce::String()),
                                          [&] { return buildButton (w, h, frame * zoom, on, accent); });
    g.setOpacity (1.0f);
    g.drawImage (img, r);
    const auto face = r.reduced (frame * 0.9f);
    if (down)      { g.setColour (juce::Colours::black.withAlpha (0.35f)); g.fillRoundedRectangle (face, 2.0f); }
    else if (over) { g.setColour (juce::Colours::white.withAlpha (on ? 0.14f : 0.10f)); g.fillRoundedRectangle (face, 2.0f); }
    if (! on)      { g.setColour (accent.withAlpha (over ? 0.95f : 0.45f)); g.drawRoundedRectangle (face, 2.0f, 1.0f); }   // unlit rim keeps its colour code
}

void drawStep (juce::Graphics& g, juce::Rectangle<float> r, bool on, bool plays, bool beatShade, juce::Colour accent)
{
    drawButton (g, r, on, false, false, ! on ? juce::Colour (0xff3a4a58) : plays ? accent : colours::dimText);
    if (beatShade && ! on)   // every other beat a shade lighter, to count by
    {
        g.setColour (juce::Colours::white.withAlpha (0.12f));
        g.fillRect (faceOf (r));
    }
    if (! plays)
    {
        g.setColour (juce::Colours::black.withAlpha (on ? 0.70f : 0.55f));
        g.fillRoundedRectangle (r, 2.0f);
    }
}

juce::Colour drawLaneName (juce::Graphics& g, juce::Rectangle<float> r, bool plays)
{
    drawButton (g, r, false, false, false, colours::cyan);
    if (plays) return textColour (false, colours::cyan);
    g.setColour (juce::Colours::black.withAlpha (0.55f));
    g.fillRoundedRectangle (r, 2.0f);
    return colours::dimText;
}

void drawPower (juce::Graphics& g, juce::Rectangle<float> area, bool on, bool over, bool down)
{
    const float d = juce::jmin (area.getWidth(), area.getHeight());
    const int px = juce::jmax (8, juce::roundToInt (d * zoomOf (g)));
    auto& cache = Cache::get();
    const auto& art = on ? cache.src.powerOn : cache.src.powerOff;
    const auto& img = cache.image ((on ? "p1" : "p0") + juce::String (px), [&] { return resized (art, art.getBounds(), px, px); });
    const auto r = juce::Rectangle<float> (d, d).withCentre (area.getCentre());
    g.setOpacity (1.0f);
    g.drawImage (img, r);
    if (over || down)
    {
        g.setColour ((down ? juce::Colours::black : juce::Colours::white).withAlpha (down ? 0.35f : 0.10f));
        g.fillEllipse (r.reduced (d * 0.13f));
    }
}

//==============================================================================
juce::ReferenceCountedObjectPtr<PaintedWords> PaintedWords::lift (const juce::Image& plate, juce::Rectangle<int> wanted,
                                                                  float scale, bool dropLamp)
{
    juce::ReferenceCountedObjectPtr<PaintedWords> out (new PaintedWords());
    const auto area = (wanted.toFloat() * scale).toNearestInt().getIntersection (plate.getBounds());
    if (area.isEmpty()) return out;
    const auto src = plate.getClippedImage (area).convertedToFormat (juce::Image::ARGB);
    const int w = area.getWidth(), h = area.getHeight();
    std::vector<float> ink ((size_t) (w * h));
    {
        const juce::Image::BitmapData in (src, juce::Image::BitmapData::readOnly);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const auto c = in.getPixelColour (x, y);   // the words are white or silver; frames and glow are coloured
                const int lo = juce::jmin (c.getRed(), c.getGreen(), c.getBlue()), hi = juce::jmax (c.getRed(), c.getGreen(), c.getBlue());
                ink[(size_t) (y * w + x)] = hi - lo > 70 ? 0.0f : juce::jlimit (0.0f, 1.0f, ((float) lo - 65.0f) / 105.0f);
            }
    }

    // every connected shape is a letter, an icon, or a piece of the painted frame
    struct Shape { juce::Rectangle<int> box; std::vector<int> px; float peak = 0.0f; };
    std::vector<Shape> shapes;
    std::vector<char> seen (ink.size(), 0);
    for (int start = 0; start < w * h; ++start)
    {
        if (seen[(size_t) start] || ink[(size_t) start] < 0.12f) continue;
        Shape s;
        std::vector<int> todo { start };
        seen[(size_t) start] = 1;
        int x0 = w, y0 = h, x1 = 0, y1 = 0;
        while (! todo.empty())
        {
            const int p = todo.back(), x = p % w, y = p / w;
            todo.pop_back();
            s.px.push_back (p);
            s.peak = juce::jmax (s.peak, ink[(size_t) p]);
            x0 = juce::jmin (x0, x); x1 = juce::jmax (x1, x); y0 = juce::jmin (y0, y); y1 = juce::jmax (y1, y);
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
                    const int n = ny * w + nx;
                    if (! seen[(size_t) n] && ink[(size_t) n] >= 0.12f) { seen[(size_t) n] = 1; todo.push_back (n); }
                }
        }
        s.box = { x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
        const auto mid = s.box.getCentre();
        const bool frame = x0 < 3 || y0 < 3 || x1 > w - 4 || y1 > h - 4
                             || s.box.getWidth() > w * 0.45f || s.box.getHeight() > h * 0.72f
                             || mid.y < h * 0.2f || mid.y > h * 0.77f || mid.x < w * 0.07f || mid.x > w * 0.95f;
        const bool speck = s.peak < 0.55f || s.px.size() < (size_t) juce::roundToInt (3.0f * scale * scale);
        const bool lamp  = dropLamp && (float) mid.x < (float) w * 0.34f;
        if (! frame && ! speck && ! lamp) shapes.push_back (std::move (s));
    }
    if (shapes.empty()) return out;

    auto box = shapes.front().box;
    for (const auto& s : shapes) box = box.getUnion (s.box);
    box = box.expanded (1).getIntersection ({ 0, 0, w, h });
    out->mask = juce::Image (juce::Image::SingleChannel, box.getWidth(), box.getHeight(), true);
    {
        juce::Image::BitmapData px (out->mask, juce::Image::BitmapData::writeOnly);
        for (const auto& s : shapes)
            for (int p : s.px)
                *px.getPixelPointer (p % w - box.getX(), p / w - box.getY()) = (juce::uint8) juce::roundToInt (255.0f * ink[(size_t) p]);
    }
    out->size = { (float) box.getWidth() / (float) w, (float) box.getHeight() / (float) h };
    return out;
}

void drawWords (juce::Graphics& g, const PaintedWords& words, juce::Rectangle<float> area, juce::Colour colour)
{
    if (words.mask.isNull()) return;
    float w = words.size.x * area.getWidth(), h = words.size.y * area.getHeight();
    const auto room = faceOf (area).reduced (1.0f, 0.0f);
    const float fit = juce::jmin (1.0f, room.getWidth() / w, (room.getHeight() + 2.0f) / h);   // same size as painted unless it would touch the frame
    w *= fit; h *= fit;
    g.setColour (colour);
    g.setImageResamplingQuality (juce::Graphics::highResamplingQuality);
    g.drawImage (words.mask, juce::Rectangle<float> (w, h).withCentre (area.getCentre()), juce::RectanglePlacement::stretchToFit, true);
}
} // namespace hem::parts
