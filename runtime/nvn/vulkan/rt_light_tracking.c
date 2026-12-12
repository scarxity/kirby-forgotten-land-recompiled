#include "rt_light_tracking.h"
#include <math.h>
#include <string.h>

// CPU decoder for diagnostics and regression fixtures. Production resolves these same
// moments on the GPU and consumes them in the originating frame, without a history filter.
bool kirby_light_observation(const KirbyEmitterMoments *samples, const float unused[16],
                             uint64_t family, KirbyLightObservation *out) {
    (void)unused;
    KirbyEmitterMoments total = {0};
    for (unsigned i = 0; i < KIRBY_RT_EMITTER_SHARDS; ++i) {
        const KirbyEmitterMoments *s = &samples[i];
        total.weight += s->weight;
        total.x += s->x; total.y += s->y; total.depth += s->depth;
        total.red += s->red; total.green += s->green; total.blue += s->blue;
        total.energy += s->energy;
        total.maximum = total.maximum > s->maximum ? total.maximum : s->maximum;
    }
    if (!total.weight || !total.maximum) return false;
    double mean = 1.0 / (double)total.weight;
    out->family = family;
    memset(out->light.stability,0,sizeof out->light.stability);
    const uint64_t xyz[] = {total.x, total.y, total.depth};
    for (unsigned i = 0; i < 3; ++i) {
        out->light.position[i] = (float)((int64_t)xyz[i] * mean / 4096.0);
        if (!isfinite(out->light.position[i])) return false;
    }
    out->light.position[3] = 0.12f;
    out->light.color_energy[0] = (float)(total.red * mean / 255.0);
    out->light.color_energy[1] = (float)(total.green * mean / 255.0);
    out->light.color_energy[2] = (float)(total.blue * mean / 255.0);
    out->light.color_energy[3] = fminf(3.0f, (float)total.maximum / 256.0f);
    return true;
}
