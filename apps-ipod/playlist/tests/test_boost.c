#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "audio/digital_boost.h"

int main(void)
{
    int16_t in[2048], out[2048];
    struct boost_limiter s = {0};
    for (int level = 1; level <= 3; level++)
    {
        s.gain = 0;
        for (int i = 0; i < 2048; i++)
            in[i] = i % 2 ? -2000 : 4000;
        for (int i = 0; i < 60; i++)
        {
            memcpy(out, in, sizeof(in));
            digital_boost_process(&s, out, 1024, level);
        }
        double gain = 20 * log10(out[2046] / 4000.);
        printf("level %d, %.3f dB\n", level, gain);
        assert(fabs(gain - level * 3) < .01);
        assert(abs(out[2046] + out[2047]*2) <= 1);
        for (int n=1; n<=1024; n++)
        {
            for (int i=0; i<2*n; i++)
                in[i]=(int16_t)((i*37813u + n*2767u) & 65535);
            in[2*n-2]=-32768;
            in[2*n-1]=32767;
            memcpy(out, in, sizeof(in));
            digital_boost_process(&s, out, n, level);
            for (int i=0; i<2*n; i++)
            {
                assert(out[i] >= -32767 && (int)out[i] * in[i] >= 0);
                if (!(i%2))
                    assert(abs(out[i]*in[i+1]-out[i+1]*in[i])<=32768);
            }
            assert(out[2*n-2] <= -32765 && out[2*n-1] >= 32764);
        }
        memset(out, 0, sizeof(out));
        digital_boost_process(&s, out, 1024, level);
        for (int i=0; i<2048; i++) assert(!out[i]);
        memcpy(out, in, sizeof(in));
        digital_boost_process(&s, out, 1024, 0);
        assert(!s.gain && !memcmp(in, out, sizeof(in)));
    }
    puts("PASS off, silence, stereo link, full scale, odd block lengths");
}
