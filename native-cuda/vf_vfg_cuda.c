// In-tree mpv 0.41 filter. All decoded and generated images remain CUDA frames.
#include <windows.h>
#include <math.h>
#include <ffnvcodec/dynlink_loader.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_cuda.h>
#include "common/common.h"
#include "common/msg.h"
#include "filters/filter.h"
#include "filters/filter_internal.h"
#include "filters/user_filters.h"
#include "options/m_option.h"
#include "video/mp_image.h"
#include "vfg.h"

struct opts { int target, quality, max_width, max_height; };
struct priv {
    struct opts opts;
    HMODULE dll;
    vfg_init_fn init;
    vfg_run_fn run;
    vfg_close_fn close;
    void *engine;
    AVBufferRef *pool;
    struct mp_image *a, *b;
    struct vfg_config cfg;
    int64_t key, tick, generated;
    double origin, fps;
    bool bypass;
};

static void release_engine(struct priv *p)
{
    if (p->engine) p->close(p->engine);
    p->engine = NULL;
    av_buffer_unref(&p->pool);
}

static void reset(struct mp_filter *f)
{
    struct priv *p = f->priv;
    release_engine(p);
    TA_FREEP(&p->a);
    TA_FREEP(&p->b);
    p->key = p->tick = 0;
    p->bypass = false;
}

static void destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    MP_INFO(f, "VFG generated %lld frames\n", (long long)p->generated);
    reset(f);
    if (p->dll) FreeLibrary(p->dll);
}

static bool start(struct mp_filter *f, struct mp_image *a)
{
    struct priv *p = f->priv;
    if (!p->dll || !p->init || !p->run || !p->close || !a->hwctx ||
        a->imgfmt != IMGFMT_CUDA || (a->w | a->h) & 1 ||
        a->pts == MP_NOPTS_VALUE || (a->fields & MP_IMGFIELD_INTERLACED))
        return false;
    AVHWFramesContext *src = (void *)a->hwctx->data;
    if (src->sw_format != AV_PIX_FMT_NV12 && src->sw_format != AV_PIX_FMT_P010LE)
        return false;
    AVCUDADeviceContext *dev = src->device_ctx->hwctx;
    double scale = fmin(1.0, fmin((double)p->opts.max_width/a->w,
                                  (double)p->opts.max_height/a->h));
    struct vfg_config c = {
        .context = dev->cuda_ctx, .width = a->w, .height = a->h,
        .out_width = 2*lround(a->w*scale/2), .out_height = 2*lround(a->h*scale/2),
        .ten_bit = src->sw_format == AV_PIX_FMT_P010LE,
        .full_range = a->params.repr.levels == PL_COLOR_LEVELS_FULL,
        .quality = p->opts.quality, .kr = .2126f, .kb = .0722f,
    };
    switch (a->params.repr.sys) {
    case PL_COLOR_SYSTEM_BT_601: c.kr=.299f; c.kb=.114f; break;
    case PL_COLOR_SYSTEM_BT_2020_NC: c.kr=.2627f; c.kb=.0593f; break;
    case PL_COLOR_SYSTEM_UNKNOWN:
    case PL_COLOR_SYSTEM_BT_709: break;
    default: return false;
    }
    p->fps = p->opts.target;
    double hz = a->nominal_fps;
    if (hz > 0 && fabs(hz*1.001-round(hz*1.001)) < .002)
        p->fps /= 1.001;
    if (hz >= p->fps-.001) return false;

    p->pool = av_hwframe_ctx_alloc(src->device_ref);
    if (!p->pool) return false;
    AVHWFramesContext *dst = (void *)p->pool->data;
    dst->format = AV_PIX_FMT_CUDA;
    dst->sw_format = src->sw_format;
    dst->width = c.out_width;
    dst->height = c.out_height;
    if (av_hwframe_ctx_init(p->pool) < 0) return false;
    char err[512] = {0};
    p->engine = p->init(&c, err, sizeof(err));
    if (!p->engine) {
        MP_ERR(f, "CUDA init: %s\n",err);
        return false;
    }
    p->cfg = c;
    p->origin = a->pts;
    MP_INFO(f,"CUDA VFG %dx%d -> %dx%d %s %.3f fps\n",a->w,a->h,c.out_width,
            c.out_height,c.ten_bit ? "P010" : "NV12",p->fps);
    return true;
}

static struct vfg_surface surface(struct mp_image *img)
{
    return (struct vfg_surface){img->planes[0],img->planes[1],img->stride[0],img->stride[1]};
}

static struct mp_image *render(struct mp_filter *f, float phase)
{
    struct priv *p = f->priv;
    if (!phase && p->a->w == p->cfg.out_width && p->a->h == p->cfg.out_height)
        return mp_image_new_ref(p->a);
    AVFrame *frame = av_frame_alloc();
    if (!frame) return NULL;
    struct mp_image *out = NULL;
    if (av_hwframe_get_buffer(p->pool,frame,0) >= 0)
        out = mp_image_from_av_frame(frame);
    av_frame_free(&frame);
    if (!out) return NULL;
    mp_image_copy_attributes(out,p->a);
    out->params.crop = (struct mp_rect){0,0,out->w,out->h};
    struct vfg_surface a=surface(p->a), b=surface(p->b ? p->b : p->a), d=surface(out);
    char err[512] = {0};
    if (p->run(p->engine,&a,&b,&d,p->key,phase,err,sizeof(err))) {
        MP_ERR(f,"CUDA render: %s\n",err);
        talloc_free(out);
        return NULL;
    }
    if (phase && ++p->generated == 1)
        MP_INFO(f,"First Maxine frame generated on CUDA\n");
    return out;
}

static void bypass(struct mp_filter *f)
{
    struct priv *p = f->priv;
    MP_WARN(f,"VFG bypass: using original video\n");
    release_engine(p);
    p->bypass = true;
    // Never replay the previous image if its output interval has begun.
    if (p->tick && p->a && p->origin+(p->tick-1)/p->fps >= p->a->pts-.000001)
        TA_FREEP(&p->a);
    mp_filter_internal_mark_progress(f);
}

static void process(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (!mp_pin_in_needs_data(f->ppins[1])) return;
    if (p->bypass) {
        if (p->a || p->b) {
            struct mp_image **slot = p->a ? &p->a : &p->b;
            mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_VIDEO,*slot));
            *slot = NULL;
        } else {
            mp_pin_transfer_data(f->ppins[1],f->ppins[0]);
        }
        return;
    }
    if (!p->a) {
        struct mp_frame frame = mp_pin_out_read(f->ppins[0]);
        if (!frame.type) return;
        if (frame.type != MP_FRAME_VIDEO) {
            mp_pin_in_write(f->ppins[1],frame);
            return;
        }
        p->a = frame.data;
        if (!start(f,p->a)) { bypass(f); return; }
    }
    double pts = p->origin + p->tick/p->fps;
    float phase = 0;
    // Matroska often rounds source PTS to whole milliseconds.
    const double eps = .00055;
    if (pts > p->a->pts + eps) {
        if (!p->b) {
            struct mp_frame frame = mp_pin_out_read(f->ppins[0]);
            if (!frame.type) return;
            if (frame.type == MP_FRAME_EOF) {
                // Hold the last picture until its duration expires. Never interpolate
                // across EOF or request a nonexistent next decoded surface.
                double length = p->a->pkt_duration;
                if (!(length > 0 && length < .15))
                    length = p->a->nominal_fps > 0 ? 1/p->a->nominal_fps : 1/p->fps;
                if (pts < p->a->pts + length - eps) {
                    mp_pin_out_unread(f->ppins[0],frame);
                    goto emit;
                }
            }
            if (frame.type != MP_FRAME_VIDEO) {
                reset(f);
                mp_pin_in_write(f->ppins[1],frame);
                return;
            }
            p->b = frame.data;
        }
        struct mp_image *b = p->b;
        double dt = b->pts - p->a->pts;
        if (!b->hwctx || b->hwctx->data != p->a->hwctx->data ||
            b->w != p->a->w || b->h != p->a->h ||
            b->params.repr.sys != p->a->params.repr.sys ||
            b->params.repr.levels != p->a->params.repr.levels ||
            b->params.color.transfer != p->a->params.color.transfer ||
            (b->fields & MP_IMGFIELD_INTERLACED) || !(dt > 0 && dt < .15)) {
            bypass(f);
            return;
        }
        if (pts >= b->pts-eps) {
            talloc_free(p->a);
            p->a = p->b;
            p->b = NULL;
            p->key++;
            mp_filter_internal_mark_progress(f);
            return;
        }
        phase = (pts-p->a->pts)/dt;
    }
emit: ;
    struct mp_image *out = render(f,phase);
    if (!out) { bypass(f); return; }
    out->pts = pts;
    out->dts = MP_NOPTS_VALUE;
    out->nominal_fps = p->fps;
    out->pkt_duration = 1/p->fps;
    p->tick++;
    mp_pin_in_write(f->ppins[1],MAKE_FRAME(MP_FRAME_VIDEO,out));
}

static const struct mp_filter_info info = {
    .name="vfg_cuda", .priv_size=sizeof(struct priv),
    .process=process, .reset=reset, .destroy=destroy,
};
static struct mp_filter *create(struct mp_filter *parent, void *opts)
{
    struct mp_filter *f = mp_filter_create(parent,&info);
    if (f) {
        struct priv *p = f->priv;
        p->opts = *(struct opts *)opts;
        p->dll = LoadLibraryExW(L"vfg_cuda.dll",NULL,LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (p->dll) {
            p->init = (vfg_init_fn)GetProcAddress(p->dll,"vfg_init");
            p->run = (vfg_run_fn)GetProcAddress(p->dll,"vfg_run");
            p->close = (vfg_close_fn)GetProcAddress(p->dll,"vfg_close");
        }
        mp_filter_add_pin(f,MP_PIN_IN,"in");
        mp_filter_add_pin(f,MP_PIN_OUT,"out");
    }
    talloc_free(opts);
    return f;
}
#define OPT_BASE_STRUCT struct opts
static const m_option_t options[] = {
    {"target",OPT_CHOICE(target,{"60",60},{"120",120})},
    {"quality",OPT_CHOICE(quality,{"low",0},{"medium",1},{"high",2})},
    {"max-width",OPT_INT(max_width), M_RANGE(320,8192)},
    {"max-height",OPT_INT(max_height), M_RANGE(180,8192)},
    {0}
};
const struct mp_user_filter_entry vf_vfg_cuda = {
    .desc = {.name="vfg_cuda",.description="Maxine interpolation on CUDA hardware frames",
             .priv_size=sizeof(struct opts),.options=options,
             .priv_defaults=&(const struct opts){60,1,1920,1080}},
    .create=create,
};
