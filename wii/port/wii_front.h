/* wii_front.h  What start_wii.c and main_wii.c share */
#ifndef WII_FRONT_H
#define WII_FRONT_H
#define WII_HOME "sd:/mvc2"
void wii_say(const char* fmt, ...);                         /* a line on the screen (main_wii.c) */
void wii_stop(const char* title, const char* what, unsigned long n);   /* shown until HOME, then the program ends */
void wii_audio_open(void);                                 /* the audio interface, started (wii_audio.c) */
void wii_audio_frame(void);                                /* a game frame of sound, to it */

#endif
