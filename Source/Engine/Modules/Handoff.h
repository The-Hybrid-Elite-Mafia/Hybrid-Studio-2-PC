#pragma once

#include <juce_core/juce_core.h>
#include <atomic>

namespace hem::dsp
{
/**
    Lock-free message -> audio handoff of an immutable, reference-counted object
    (the same protocol as HybridEngine's sample handoff).

    Invariant: the pool (message thread) always holds one reference to every object the
    audio thread could reach, so an audio-thread decrement never reaches zero and nothing
    is ever freed on the audio thread.
      publish (message): pending null -> p   (else queued and retried by collect())
      current (audio)  : load p, take a reference, then CAS pending p -> null
      collect (message): free x only if pending != x and refcount == 1 (pool only)
*/
template <class T>
class Handoff
{
public:
    using Ptr = juce::ReferenceCountedObjectPtr<T>;

    /** Message thread. */
    void publish (Ptr p)
    {
        if (p == nullptr) return;
        pool.addIfNotAlreadyThere (p.get());
        latest = p;
        T* expected = nullptr;
        if (pending.compare_exchange_strong (expected, p.get())) queued = nullptr;
        else queued = p;
        collect();
    }

    /** Message thread: retries a queued publish and frees objects nobody can reach. */
    void collect()
    {
        if (queued != nullptr)
        {
            T* expected = nullptr;
            if (pending.compare_exchange_strong (expected, queued.get())) queued = nullptr;
        }
        for (int i = pool.size(); --i >= 0;)
        {
            auto* obj = pool.getObjectPointerUnchecked (i);
            if (obj != latest.get() && obj != queued.get() && pending.load() != obj && obj->getReferenceCount() == 1)
                pool.remove (i);
        }
    }

    /** Message thread: the most recently published object (for displays). */
    T* getLatest() const noexcept { return latest.get(); }

    /** Audio thread: picks up a pending object (no allocation, no locks). */
    T* current() noexcept
    {
        if (T* p = pending.load())
        {
            audioRef = p;                       // reference taken before the slot is cleared
            pending.compare_exchange_strong (p, nullptr);
        }
        return audioRef.get();
    }

private:
    std::atomic<T*> pending { nullptr };
    Ptr queued, latest;                          // message thread
    juce::ReferenceCountedArray<T> pool;         // message thread: owns the final references
    Ptr audioRef;                                // audio thread
};
} // namespace hem::dsp
