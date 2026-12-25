/* Stand-in for the opus header that src/audio.c includes for MSU-1 tracks. The harness never enables MSU,
   so these are declared here and defined as aborting stubs in harness.c. engine/ does not carry third_party/. */
#pragma once
#include <stdint.h>
typedef struct OpusDecoder OpusDecoder;
#define OPUS_RESET_STATE 4028
OpusDecoder *opus_decoder_create(int32_t Fs, int channels, int *error);
int opus_decode(OpusDecoder *st, const unsigned char *data, int32_t len, int16_t *pcm, int frame_size, int decode_fec);
int opus_decoder_ctl(OpusDecoder *st, int request, ...);
void opus_decoder_destroy(OpusDecoder *st);
