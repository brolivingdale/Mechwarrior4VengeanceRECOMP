/* c372: host sound output for the guest's DirectSound (MW4 uses DirectSound 7-style buffers + 3D buffers/listener).
   The guest keeps its buffer bytes in guest memory (Lock hands out guest pointers); Unlock copies the written ranges to a
   real host buffer. Ids: 0 = no host buffer (headless / failed): the guest side then emulates the play position.
   Structures passed raw: WAVEFORMATEX (18 bytes), DS3DBUFFER (64 bytes), DS3DLISTENER (64 bytes) - same layout in 32/64-bit. */
#ifndef AUDIO_H
#define AUDIO_H
#include <stdint.h>
int      a_init(void);                                           /* 1 = real output */
uint32_t a_buf_new(const void *wfx18, uint32_t bytes, int want3d);
uint32_t a_buf_dup(uint32_t id);
void     a_buf_free(uint32_t id);
void     a_buf_write(uint32_t id, uint32_t off, const void *p, uint32_t n);
void     a_buf_play(uint32_t id, int loop);
void     a_buf_stop(uint32_t id);
uint32_t a_buf_status(uint32_t id);                              /* DSBSTATUS bits */
void     a_buf_pos(uint32_t id, uint32_t *play, uint32_t *write);
void     a_buf_setpos(uint32_t id, uint32_t pos);
void     a_buf_vol(uint32_t id, int32_t v);
void     a_buf_pan(uint32_t id, int32_t p);
void     a_buf_freq(uint32_t id, uint32_t f);
int      a_buf_is3d(uint32_t id);
int      a_buf_make3d(uint32_t id);                                /* c397: 2D buffer -> emulated 3D (volume/pan from position) */
const char *a_buf_kind(uint32_t id);                             /* c386: "DS3D", "emulated 3D", "2D" */
/* c397: for traces: min/max distance, mode, host volume and (emulated) distance attenuation in 1/100 dB; 0 = no buffer */
int      a_buf_info(uint32_t id, float *mn, float *mx, int *mode, int32_t *vol, int32_t *att);
/* 3D buffer: 0 position(xyz) 1 velocity(xyz) 2 min distance 3 max distance 4 mode (as float) 5 cone angles (in,out as float)
   6 cone orientation(xyz) 7 cone outside volume (as float) 8 all parameters (v = raw DS3DBUFFER) */
void     a_3d(uint32_t id, int what, const float *v, uint32_t apply);
int      a_3d_get(uint32_t id, void *ds3dbuffer64);
/* listener: 0 position 1 velocity 2 orientation(6) 3 distance factor 4 doppler factor 5 rolloff factor 6 commit 7 all (raw DS3DLISTENER) */
void     a_lis(int what, const float *v, uint32_t apply);
int      a_lis_get(void *ds3dlistener64);
void     a_primary_format(const void *wfx18);
int      a_is_mixer(void);                                       /* c416: 1 = our software mixer (audio_mix.inc) is the output */
#endif
