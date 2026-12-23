#pragma once

// One producer holds the audio device mutex. The I2S EOF interrupt is the
// only consumer. Publish each cursor after touching its samples so neither
// core needs to hold a spinlock while accessing the ring.
typedef struct
{
    rg_audio_frame_t *frames;
    uint32_t read;
    uint32_t write;
    bool buffering;
    bool played;
    unsigned buffer_wait;
} i2s_dma_stream_t;

_Static_assert((RG_AUDIO_QUEUE_LENGTH & (RG_AUDIO_QUEUE_LENGTH - 1)) == 0,
               "The I2S DMA stream ring must have a power-of-two capacity");

static inline size_t stream_enqueue(i2s_dma_stream_t *stream, const rg_audio_frame_t *data, size_t count)
{
    const uint32_t read = __atomic_load_n(&stream->read, __ATOMIC_ACQUIRE);
    const uint32_t write = __atomic_load_n(&stream->write, __ATOMIC_RELAXED);
    count = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - (write - read));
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

static inline __attribute__((always_inline)) size_t stream_refill(i2s_dma_stream_t *stream,
                                                                 volatile rg_audio_frame_t *dma, size_t frames)
{
    const uint32_t write = __atomic_load_n(&stream->write, __ATOMIC_ACQUIRE);
    const uint32_t read = __atomic_load_n(&stream->read, __ATOMIC_RELAXED);
    const size_t available = write - read;
    size_t count = 0;
    // Wait for two blocks on startup or after starvation. Play a short
    // sound or the tail of a stream after two EOFs even if nothing follows.
    if (!stream->buffering || available >= 2 * frames || (available && ++stream->buffer_wait >= 2))
    {
        stream->buffer_wait = 0;
        count = RG_MIN(available, frames);
        const size_t offset = read & (RG_AUDIO_QUEUE_LENGTH - 1);
        const size_t first = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - offset);
        // Volatile DMA stores keep the interrupt independent of libc code
        // placement. The I2S driver handles cache synchronization.
        for (size_t i = 0; i < first; ++i)
            dma[i] = stream->frames[offset + i];
        for (size_t i = first; i < count; ++i)
            dma[i] = stream->frames[i - first];
        __atomic_store_n(&stream->read, read + count, __ATOMIC_RELEASE);
    }
    for (size_t i = count; i < frames; ++i)
        dma[i] = (rg_audio_frame_t){0};
    return count;
}
