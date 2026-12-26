#pragma once
namespace outrun::vita {
// Diagnostic linkage only; records the final API inputs for one draw.
void set_gxm_draw_trace(unsigned index);
void begin_gxm_frame_trace();
void end_gxm_frame_trace();
void gxm_frame_event(const char* format,...);
}
