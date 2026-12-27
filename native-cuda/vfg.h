#pragma once
#include <stdint.h>

// All pointers are CUdeviceptr values in the caller's FFmpeg CUDA context.
struct vfg_surface {
    uint8_t *y, *uv;
    int y_pitch, uv_pitch;
};

struct vfg_config {
    void *context;
    int width, height, out_width, out_height;
    int ten_bit, full_range, quality;
    float kr, kb;
};

typedef void *(*vfg_init_fn)(const struct vfg_config *, char *, int);
typedef int (*vfg_run_fn)(void *, const struct vfg_surface *, const struct vfg_surface *,
                          const struct vfg_surface *, int64_t, float, char *, int);
typedef void (*vfg_close_fn)(void *);
