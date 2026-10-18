#pragma once

#include "ModuleSpec.h"

namespace hem
{
// One maker per implemented module (each lives in its own .cpp).
ModuleInfo makeTransientArchitect();     // 01
ModuleInfo makeDynamicResonanceSuppressor(); // 02
ModuleInfo makeDynamicEqEight();         // 03
ModuleInfo makeMultibandDynamics();      // 04
ModuleInfo makeVocalRider();             // 05
ModuleInfo makeBreathMouthControl();     // 06
ModuleInfo makePlosiveControl();         // 07
ModuleInfo makeSmartGate();              // 08
ModuleInfo makeClipRepair();             // 09
ModuleInfo makeHumBuzzRemover();         // 10
ModuleInfo makeDcSubsonicCleaner();      // 11
ModuleInfo makeStereoPhaseLab();         // 12
ModuleInfo makeMidSideEq();              // 13
ModuleInfo makeMultibandImager();        // 14
ModuleInfo makeReferenceMatch();         // 15
ModuleInfo makeDrumReplacer();           // 16
ModuleInfo makePitchFormant();           // 17
ModuleInfo makeTimePitchStretch();       // 18
ModuleInfo makeConvolutionReverb();      // 19
ModuleInfo makeAlgorithmicReverb();      // 20
ModuleInfo makeMultitapDelay();          // 21
ModuleInfo makeTapeDelay();              // 22
ModuleInfo makeChorusFlangerPhaser();    // 23
ModuleInfo makeRotaryTremoloAutopan();   // 24
ModuleInfo makeAmpCabinetLab();          // 25
ModuleInfo makeParallelDistortion();     // 26
ModuleInfo makeExciter();                // 27
ModuleInfo makeTapeMachine();            // 28
ModuleInfo makeLoudnessMeteringLab();    // 29
ModuleInfo makeSpectrumSpectrogram();    // 30
ModuleInfo makeDeltaMonitor();           // 31

// Multitap display hook: effective time (ms) and level (0..1) of tap 0..7.
bool multitapInfo (const class ModuleBase& m, int tap, float& ms, float& level);
// Reference Match display hook (message thread only).
bool referenceMatchSpectra (const class ModuleBase& m, std::array<float, 31>& src, std::array<float, 31>& ref, bool& hasSrc, bool& hasRef);
} // namespace hem
