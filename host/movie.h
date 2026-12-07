/* c376: movie (cutscene) playback for the guest's DirectShow multimedia streams: MPEG-1 video + MP2 audio decoded on
   the host with pl_mpeg (host/pl_mpeg.h, MIT licence, github.com/phoboslab/pl_mpeg); sound goes through audio.h. */
#ifndef MOVIE_H
#define MOVIE_H
#include <stdint.h>
int    mv_open(const char *path);                 /* > 0 handle, 0 failed */
void   mv_close(int h);
void   mv_info(int h, int *w, int *hgt, double *fps, double *dur);
void   mv_run(int h, int run);                    /* start / pause (clock and sound) */
void   mv_rewind(int h);
double mv_time(int h);                            /* seconds into the movie */
int    mv_update(int h, uint8_t *rgba, int wait); /* 1 new picture in rgba (w*h*4), 0 no new picture, -1 movie ended */
int    mv_ended(int h);
void   mv_volume(int h, int32_t v);              /* DirectShow volume, hundredths of dB (0 = full) */
#endif
