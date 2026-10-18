#include "ModuleBase.h"
#include "ModuleMakers.h"
#include "ModuleRegistry.h"

namespace hem
{
namespace
{
/**
    Spectrum / spectrogram analyser. The audio passes through untouched; every measurement runs
    in the editor (message thread) on the module's display FIFO, so the audio thread does no FFT work.
    The plate controls are ordinary parameters (saved with the project); RESET (action 1) clears
    the max-hold trace, the averaging and the spectrogram.
*/
class SpectrumSpectrogram final : public ModuleBase
{
public:
    void performAction (int id) override { if (id == 1) displayResetCount.fetch_add (1); }

protected:
    void bind (const Getter&) override {}
    void prepare (double, int) override {}
    void reset() noexcept override {}
    void process (float*, float*, int) noexcept override {}
};
}

ModuleInfo makeSpectrumSpectrogram()
{
    using namespace prm;
    using C = ControlSpec;
    ModuleInfo m;
    m.index = 30; m.key = "m30"; m.name = "Spectrum / Spectrogram";
    m.plate = "30-Spectrum-Spectrogram-Original-Faceplate.png";
    m.params = {
        c ("fftSize", "FFT Size", { "1024", "2048", "4096", "8192", "16384" }, 2),
        c ("window", "Window Type", { "Hann", "Hamming", "Blackman-Harris", "Flat Top", "Rectangular" }, 0),
        c ("channel", "Channel", { "Mono (L+R)", "Left", "Right", "Side (L-R)" }, 0),
        f ("averaging", "Averaging", 0.0f, 100.0f, 50.0f, U::percent),
        f ("history", "History", 2.0f, 30.0f, 10.0f, U::seconds, 10.0f),
        f ("range", "Display Range", 30.0f, 120.0f, 90.0f, U::db),
        c ("specMode", "Spectrum Mode", { "Peak", "RMS" }, 0),
        b_ ("maxHold", "Max Hold", false),
        b_ ("freeze", "Freeze", false),
        c ("specView", "Spectrogram View", { "Flat", "Depth" }, 0),
        b_ ("bypass", "Bypass", false) };
    const auto amber = juce::Colour (0xffff8a1e), gold = juce::Colour (0xfff5c44a);
    m.controls = {
        ctl::display (C::Display::fftSpectrum, { 128, 210, 767, 268 }),
        ctl::display (C::Display::spectrogram, { 1040, 210, 494, 268 }),
        ctl::meter (C::MeterSource::outL, { 1551, 236, 18, 236 }),
        ctl::meter (C::MeterSource::outR, { 1572, 236, 18, 236 }),
        ctl::combo ("fftSize", { 75, 612, 213, 48 }),
        ctl::combo ("window", { 342, 612, 216, 48 }),
        ctl::combo ("channel", { 610, 612, 187, 48 }),
        ctl::knob ("averaging", 957, 628, 66, { 878, 682, 147, 32 }),
        ctl::knob ("history",  1221, 629, 66, { 1148, 682, 147, 32 }),
        ctl::knob ("range",    1487, 628, 66, { 1416, 682, 147, 32 }),
        ctl::radio ("specMode", 0, { 349, 784, 104, 76 }, amber),
        ctl::radio ("specMode", 1, { 482, 784, 106, 76 }, amber),
        ctl::toggle ("maxHold", { 614, 784, 106, 76 }, gold),
        ctl::toggle ("freeze", { 748, 784, 106, 76 }, gold),
        ctl::action (1, { 881, 784, 106, 76 }, juce::Colour (0xffff3b3b)),
        ctl::radio ("specView", 0, { 1059, 792, 106, 72 }, amber),
        ctl::radio ("specView", 1, { 1191, 792, 106, 72 }, amber),
        ctl::readout (0, "dtext", { 1485, 762, 146, 38 }),
        ctl::readout (1, "dtext", { 1485, 826, 146, 38 }) };
    m.create = [] { return std::unique_ptr<ModuleBase> (new SpectrumSpectrogram()); };
    return m;
}
} // namespace hem
