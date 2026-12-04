#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AcvUiDraw AcvUiDraw;

#define ACV_UI_FONT_W 8
#define ACV_UI_FONT_H 16

/* Lifecycle: called on the render thread inside s_overlay.frame / release. */
AcvUiDraw* acv_ui_create(void* device, void* queue, unsigned buffer_count);
void       acv_ui_destroy(AcvUiDraw* ui);

/* Begin building a 2D UI frame for target window dimensions (w x h). */
void acv_ui_begin(AcvUiDraw* ui, unsigned win_w, unsigned win_h);

/* Primitives (coordinates in window pixels, colors in 0xRRGGBBAA). */
void acv_ui_rect(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t rgba);
void acv_ui_rect_grad_v(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t top_rgba, uint32_t bot_rgba);
void acv_ui_rect_grad_h(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t left_rgba, uint32_t right_rgba);
void acv_ui_tri(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                float x2, float y2, uint32_t rgba);
void acv_ui_line(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                 float thickness, uint32_t rgba);
void acv_ui_border(AcvUiDraw* ui, float x, float y, float w, float h,
                   float thickness, uint32_t rgba);
void acv_ui_text(AcvUiDraw* ui, float x, float y, float scale, uint32_t rgba, const char* text);
void acv_ui_text_clipped(AcvUiDraw* ui, float x, float y, float scale, float max_w,
                         uint32_t rgba, const char* text);
float acv_ui_text_width(const char* text, float scale);

/* Submit batched 2D UI draw call onto back_buffer[index] (entered & exited in PRESENT state). */
void acv_ui_end_and_submit(AcvUiDraw* ui, void* back_buffer, unsigned index,
                           unsigned win_w, unsigned win_h);

#ifdef __cplusplus
}
#endif
