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
    unsigned prebuffer_frames;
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

static inline __attribute__((always_inline)) void stream_copy_pcm(volatile i2s_stereo_word_t *dma,
                                                                  const i2s_stereo_word_t *pcm, size_t count)
{
#if CONFIG_IDF_TARGET_ESP32P4
    // The usual 128/192-frame descriptors and both sides of a ring wrap
    // are multiples of four. Keep the EOF callback independent of libc.
    while (count >= 4)
    {
        dma[0] = pcm[0];
        dma[1] = pcm[1];
        dma[2] = pcm[2];
        dma[3] = pcm[3];
        dma += 4;
        pcm += 4;
        count -= 4;
    }
#endif
    for (size_t i = 0; i < count; ++i)
        dma[i] = pcm[i];
}

static inline __attribute__((always_inline)) size_t stream_refill(i2s_dma_stream_t *stream,
                                                                 void *dma_buffer, size_t frames)
{
    volatile i2s_stereo_word_t *dma = dma_buffer;
    const i2s_stereo_word_t *pcm = (const i2s_stereo_word_t *)stream->frames;
    const uint32_t write = __atomic_load_n(&stream->write, __ATOMIC_ACQUIRE);
    const uint32_t read = __atomic_load_n(&stream->read, __ATOMIC_RELAXED);
    const size_t available = write - read;
    size_t count = 0;
    // Prime the stream across a game-frame boundary at startup and after
    // starvation. Count time only while PCM is pending so an isolated short
    // sound still plays even if its producer never submits another block.
    if (stream->buffering && available && available < stream->prebuffer_frames)
        stream->buffer_wait += frames;
    if (!stream->buffering || available >= stream->prebuffer_frames ||
        stream->buffer_wait >= stream->prebuffer_frames)
    {
        stream->buffer_wait = 0;
        count = RG_MIN(available, frames);
        const size_t offset = read & (RG_AUDIO_QUEUE_LENGTH - 1);
        const size_t first = RG_MIN(count, RG_AUDIO_QUEUE_LENGTH - offset);
        // Volatile DMA stores keep the interrupt independent of libc code
        // placement. The I2S driver handles cache synchronization.
        stream_copy_pcm(dma, pcm + offset, first);
        if (first < count)
            stream_copy_pcm(dma + first, pcm, count - first);
        __atomic_store_n(&stream->read, read + count, __ATOMIC_SEQ_CST);
    }
    for (size_t i = count; i < frames; ++i)
        dma[i] = 0;
    return count;
}
