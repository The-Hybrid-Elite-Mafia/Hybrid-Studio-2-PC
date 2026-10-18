#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <map>
#include <utility>

namespace hem
{
/** True only in the Android build. Every desktop code path is unchanged when this is false. */
inline constexpr bool kTouchBuild =
   #if JUCE_ANDROID
    true;
   #else
    false;
   #endif

/** Where the phone is looking on a fixed-size faceplate canvas.
    zoom >= 1; (cx, cy) is the canvas point (0..1) at the centre of the view window. */
struct ViewState
{
    float zoom = 1.0f, cx = 0.5f, cy = 0.5f;
    juce::Rectangle<float> visible { 0.0f, 0.0f, 1.0f, 1.0f };   // normalised canvas area on screen (output of computeViewLayout)
};

struct ViewLayout
{
    juce::AffineTransform transform;
    juce::Rectangle<int> navArea;   // empty on desktop builds
    bool portrait = false;
};

/** Splits `bounds` into the area that shows the canvas and the touch navigation strip.
    Desktop: the whole area shows the canvas and there is no strip. */
inline juce::Rectangle<int> computeViewArea (juce::Rectangle<int> bounds, int refW, int refH,
                                             bool& portrait, juce::Rectangle<int>& navArea)
{
    portrait = kTouchBuild && bounds.getHeight() > bounds.getWidth();
    navArea = {};
    if (! kTouchBuild)
        return bounds;

    auto rest = bounds;
    if (portrait)
    {
        const int navH = juce::jlimit (150, 260, bounds.getHeight() / 4);
        navArea = rest.removeFromBottom (navH);
    }
    else
    {
        const int artW = (int) std::lround ((double) refW * (double) bounds.getHeight() / (double) refH);
        const int side = juce::jmax (72, bounds.getWidth() - artW);
        navArea = rest.removeFromRight (side);
    }
    return rest;
}

/** Fits a refW x refH canvas into `bounds`.
    Desktop: uniform fit, centred (identical to the previous behaviour).
    Android portrait: the canvas is fitted to the width in the upper part of the screen and can be
    zoomed/panned; the lower part is the navigation strip.
    Android landscape: the canvas is fitted to the height and can also be zoomed/panned;
    the spare side strip holds Fit and the action buttons. */
inline ViewLayout computeViewLayout (juce::Rectangle<int> bounds, int refW, int refH, ViewState& vs)
{
    ViewLayout out;
    const auto view = computeViewArea (bounds, refW, refH, out.portrait, out.navArea);

    vs.zoom = juce::jlimit (1.0f, 4.0f, vs.zoom);
    const float base = juce::jmin ((float) view.getWidth() / (float) refW, (float) view.getHeight() / (float) refH);
    const float s = base * vs.zoom;
    const float cw = (float) refW * s, ch = (float) refH * s;
    const float vx = (float) view.getX(), vy = (float) view.getY();
    const float vw = (float) view.getWidth(), vh = (float) view.getHeight();

    float ox, oy;
    if (cw <= vw) ox = vx + (vw - cw) * 0.5f;
    else
    {
        ox = juce::jlimit (vx + vw - cw, vx, vx + vw * 0.5f - vs.cx * cw);
        vs.cx = (vx + vw * 0.5f - ox) / cw;
    }
    if (ch <= vh) oy = vy + (vh - ch) * 0.5f;
    else
    {
        oy = juce::jlimit (vy + vh - ch, vy, vy + vh * 0.5f - vs.cy * ch);
        vs.cy = (vy + vh * 0.5f - oy) / ch;
    }

    const float x0 = juce::jlimit (0.0f, 1.0f, (vx - ox) / cw), x1 = juce::jlimit (0.0f, 1.0f, (vx + vw - ox) / cw);
    const float y0 = juce::jlimit (0.0f, 1.0f, (vy - oy) / ch), y1 = juce::jlimit (0.0f, 1.0f, (vy + vh - oy) / ch);
    vs.visible = { x0, y0, juce::jmax (0.0f, x1 - x0), juce::jmax (0.0f, y1 - y0) };

    out.transform = juce::AffineTransform::scale (s).translated (ox, oy);
    return out;
}

/** Touch navigation strip (Android only).
    Portrait: a minimap of the faceplate (drag it to move the view), zoom +/-, Fit and the action buttons.
    Landscape: a column holding just the action buttons. */
class TouchNav final : public juce::Component
{
public:
    TouchNav (ViewState& s, std::function<void()> viewChanged)
        : view (s), changed (std::move (viewChanged))
    {
        setOpaque (true);
        setAlwaysOnTop (true);
        for (auto* b : { &zoomIn, &zoomOut, &fit })
        {
            addAndMakeVisible (*b);
            styleButton (*b);
        }
        zoomIn.onClick  = [this] { view.zoom *= 1.4f; if (changed) changed(); };
        zoomOut.onClick = [this] { view.zoom /= 1.4f; if (changed) changed(); };
        fit.onClick     = [this] { view.zoom = 1.0f; view.cx = view.cy = 0.5f; if (changed) changed(); };
    }

    void setThumbnail (juce::Image img) { thumbnail = std::move (img); }

    /** Adds a labelled action button (e.g. "Menu", "Close"). */
    void addAction (const juce::String& label, std::function<void()> fn)
    {
        auto* b = actions.add (new juce::TextButton (label));
        styleButton (*b);
        b->onClick = std::move (fn);
        addAndMakeVisible (b);
    }

    juce::Component* getActionButton (int index) const { return actions[index]; }

    void setPortrait (bool p)
    {
        portrait = p;
        for (auto* b : { &zoomIn, &zoomOut })
            b->setVisible (p);
        fit.setVisible (true);   // Fit is always available: pinch zoom works in both orientations
        resized();
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff05080b));
        g.setColour (juce::Colour (0xff1c2a36));
        g.drawLine (0.0f, 0.5f, (float) getWidth(), 0.5f, 1.0f);
        if (! portrait || mapArea.isEmpty())
            return;

        g.setColour (juce::Colour (0xff0b1117));
        g.fillRect (mapArea);
        if (thumbnail.isValid())
        {
            g.setOpacity (0.55f);
            g.drawImage (thumbnail, mapArea.toFloat(), juce::RectanglePlacement::stretchToFit);
        }
        const auto v = view.visible;
        const auto r = juce::Rectangle<float> (mapArea.getX() + v.getX() * (float) mapArea.getWidth(),
                                               mapArea.getY() + v.getY() * (float) mapArea.getHeight(),
                                               v.getWidth() * (float) mapArea.getWidth(),
                                               v.getHeight() * (float) mapArea.getHeight());
        g.setColour (juce::Colour (0x3340d8ff));
        g.fillRect (r);
        g.setColour (juce::Colour (0xff2ec8ff));
        g.drawRect (r, 1.5f);
        g.setColour (juce::Colour (0xff3a4a58));
        g.drawRect (mapArea, 1);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (6);
        if (portrait)
        {
            auto buttons = area.removeFromRight (juce::jmin (150, area.getWidth() / 2));
            area.removeFromRight (6);
            // minimap: keeps the canvas aspect inside the remaining area
            const float aspect = 1673.0f / 940.0f;
            int mw = area.getWidth(), mh = (int) std::lround ((float) mw / aspect);
            if (mh > area.getHeight()) { mh = area.getHeight(); mw = (int) std::lround ((float) mh * aspect); }
            mapArea = juce::Rectangle<int> (area.getX(), area.getY() + (area.getHeight() - mh) / 2, mw, mh);

            const int rows = 2 + (actions.size() > 0 ? 1 : 0);
            const int rowH = buttons.getHeight() / rows;
            auto r1 = buttons.removeFromTop (rowH).reduced (0, 2);
            zoomIn.setBounds (r1.removeFromLeft (r1.getWidth() / 2).reduced (2, 0));
            zoomOut.setBounds (r1.reduced (2, 0));
            fit.setBounds (buttons.removeFromTop (rowH).reduced (2, 2));
            if (actions.size() > 0)
            {
                auto row = buttons.reduced (0, 2);
                const int w = row.getWidth() / actions.size();
                for (auto* a : actions)
                    a->setBounds (row.removeFromLeft (w).reduced (2, 0));
            }
        }
        else
        {
            mapArea = {};
            const int n = actions.size() + 1;   // Fit + actions
            const int h = juce::jmin (64, area.getHeight() / n);
            fit.setBounds (area.removeFromTop (h).reduced (2, 3));
            for (auto* a : actions)
                a->setBounds (area.removeFromTop (h).reduced (2, 3));
        }
    }

    void mouseDown (const juce::MouseEvent& e) override { moveTo (e); }
    void mouseDrag (const juce::MouseEvent& e) override { moveTo (e); }

private:
    void moveTo (const juce::MouseEvent& e)
    {
        if (! portrait || mapArea.isEmpty() || ! mapArea.expanded (8).contains (e.getPosition()))
            return;
        view.cx = juce::jlimit (0.0f, 1.0f, (float) (e.x - mapArea.getX()) / (float) mapArea.getWidth());
        view.cy = juce::jlimit (0.0f, 1.0f, (float) (e.y - mapArea.getY()) / (float) mapArea.getHeight());
        if (changed) changed();
    }

    static void styleButton (juce::TextButton& b)
    {
        b.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff17222c));
        b.setColour (juce::TextButton::textColourOffId, juce::Colour (0xffd8e6f0));
    }

    ViewState& view;
    std::function<void()> changed;
    juce::Image thumbnail;
    bool portrait = false;
    juce::Rectangle<int> mapArea;
    juce::TextButton zoomIn { "+" }, zoomOut { "-" }, fit { "Fit" };
    juce::OwnedArray<juce::TextButton> actions;
};
/** Two-finger pinch to zoom and two-finger drag to pan (Android only; does nothing on desktop).
    Listens to every touch on the canvas and its child controls without consuming them.
    The canvas point under the fingers stays under the fingers while zooming. */
class PinchZoom final : public juce::MouseListener
{
public:
    PinchZoom (juce::Component& ownerComponent, ViewState& s, std::function<void()> viewChanged)
        : owner (ownerComponent), view (s), changed (std::move (viewChanged)) {}

    ~PinchZoom() override { detach(); }

    /** Starts listening to touches on `surface` (the zoomable canvas). refW/refH are its unscaled size. */
    void attach (juce::Component& surface, int refWidth, int refHeight)
    {
        if (! kTouchBuild)
            return;
        detach();
        target = &surface;
        refW = refWidth;
        refH = refHeight;
        target->addMouseListener (this, true);
    }

    void detach()
    {
        if (target != nullptr)
            target->removeMouseListener (this);
        target = nullptr;
        touches.clear();
        pinching = false;
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dropStaleTouches();
        touches[e.source.getIndex()] = local (e);
        if (touches.size() == 2)
            begin();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        auto it = touches.find (e.source.getIndex());
        if (it == touches.end())
            return;
        it->second = local (e);
        if (pinching && touches.size() >= 2)
            update();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        touches.erase (e.source.getIndex());
        if (touches.size() < 2)
            pinching = false;
    }

private:
    juce::Point<float> local (const juce::MouseEvent& e) const
    {
        return e.getEventRelativeTo (&owner).position;
    }

    /** Forgets fingers whose "up" never reached us (e.g. the control under them was hidden). */
    void dropStaleTouches()
    {
        auto& desktop = juce::Desktop::getInstance();
        for (auto it = touches.begin(); it != touches.end();)
        {
            auto* src = desktop.getMouseSource (it->first);
            if (src == nullptr || ! src->isDragging())
                it = touches.erase (it);
            else
                ++it;
        }
    }

    std::pair<juce::Point<float>, juce::Point<float>> firstTwo() const
    {
        auto it = touches.begin();
        const auto a = it->second;
        ++it;
        return { a, it->second };
    }

    void begin()
    {
        if (refW <= 0 || refH <= 0)
            return;
        const auto [a, b] = firstTwo();
        startDist = juce::jmax (1.0f, a.getDistanceFrom (b));
        startZoom = view.zoom;

        const auto mid = (a + b) * 0.5f;
        const auto vl = computeViewLayout (owner.getLocalBounds(), refW, refH, view);
        float x = mid.x, y = mid.y;
        vl.transform.inverted().transformPoint (x, y);
        anchor = { x / (float) refW, y / (float) refH };
        pinching = true;
    }

    void update()
    {
        const auto [a, b] = firstTwo();
        const auto mid = (a + b) * 0.5f;
        view.zoom = juce::jlimit (1.0f, 4.0f, startZoom * a.getDistanceFrom (b) / startDist);

        bool portrait = false;
        juce::Rectangle<int> navArea;
        const auto area = computeViewArea (owner.getLocalBounds(), refW, refH, portrait, navArea).toFloat();
        const float base = juce::jmin (area.getWidth() / (float) refW, area.getHeight() / (float) refH);
        const float cw = (float) refW * base * view.zoom;
        const float ch = (float) refH * base * view.zoom;
        if (cw > 0.0f && ch > 0.0f)
        {
            // Keep the anchored canvas point under the fingers' midpoint (this also pans).
            view.cx = anchor.x + (area.getCentreX() - mid.x) / cw;
            view.cy = anchor.y + (area.getCentreY() - mid.y) / ch;
        }
        if (changed)
            changed();
    }

    juce::Component& owner;
    ViewState& view;
    std::function<void()> changed;
    juce::Component* target = nullptr;
    int refW = 0, refH = 0;
    std::map<int, juce::Point<float>> touches;
    bool pinching = false;
    float startDist = 1.0f, startZoom = 1.0f;
    juce::Point<float> anchor { 0.5f, 0.5f };
};
} // namespace hem
