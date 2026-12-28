#ifndef KACHI_FRAMES_H
#define KACHI_FRAMES_H

void kachi_frame_configure(void);
void kachi_frame_quad(const void *data);
void kachi_frame_sample(int width,int height,unsigned format,unsigned type,
                        const void *pixels);
int kachi_frame_begin_guest(int old_viewport[4]);
void kachi_frame_end_guest(const int old_viewport[4]);
void kachi_frame_skip(void);
void kachi_frame_draw(void *window);

#endif
