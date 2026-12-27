/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PODBOX_DIGITAL_BOOST_H
#define PODBOX_DIGITAL_BOOST_H
#include <stdint.h>

/* Interleaved stereo after the music DSP. The codec thread owns the state.
 * Q14 leaves enough headroom for a signed 16-bit sample at +9 dB. */
struct boost_limiter { int gain; };

static inline int boost_ceiling(const int16_t *pcm, int frames, int target)
{
    int peak = 0;
    for (int i = 0; i < frames * 2; i++)
    {
        int v = pcm[i];
        if (v < 0)
            v = -v;
        if (v > peak)
            peak = v;
    }
    return peak * target > 32767 * 16384 ? (32767 * 16384) / peak : target;
}

static inline void digital_boost_process(struct boost_limiter *state,
                                         int16_t *pcm, int frames, int level)
{
    static const int gains[] = {16384, 23143, 32690, 46176};
    if (level < 1 || level > 3)
    {
        state->gain = 0;
        return;
    }
    if (frames <= 0)
        return;

    /* One window of lookahead within the existing buffer, no added delay.
     * Both channels share the gain. Bound the first window immediately,
     * ramp down before the next peak, and release over several windows. */
    const int target = gains[level];
    int gain = state->gain ? state->gain : 16384;
    int cap = boost_ceiling(pcm, frames < 64 ? frames : 64, target);
    while (frames > 0)
    {
        int count = frames < 64 ? frames : 64;
        int left = frames - count;
        int next = left ? boost_ceiling(pcm + count * 2, left < 64 ? left : 64, target)
                        : cap;
        if (gain > cap)
            gain = cap;
        int end = cap < next ? cap : next;
        if (end > gain)
        {
            /* About 90 ms at 44.1 kHz. Scale partial windows too. */
            end = gain + (((end - gain) * count + 4095) >> 12);
        }
        int step = end - gain;
        if (count != 64)
            step = (step * 64) / count;
        for (int i = 1; i <= count; i++)
        {
            /* A partial final window has no upcoming peak. */
            int g = gain + ((step * i) >> 6);
            for (int c = 0; c < 2; c++)
            {
                *pcm = (*pcm * g + 8192) >> 14;
                pcm++;
            }
        }
        gain = end;
        cap = next;
        frames = left;
    }
    state->gain = gain;
}
#endif
