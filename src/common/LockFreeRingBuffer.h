#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <cstring>

namespace Sonilink {

// Lock-free Single-Producer Single-Consumer (SPSC) stereo float ring buffer.
// Safe to push from REAPER's real-time audio thread with zero mutexes or allocations.
class LockFreeStereoRingBuffer {
public:
    explicit LockFreeStereoRingBuffer(size_t capacityFramesPowerOfTwo = 32768)
        : m_capacity(roundUpPow2(capacityFramesPowerOfTwo))
        , m_mask(m_capacity - 1)
        , m_buffer(m_capacity * 2, 0.0f)
        , m_writePos(0)
        , m_readPos(0) {}

    // Audio thread: write interleaved stereo frames (never blocks).
    // Returns number of frames actually written.
    size_t push(const float* left, const float* right, size_t numFrames) noexcept {
        const size_t w = m_writePos.load(std::memory_order_relaxed);
        const size_t r = m_readPos.load(std::memory_order_acquire);
        const size_t freeFrames = m_capacity - (w - r);
        const size_t toWrite = (numFrames < freeFrames) ? numFrames : freeFrames;

        for (size_t i = 0; i < toWrite; ++i) {
            const size_t idx = ((w + i) & m_mask) * 2;
            m_buffer[idx]     = left ? left[i] : 0.0f;
            m_buffer[idx + 1] = right ? right[i] : (left ? left[i] : 0.0f);
        }

        m_writePos.store(w + toWrite, std::memory_order_release);
        if (toWrite < numFrames) {
            m_droppedFrames.fetch_add(numFrames - toWrite, std::memory_order_relaxed);
        }
        return toWrite;
    }

    // Network thread: read interleaved stereo frames into dst (size >= maxFrames * 2).
    // Returns number of frames actually read.
    size_t pop(float* dstInterleaved, size_t maxFrames) noexcept {
        const size_t r = m_readPos.load(std::memory_order_relaxed);
        const size_t w = m_writePos.load(std::memory_order_acquire);
        const size_t available = w - r;
        const size_t toRead = (maxFrames < available) ? maxFrames : available;

        for (size_t i = 0; i < toRead; ++i) {
            const size_t idx = ((r + i) & m_mask) * 2;
            dstInterleaved[i * 2]     = m_buffer[idx];
            dstInterleaved[i * 2 + 1] = m_buffer[idx + 1];
        }

        m_readPos.store(r + toRead, std::memory_order_release);
        return toRead;
    }

    // Network thread: discard up to maxFrames oldest frames without copying.
    size_t discard(size_t maxFrames) noexcept {
        const size_t r = m_readPos.load(std::memory_order_relaxed);
        const size_t w = m_writePos.load(std::memory_order_acquire);
        const size_t available = w - r;
        const size_t toSkip = (maxFrames < available) ? maxFrames : available;
        m_readPos.store(r + toSkip, std::memory_order_release);
        return toSkip;
    }

    size_t availableFrames() const noexcept {
        const size_t w = m_writePos.load(std::memory_order_acquire);
        const size_t r = m_readPos.load(std::memory_order_acquire);
        return w - r;
    }

    uint64_t droppedFrames() const noexcept {
        return m_droppedFrames.load(std::memory_order_relaxed);
    }

    void clear() noexcept {
        m_readPos.store(m_writePos.load(std::memory_order_acquire), std::memory_order_release);
    }

    size_t capacity() const noexcept { return m_capacity; }

private:
    static size_t roundUpPow2(size_t v) noexcept {
        size_t p = 1;
        while (p < v) p <<= 1;
        return p;
    }

    const size_t m_capacity;
    const size_t m_mask;
    std::vector<float> m_buffer;
    alignas(64) std::atomic<size_t> m_writePos;
    alignas(64) std::atomic<size_t> m_readPos;
    alignas(64) std::atomic<uint64_t> m_droppedFrames{0};
};

} // namespace Sonilink
