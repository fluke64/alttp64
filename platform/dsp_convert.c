/* zelda3's Dsp converted to and from the shared DSP's state (snes64/audio/s64dsp.h): every field, both ways. Used by
 * dsp_glue.c around snapshots, and by platform/host/dsp_fuzz.c to compare the two DSPs' whole state. */
#include <string.h>

#include "snes/dsp.h"
#include "dsp_glue.h"

void zn_dsp_import(s64dsp_t *d, const Dsp *z) {
    d->aram = z->apu_ram;
    memcpy(d->regs, z->ram, sizeof(d->regs));
    for (int i = 0; i < 8; i++) {
        const DspChannel *c = &z->channel[i];
        s64dsp_voice_t *v = &d->v[i];
        v->pitch = c->pitch;
        v->counter = c->pitchCounter;
        v->pmod = c->pitchModulation;
        memcpy(v->buf, c->decodeBuffer, sizeof(v->buf));
        v->srcn = c->srcn;
        v->addr = c->decodeOffset;
        v->flags = c->previousFlags;
        v->old = c->old;
        v->older = c->older;
        v->noise = c->useNoise;
        memcpy(v->rates, c->adsrRates, sizeof(v->rates));
        v->rate_counter = c->rateCounter;
        v->state = c->adsrState;
        v->sustain = c->sustainLevel;
        v->use_gain = c->useGain;
        v->gain_mode = c->gainMode;
        v->direct_gain = c->directGain;
        v->gain_value = c->gainValue;
        v->env = c->gain;
        v->key_on = c->keyOn;
        v->key_off = c->keyOff;
        v->out = c->sampleOut;
        v->vol_l = c->volumeL;
        v->vol_r = c->volumeR;
        v->echo = c->echoEnable;
    }
    d->dir = z->dirPage;
    d->even_cycle = z->evenCycle;
    d->mute = z->mute;
    d->reset = z->reset;
    d->mvol_l = z->masterVolumeL;
    d->mvol_r = z->masterVolumeR;
    d->noise = z->noiseSample;
    d->noise_rate = z->noiseRate;
    d->noise_counter = z->noiseCounter;
    d->echo_writes = z->echoWrites;
    d->evol_l = z->echoVolumeL;
    d->evol_r = z->echoVolumeR;
    d->efb = z->feedbackVolume;
    d->esa = z->echoBufferAdr;
    d->edl = z->echoDelay;
    d->echo_remain = z->echoRemain;
    d->echo_index = z->echoBufferIndex;
    d->fir_index = z->firBufferIndex;
    memcpy(d->fir, z->firValues, sizeof(d->fir));
    memcpy(d->fir_l, z->firBufferL, sizeof(d->fir_l));
    memcpy(d->fir_r, z->firBufferR, sizeof(d->fir_r));
    memcpy(d->samples, z->sampleBuffer, sizeof(d->samples));
    d->nsamples = z->sampleOffset;
}

void zn_dsp_export(Dsp *z, const s64dsp_t *d) {
    memcpy(z->ram, d->regs, sizeof(z->ram));
    for (int i = 0; i < 8; i++) {
        DspChannel *c = &z->channel[i];
        const s64dsp_voice_t *v = &d->v[i];
        c->pitch = v->pitch;
        c->pitchCounter = v->counter;
        c->pitchModulation = v->pmod;
        memcpy(c->decodeBuffer, v->buf, sizeof(c->decodeBuffer));
        c->srcn = v->srcn;
        c->decodeOffset = v->addr;
        c->previousFlags = v->flags;
        c->old = v->old;
        c->older = v->older;
        c->useNoise = v->noise;
        memcpy(c->adsrRates, v->rates, sizeof(c->adsrRates));
        c->rateCounter = v->rate_counter;
        c->adsrState = v->state;
        c->sustainLevel = v->sustain;
        c->useGain = v->use_gain;
        c->gainMode = v->gain_mode;
        c->directGain = v->direct_gain;
        c->gainValue = v->gain_value;
        c->gain = v->env;
        c->keyOn = v->key_on;
        c->keyOff = v->key_off;
        c->sampleOut = v->out;
        c->volumeL = v->vol_l;
        c->volumeR = v->vol_r;
        c->echoEnable = v->echo;
    }
    z->dirPage = d->dir;
    z->evenCycle = d->even_cycle;
    z->mute = d->mute;
    z->reset = d->reset;
    z->masterVolumeL = d->mvol_l;
    z->masterVolumeR = d->mvol_r;
    z->noiseSample = d->noise;
    z->noiseRate = d->noise_rate;
    z->noiseCounter = d->noise_counter;
    z->echoWrites = d->echo_writes;
    z->echoVolumeL = d->evol_l;
    z->echoVolumeR = d->evol_r;
    z->feedbackVolume = d->efb;
    z->echoBufferAdr = d->esa;
    z->echoDelay = d->edl;
    z->echoRemain = d->echo_remain;
    z->echoBufferIndex = d->echo_index;
    z->firBufferIndex = d->fir_index;
    memcpy(z->firValues, d->fir, sizeof(z->firValues));
    memcpy(z->firBufferL, d->fir_l, sizeof(z->firBufferL));
    memcpy(z->firBufferR, d->fir_r, sizeof(z->firBufferR));
    memcpy(z->sampleBuffer, d->samples, sizeof(z->sampleBuffer));
    z->sampleOffset = d->nsamples;
}
