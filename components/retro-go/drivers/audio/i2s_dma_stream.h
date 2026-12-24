#pragma once

// One producer holds the audio device mutex. The I2S EOF interrupt is the
// only consumer. Publish each cursor after touching its samples so neither
// core needs to hold a spinlock while accessing the ring.
typedef struct
{
    rg_audio_frame_t *frames;
    uint32_t read;
    uint32_t write;
    uint32_t space_needed;
    bool buffering;
    bool played;
    unsigned buffer_wait;
} i2s_dma_stream_t;

_Static_assert((RG_AUDIO_QUEUE_LENGTH & (RG_AUDIO_QUEUE_LENGTH - 1)) == 0,
               "The I2S DMA stream ring must have a power-of-two capacity");

static inline __attribute__((always_inline)) size_t stream_space(const i2s_dma_stream_t *stream)
{
    const uint32_t read = __atomic_load_n(&stream->read, __ATOMIC_SEQ_CST);
    const uint32_t write = __atomic_load_n(&stream->write, __ATOMIC_RELAXED);
    return RG_AUDIO_QUEUE_LENGTH - (write - read);
}

static inline size_t stream_enqueue(i2s_dma_stream_t *stream, const rg_audio_frame_t *data, size_t count)
{
    const uint32_t write = __atomic_load_n(&stream->write, __ATOMIC_RELAXED);
    count = RG_MIN(count, stream_space(stream));
    const size_t offset = write & (RG_AUDIO_QUEUE_LENGTH - 1);
    const size_t first = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - offset);
    if (count)
    {
        memcpy(stream->frames + offset, data, first * sizeof(*data));
        if (first < count)
            memcpy(stream->frames, data + first, (count - first) * sizeof(*data));
        __atomic_store_n(&stream->write, write + count, __ATOMIC_RELEASE);
    }
    return count;
}

// Both SRAM allocations are word-aligned. Use a single load and store per
// stereo pair, including when the PCM ring wraps.
typedef uint32_t __attribute__((may_alias)) i2s_stereo_word_t;
_Static_assert(sizeof(rg_audio_frame_t) == sizeof(i2s_stereo_word_t), "Expected 16-bit stereo PCM");

static inline __attribute__((always_inline)) size_t stream_refill(i2s_dma_stream_t *stream,
                                                                 void *dma_buffer, size_t frames)
{
    volatile i2s_stereo_word_t *dma = dma_buffer;
    const i2s_stereo_word_t *pcm = (const i2s_stereo_word_t *)stream->frames;
    const uint32_t write = __atomic_load_n(&stream->write, __ATOMIC_ACQUIRE);
    const uint32_t read = __atomic_load_n(&stream->read, __ATOMIC_RELAXED);
    const size_t available = write - read;
    size_t count = 0;
    // After a gap, a single game frame can arrive well before the next
    // one. Rebuild a little headroom to avoid repeatedly starving on
    // alternating long and short frames. Bound the delay for short sounds.
    const bool recovering = stream->played && available > 2 * frames;
    const size_t threshold = recovering ? 6 * frames : 2 * frames;
    const unsigned max_wait = recovering ? 4 : 2;
    if (!stream->buffering || available >= threshold || (available && ++stream->buffer_wait >= max_wait))
    {
        stream->buffer_wait = 0;
        count = RG_MIN(available, frames);
        const size_t offset = read & (RG_AUDIO_QUEUE_LENGTH - 1);
        const size_t first = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - offset);
        // Volatile DMA stores keep the interrupt independent of libc code
        // placement. The I2S driver handles cache synchronization.
        for (size_t i = 0; i < first; ++i)
            dma[i] = pcm[offset + i];
        for (size_t i = first; i < count; ++i)
            dma[i] = pcm[i - first];
        __atomic_store_n(&stream->read, read + count, __ATOMIC_SEQ_CST);
    }
    for (size_t i = count; i < frames; ++i)
        dma[i] = 0;
    return count;
}
