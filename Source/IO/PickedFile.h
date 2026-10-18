#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace hem::io
{
/** Android hands the app content:// URLs instead of file paths. These helpers turn a chooser
    result into a normal local file (a copy in app storage) and deliver written files back to the
    location picked in the system save dialog. On desktop they pass the chosen file straight through. */

inline juce::File importedFolder()
{
    auto d = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                 .getChildFile ("Hybrid Elite Mafia").getChildFile ("Imported");
    d.createDirectory();
    return d;
}

/** Copies the content behind `url` into app storage. Returns an invalid file on failure. */
inline juce::File importUrl (const juce::URL& url)
{
    auto name = url.getFileName();
    if (name.isEmpty())
        name = "picked";

    const auto stem = juce::File::createLegalFileName (name.upToLastOccurrenceOf (".", false, false));
    const auto ext  = name.containsChar ('.') ? name.fromLastOccurrenceOf (".", true, false) : juce::String();
    const auto dest = importedFolder().getNonexistentChildFile (stem.isEmpty() ? juce::String ("picked") : stem, ext, false);

    auto in = url.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress));
    if (in == nullptr)
        return {};

    juce::FileOutputStream out (dest);
    if (! out.openedOk())
        return {};
    out.writeFromInputStream (*in, -1);
    out.flush();
    return dest;
}

inline juce::Array<juce::File> pickedFiles (const juce::FileChooser& fc)
{
   #if JUCE_ANDROID
    juce::Array<juce::File> out;
    for (const auto& u : fc.getURLResults())
    {
        const auto f = importUrl (u);
        if (f.existsAsFile())
            out.add (f);
    }
    return out;
   #else
    return fc.getResults();
   #endif
}

inline juce::File pickedFile (const juce::FileChooser& fc)
{
    const auto all = pickedFiles (fc);
    return all.isEmpty() ? juce::File() : all.getFirst();
}

/** True when the chooser returned something (a save dialog returns a URL on Android, a file elsewhere). */
inline bool chooserHasResult (const juce::FileChooser& fc)
{
   #if JUCE_ANDROID
    return fc.getURLResult().isWellFormed();
   #else
    return fc.getResult() != juce::File();
   #endif
}

/** Android: streams a locally written file into the document chosen in the save dialog. */
inline bool deliverToChosenUrl (const juce::File& local, const juce::URL& target)
{
    auto out = target.createOutputStream();
    if (out == nullptr)
        return false;
    juce::FileInputStream in (local);
    if (! in.openedOk())
        return false;
    out->writeFromInputStream (in, -1);
    out->flush();
    return true;
}

/** Folder the app writes projects and renders to before they are copied out. */
inline juce::File workFolder (const juce::String& sub)
{
    auto d = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
                 .getChildFile ("Hybrid Elite Mafia").getChildFile (sub);
    d.createDirectory();
    return d;
}
} // namespace hem::io
