// The decoding and playback engine of asekii-media, behind a small C API
// that `LibMedia` binds. FFmpeg decodes, swscale converts frames to
// straight RGBA, swresample converts audio to stereo float, PipeWire
// plays it. A player runs a video and an audio thread, each with a
// demuxer of its own, and keeps its clock on the audio actually played.
// With VA-API the video decodes on the GPU and frames leave as dma-bufs
// (NV12 or P010) that the renderer converts; without it, or when a frame
// cannot be exported, they are converted to RGBA here.
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

#define API __attribute__((visibility("default")))
#define ERRLEN 256

static double mono(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void say(char *err, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(err, ERRLEN, fmt, ap);
  va_end(ap);
}

static void say_av(char *err, const char *what, int code) {
  char buf[AV_ERROR_MAX_STRING_SIZE];
  av_strerror(code, buf, sizeof buf);
  say(err, "%s: %s", what, buf);
}

// --- One stream of one file ---------------------------------------------

typedef struct {
  AVFormatContext *fmt;
  AVCodecContext *codec;
  AVStream *st;
  AVPacket *pkt;
  AVFrame *frame;
  int flushing;
  int hw;  // decodes on the GPU through VA-API
} dec_t;

static void dec_close(dec_t *d) {
  av_frame_free(&d->frame);
  av_packet_free(&d->pkt);
  avcodec_free_context(&d->codec);
  avformat_close_input(&d->fmt);
  d->st = NULL;
}

// Opens the best stream of *type* in *path*: 0, AVERROR_STREAM_NOT_FOUND
// when the file has none, another negative code (and *err*) on failure.
static pthread_once_t log_once = PTHREAD_ONCE_INIT;
static void log_setup(void) {
  if (!getenv("ASEKII_MEDIA_LOG")) av_log_set_level(AV_LOG_QUIET);
}

// Picks the VA-API surfaces when the decoder offers them.
static enum AVPixelFormat pick_format(AVCodecContext *c, const enum AVPixelFormat *fmts) {
  for (const enum AVPixelFormat *f = fmts; *f != AV_PIX_FMT_NONE; f++)
    if (*f == AV_PIX_FMT_VAAPI) return *f;
  for (const enum AVPixelFormat *f = fmts; *f != AV_PIX_FMT_NONE; f++)
    if (!(av_pix_fmt_desc_get(*f)->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *f;
  return fmts[0];
}

// Gives *c* a VA-API device when its codec can decode with one: 1 then.
static int hw_setup(AVCodecContext *c, const AVCodec *codec, int extra) {
  for (int i = 0;; i++) {
    const AVCodecHWConfig *cfg = avcodec_get_hw_config(codec, i);
    if (!cfg) return 0;
    if (cfg->device_type == AV_HWDEVICE_TYPE_VAAPI && (cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) break;
  }
  AVBufferRef *dev = NULL;
  if (av_hwdevice_ctx_create(&dev, AV_HWDEVICE_TYPE_VAAPI, NULL, NULL, 0) < 0) return 0;
  c->hw_device_ctx = dev;
  c->get_format = pick_format;
  c->extra_hw_frames = extra;
  return 1;
}

// *hw*: decode video on the GPU when VA-API can, keeping *hw* extra
// surfaces for frames handed out.
static int dec_open(dec_t *d, const char *path, enum AVMediaType type, int hw, char *err) {
  pthread_once(&log_once, log_setup);
  memset(d, 0, sizeof *d);
  int r = avformat_open_input(&d->fmt, path, NULL, NULL);
  if (r < 0) { say_av(err, path, r); return r; }
  r = avformat_find_stream_info(d->fmt, NULL);
  if (r < 0) { say_av(err, path, r); dec_close(d); return r; }
  const AVCodec *codec = NULL;
  int s = av_find_best_stream(d->fmt, type, -1, -1, &codec, 0);
  if (s < 0) {
    if (s != AVERROR_STREAM_NOT_FOUND) say_av(err, path, s);
    dec_close(d);
    return s;
  }
  for (unsigned i = 0; i < d->fmt->nb_streams; i++)
    if ((int)i != s) d->fmt->streams[i]->discard = AVDISCARD_ALL;
  d->st = d->fmt->streams[s];
  d->codec = avcodec_alloc_context3(codec);
  d->pkt = av_packet_alloc();
  d->frame = av_frame_alloc();
  if (!d->codec || !d->pkt || !d->frame) { say(err, "out of memory"); dec_close(d); return AVERROR(ENOMEM); }
  avcodec_parameters_to_context(d->codec, d->st->codecpar);
  d->codec->pkt_timebase = d->st->time_base;
  d->codec->thread_count = 0;
  if (hw > 0 && type == AVMEDIA_TYPE_VIDEO && hw_setup(d->codec, codec, hw)) {
    d->hw = 1;
    r = avcodec_open2(d->codec, codec, NULL);
    if (r >= 0) return 0;
    // The device is there but this stream is not for it: decode on the CPU.
    avcodec_free_context(&d->codec);
    d->hw = 0;
    d->codec = avcodec_alloc_context3(codec);
    if (!d->codec) { say(err, "out of memory"); dec_close(d); return AVERROR(ENOMEM); }
    avcodec_parameters_to_context(d->codec, d->st->codecpar);
    d->codec->pkt_timebase = d->st->time_base;
    d->codec->thread_count = 0;
  }
  r = avcodec_open2(d->codec, codec, NULL);
  if (r < 0) { say_av(err, "codec", r); dec_close(d); return r; }
  return 0;
}

// Decodes the next frame into d->frame: 0, AVERROR_EOF at the end, or an
// error code.
static int dec_next(dec_t *d) {
  for (;;) {
    int r = avcodec_receive_frame(d->codec, d->frame);
    if (r != AVERROR(EAGAIN)) return r;
    if (d->flushing) return AVERROR_EOF;
    r = av_read_frame(d->fmt, d->pkt);
    if (r < 0) {
      avcodec_send_packet(d->codec, NULL);
      d->flushing = 1;
      continue;
    }
    if (d->pkt->stream_index == d->st->index) avcodec_send_packet(d->codec, d->pkt);
    av_packet_unref(d->pkt);
  }
}

static double dec_start(dec_t *d) {
  return d->st->start_time == AV_NOPTS_VALUE ? 0.0 : d->st->start_time * av_q2d(d->st->time_base);
}

// The time of d->frame in seconds from the start of the stream, or NAN.
static double dec_pts(dec_t *d) {
  int64_t ts = d->frame->best_effort_timestamp;
  if (ts == AV_NOPTS_VALUE) ts = d->frame->pts;
  if (ts == AV_NOPTS_VALUE) return NAN;
  return ts * av_q2d(d->st->time_base) - dec_start(d);
}

static double dec_duration(dec_t *d) {
  return d->frame->duration > 0 ? d->frame->duration * av_q2d(d->st->time_base) : 0.0;
}

static void dec_seek(dec_t *d, double t) {
  int64_t ts = (int64_t)((t + dec_start(d)) / av_q2d(d->st->time_base));
  av_seek_frame(d->fmt, d->st->index, ts, AVSEEK_FLAG_BACKWARD);
  avcodec_flush_buffers(d->codec);
  d->flushing = 0;
}

// The size frames are shown at: the coded size, widened or narrowed by the
// sample aspect ratio.
static void dec_size(dec_t *d, int *w, int *h) {
  *w = d->codec->width;
  *h = d->codec->height;
  AVRational sar = av_guess_sample_aspect_ratio(d->fmt, d->st, NULL);
  if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) *w = (int)lround(*w * av_q2d(sar));
  if (*w < 1) *w = 1;
}

// Converts *f* to straight RGBA of *w* x *h* into *dst*; a frame on the GPU
// is first copied down through *tmp*.
static int to_rgba(struct SwsContext **sws, AVFrame *f, AVFrame *tmp, uint8_t *dst, int w, int h) {
  if (f->hw_frames_ctx) {
    av_frame_unref(tmp);
    if (av_hwframe_transfer_data(tmp, f, 0) < 0) return -1;
    av_frame_copy_props(tmp, f);
    f = tmp;
  }
  *sws = sws_getCachedContext(*sws, f->width, f->height, f->format, w, h, AV_PIX_FMT_RGBA,
                              SWS_BICUBIC, NULL, NULL, NULL);
  if (!*sws) return -1;
  int space = f->colorspace;
  if (space == AVCOL_SPC_UNSPECIFIED || space == AVCOL_SPC_RGB) space = f->height >= 720 ? SWS_CS_ITU709 : SWS_CS_DEFAULT;
  sws_setColorspaceDetails(*sws, sws_getCoefficients(space), f->color_range == AVCOL_RANGE_JPEG,
                           sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16);
  uint8_t *planes[4] = {dst, NULL, NULL, NULL};
  int strides[4] = {w * 4, 0, 0, 0};
  sws_scale(*sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, planes, strides);
  return 0;
}

// --- dma-bufs ---------------------------------------------------------------

#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define FMT_R8 FOURCC('R', '8', ' ', ' ')
#define FMT_R16 FOURCC('R', '1', '6', ' ')
#define FMT_NV12 FOURCC('N', 'V', '1', '2')
#define FMT_P010 FOURCC('P', '0', '1', '0')

// A frame as dma-buf planes; the descriptors belong to the player.
typedef struct {
  uint32_t fourcc;
  int32_t width, height, planes;
  int32_t fd[4];
  uint32_t offset[4], pitch[4];
  uint64_t modifier;
  int32_t matrix;      // 0 BT.601, 1 BT.709, 2 BT.2020
  int32_t full_range;  // 0: video range
} am_dmabuf;

// Describes the DRM PRIME frame *f* as two-plane NV12 or P010: 0, or -1
// when its layout is something else.
static int describe(const AVFrame *f, am_dmabuf *out) {
  const AVDRMFrameDescriptor *d = (const AVDRMFrameDescriptor *)f->data[0];
  memset(out, 0, sizeof *out);
  const AVDRMPlaneDescriptor *pl[2];
  if (d->nb_layers == 2 && d->layers[0].nb_planes == 1 && d->layers[1].nb_planes == 1) {
    uint32_t y = d->layers[0].format;
    out->fourcc = y == FMT_R8 ? FMT_NV12 : y == FMT_R16 ? FMT_P010 : 0;
    pl[0] = &d->layers[0].planes[0];
    pl[1] = &d->layers[1].planes[0];
  } else if (d->nb_layers == 1 && d->layers[0].nb_planes == 2 &&
             (d->layers[0].format == FMT_NV12 || d->layers[0].format == FMT_P010)) {
    out->fourcc = d->layers[0].format;
    pl[0] = &d->layers[0].planes[0];
    pl[1] = &d->layers[0].planes[1];
  } else {
    return -1;
  }
  if (!out->fourcc) return -1;
  uint64_t mod = d->objects[pl[0]->object_index].format_modifier;
  for (int i = 0; i < 2; i++) {
    const AVDRMObjectDescriptor *o = &d->objects[pl[i]->object_index];
    if (o->format_modifier != mod) return -1;
    out->fd[i] = o->fd;
    out->offset[i] = (uint32_t)pl[i]->offset;
    out->pitch[i] = (uint32_t)pl[i]->pitch;
  }
  out->planes = 2;
  out->modifier = mod;
  out->width = f->width;
  out->height = f->height;
  switch (f->colorspace) {
    case AVCOL_SPC_BT470BG: case AVCOL_SPC_SMPTE170M: out->matrix = 0; break;
    case AVCOL_SPC_BT709: out->matrix = 1; break;
    case AVCOL_SPC_BT2020_NCL: case AVCOL_SPC_BT2020_CL: out->matrix = 2; break;
    default: out->matrix = f->height >= 720 ? 1 : 0;
  }
  out->full_range = f->color_range == AVCOL_RANGE_JPEG;
  return 0;
}

// --- Info ------------------------------------------------------------------

typedef struct {
  double duration;
  double fps;
  int32_t width, height;
  int32_t has_video, has_audio;
  int32_t sample_rate, channels;
} am_info;

static void fill_info(am_info *info, dec_t *v, dec_t *a) {
  memset(info, 0, sizeof *info);
  AVFormatContext *fmt = v->fmt ? v->fmt : a->fmt;
  if (fmt && fmt->duration != AV_NOPTS_VALUE) info->duration = fmt->duration / (double)AV_TIME_BASE;
  if (v->st) {
    info->has_video = 1;
    dec_size(v, &info->width, &info->height);
    AVRational r = av_guess_frame_rate(v->fmt, v->st, NULL);
    info->fps = r.num > 0 && r.den > 0 ? av_q2d(r) : 0.0;
  }
  if (a->st) {
    info->has_audio = 1;
    info->sample_rate = a->codec->sample_rate;
    info->channels = a->codec->ch_layout.nb_channels;
  }
}

// Reads what *path* holds without decoding it: 0, or -1 and *err*.
API int am_probe(const char *path, am_info *info, char *err) {
  dec_t v, a;
  int rv = dec_open(&v, path, AVMEDIA_TYPE_VIDEO, 0, err);
  if (rv < 0 && rv != AVERROR_STREAM_NOT_FOUND) return -1;
  int ra = dec_open(&a, path, AVMEDIA_TYPE_AUDIO, 0, err);
  if (ra < 0 && ra != AVERROR_STREAM_NOT_FOUND) { dec_close(&v); return -1; }
  if (rv < 0 && ra < 0) { say(err, "%s: no video or audio in it", path); return -1; }
  if (rv < 0) memset(&v, 0, sizeof v);
  if (ra < 0) memset(&a, 0, sizeof a);
  fill_info(info, &v, &a);
  dec_close(&v);
  dec_close(&a);
  return 0;
}

// --- Reader: frames one by one, for images --------------------------------

typedef struct {
  dec_t dec;
  struct SwsContext *sws;
  am_info info;
  char error[ERRLEN];
} am_reader;

API am_reader *am_reader_open(const char *path, char *err) {
  am_reader *r = calloc(1, sizeof *r);
  if (!r) { say(err, "out of memory"); return NULL; }
  int code = dec_open(&r->dec, path, AVMEDIA_TYPE_VIDEO, 0, err);
  if (code < 0) {
    if (code == AVERROR_STREAM_NOT_FOUND) say(err, "%s: no picture in it", path);
    free(r);
    return NULL;
  }
  dec_t none = {0};
  fill_info(&r->info, &r->dec, &none);
  return r;
}

API void am_reader_info(am_reader *r, am_info *info) { *info = r->info; }

// Decodes the next frame into *dst* (width * height * 4 bytes): 1, 0 at
// the end, -1 on failure (see am_reader_error).
API int am_reader_next(am_reader *r, uint8_t *dst, double *pts, double *duration) {
  int code = dec_next(&r->dec);
  if (code == AVERROR_EOF) return 0;
  if (code < 0) { say_av(r->error, "decode", code); return -1; }
  if (to_rgba(&r->sws, r->dec.frame, NULL, dst, r->info.width, r->info.height) < 0) {
    say(r->error, "no conversion from %s", av_get_pix_fmt_name(r->dec.frame->format));
    return -1;
  }
  *pts = dec_pts(&r->dec);
  *duration = dec_duration(&r->dec);
  return 1;
}

API const char *am_reader_error(am_reader *r) { return r->error; }

API void am_reader_close(am_reader *r) {
  if (!r) return;
  sws_freeContext(r->sws);
  dec_close(&r->dec);
  free(r);
}

// --- Player -----------------------------------------------------------------

#define SLOTS 3
#define HELD 3
#define CHANNELS 2

// A decoded frame: RGBA *pixels*, or *gpu*, a DRM PRIME frame on the GPU.
typedef struct {
  uint8_t *pixels;
  AVFrame *gpu;
  double pts;
  uint64_t serial;
} slot_t;

typedef struct {
  am_info info;
  pthread_mutex_t lock;
  pthread_cond_t cond;
  int quit;
  int gen;          // bumped by every seek
  double seek_to;

  // Video: a ring of converted frames, oldest at vhead.
  dec_t vdec;
  struct SwsContext *sws;
  pthread_t vthread;
  int vrunning;
  slot_t slots[SLOTS];
  AVFrame *tmp;            // a GPU frame copied down when it cannot be exported
  AVFrame *held[HELD];     // GPU frames handed out last, alive while drawn
  int nheld;
  int vhead, vcount, vdone;
  uint64_t vserial, shown;
  int need_first;

  // Audio: a ring of stereo float frames, the oldest at ar.
  dec_t adec;
  SwrContext *swr;
  pthread_t athread;
  int arunning;
  float *ring;
  int cap, ar, an, adone;
  double ring_pts;  // time of the frame at ar
  int ring_timed;
  float volume;

  // PipeWire.
  struct pw_thread_loop *loop;
  struct pw_stream *stream;
  int audio_ok;
  char warning[ERRLEN];

  // Clock: the audio played when a_valid, else base + wall time.
  int playing;
  double base, base_wall;
  int a_valid;
  double a_pts, a_delay, a_wall;
} am_player;

static double clock_locked(am_player *p) {
  double now = mono();
  if (p->a_valid && p->playing) {
    double t = p->a_pts - p->a_delay + (now - p->a_wall);
    if (t > p->a_pts) t = p->a_pts;
    p->base = t;
    p->base_wall = now;
    return t;
  }
  return p->playing ? p->base + (now - p->base_wall) : p->base;
}

static void *video_main(void *arg) {
  am_player *p = arg;
  int gen = 0;
  double target = 0.0;
  double frame = p->info.fps > 0 ? 1.0 / p->info.fps : 0.0;
  for (;;) {
    pthread_mutex_lock(&p->lock);
    while (!p->quit && p->gen == gen && (p->vcount == SLOTS || p->vdone)) pthread_cond_wait(&p->cond, &p->lock);
    if (p->quit) { pthread_mutex_unlock(&p->lock); break; }
    if (p->gen != gen) {
      gen = p->gen;
      target = p->seek_to;
      pthread_mutex_unlock(&p->lock);
      dec_seek(&p->vdec, target);
      continue;
    }
    slot_t *s = &p->slots[(p->vhead + p->vcount) % SLOTS];
    pthread_mutex_unlock(&p->lock);

    int code = dec_next(&p->vdec);
    double pts = code == 0 ? dec_pts(&p->vdec) : NAN;
    int keep = code == 0 && !(pts + frame < target);
    if (s->gpu) av_frame_unref(s->gpu);
    // Frames stretched by a sample aspect ratio go through swscale.
    if (keep && p->vdec.frame->format == AV_PIX_FMT_VAAPI &&
        p->vdec.frame->width == p->info.width && p->vdec.frame->height == p->info.height) {
      am_dmabuf probe;
      s->gpu->format = AV_PIX_FMT_DRM_PRIME;
      if (av_hwframe_map(s->gpu, p->vdec.frame, AV_HWFRAME_MAP_READ) < 0 || describe(s->gpu, &probe) < 0)
        av_frame_unref(s->gpu);
      else
        av_frame_copy_props(s->gpu, p->vdec.frame);
    }
    if (keep && !s->gpu->buf[0])
      keep = to_rgba(&p->sws, p->vdec.frame, p->tmp, s->pixels, p->info.width, p->info.height) == 0;

    pthread_mutex_lock(&p->lock);
    if (p->gen == gen) {
      if (code < 0) {
        p->vdone = 1;
      } else if (keep) {
        s->pts = isnan(pts) ? (p->vcount ? p->slots[(p->vhead + p->vcount - 1) % SLOTS].pts + frame : target) : pts;
        s->serial = ++p->vserial;
        p->vcount++;
      }
      pthread_cond_broadcast(&p->cond);
    }
    pthread_mutex_unlock(&p->lock);
  }
  return NULL;
}

// Waits for room in the ring and copies *n* frames of *src* into it, unless
// a seek or quit comes first.
static void ring_push(am_player *p, int gen, const float *src, int n, double pts) {
  while (n > 0) {
    pthread_mutex_lock(&p->lock);
    while (!p->quit && p->gen == gen && p->an == p->cap) pthread_cond_wait(&p->cond, &p->lock);
    if (p->quit || p->gen != gen) { pthread_mutex_unlock(&p->lock); return; }
    if (!p->ring_timed) { p->ring_pts = pts; p->ring_timed = 1; }
    int room = p->cap - p->an;
    int count = n < room ? n : room;
    for (int i = 0; i < count; i++) {
      int at = (p->ar + p->an + i) % p->cap;
      p->ring[at * CHANNELS] = src[i * CHANNELS];
      p->ring[at * CHANNELS + 1] = src[i * CHANNELS + 1];
    }
    p->an += count;
    pthread_mutex_unlock(&p->lock);
    src += count * CHANNELS;
    pts += count / (double)p->info.sample_rate;
    n -= count;
  }
}

static void *audio_main(void *arg) {
  am_player *p = arg;
  int gen = 0;
  double target = 0.0;
  int rate = p->info.sample_rate;
  float *out = NULL;
  int out_cap = 0;
  for (;;) {
    pthread_mutex_lock(&p->lock);
    while (!p->quit && p->gen == gen && p->adone) pthread_cond_wait(&p->cond, &p->lock);
    if (p->quit) { pthread_mutex_unlock(&p->lock); break; }
    if (p->gen != gen) {
      gen = p->gen;
      target = p->seek_to;
      pthread_mutex_unlock(&p->lock);
      dec_seek(&p->adec, target);
      swr_convert(p->swr, NULL, 0, NULL, 0);
      swr_init(p->swr);
      continue;
    }
    pthread_mutex_unlock(&p->lock);

    int code = dec_next(&p->adec);
    if (code < 0) {
      pthread_mutex_lock(&p->lock);
      if (p->gen == gen) { p->adone = 1; pthread_cond_broadcast(&p->cond); }
      pthread_mutex_unlock(&p->lock);
      continue;
    }
    AVFrame *f = p->adec.frame;
    double pts = dec_pts(&p->adec);
    int want = swr_get_out_samples(p->swr, f->nb_samples);
    if (want > out_cap) {
      float *grown = realloc(out, (size_t)want * CHANNELS * sizeof(float));
      if (!grown) continue;
      out = grown;
      out_cap = want;
    }
    uint8_t *planes[1] = {(uint8_t *)out};
    int n = swr_convert(p->swr, planes, want, (const uint8_t **)f->extended_data, f->nb_samples);
    if (n <= 0) continue;
    if (isnan(pts)) pts = target;
    int skip = 0;
    if (pts < target) {
      skip = (int)((target - pts) * rate);
      if (skip >= n) continue;
      pts = target;
    }
    ring_push(p, gen, out + skip * CHANNELS, n - skip, pts);
  }
  free(out);
  return NULL;
}

static void on_process(void *data) {
  am_player *p = data;
  struct pw_buffer *b = pw_stream_dequeue_buffer(p->stream);
  if (!b) return;
  struct spa_buffer *buf = b->buffer;
  float *dst = buf->datas[0].data;
  if (!dst) { pw_stream_queue_buffer(p->stream, b); return; }
  const int stride = CHANNELS * sizeof(float);
  int n = buf->datas[0].maxsize / stride;
  if (b->requested && (int)b->requested < n) n = (int)b->requested;

  pthread_mutex_lock(&p->lock);
  int got = 0;
  if (p->playing) {
    got = n < p->an ? n : p->an;
    float v = p->volume;
    for (int i = 0; i < got; i++) {
      int at = (p->ar + i) % p->cap;
      dst[i * CHANNELS] = p->ring[at * CHANNELS] * v;
      dst[i * CHANNELS + 1] = p->ring[at * CHANNELS + 1] * v;
    }
    p->ar = (p->ar + got) % p->cap;
    p->an -= got;
    p->ring_pts += got / (double)p->info.sample_rate;
  }
  if (got > 0) {
    struct pw_time t;
    double delay = 0.0;
    if (pw_stream_get_time_n(p->stream, &t, sizeof t) == 0 && t.rate.denom > 0)
      delay = (double)t.delay * t.rate.num / t.rate.denom;
    p->a_pts = p->ring_pts;
    p->a_delay = delay + got / (double)p->info.sample_rate;
    p->a_wall = mono();
    p->a_valid = 1;
  } else if (p->playing && p->a_valid && p->adone && p->an == 0) {
    // The audio ran out: the wall clock goes on from where it stopped.
    p->base = p->a_pts;
    p->base_wall = mono();
    p->a_valid = 0;
  }
  pthread_cond_broadcast(&p->cond);
  pthread_mutex_unlock(&p->lock);

  memset(dst + got * CHANNELS, 0, (size_t)(n - got) * stride);
  buf->datas[0].chunk->offset = 0;
  buf->datas[0].chunk->stride = stride;
  buf->datas[0].chunk->size = n * stride;
  pw_stream_queue_buffer(p->stream, b);
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .process = on_process,
};

static pthread_once_t pw_once = PTHREAD_ONCE_INIT;
static void pw_setup(void) { pw_init(NULL, NULL); }

static int audio_connect(am_player *p) {
  pthread_once(&pw_once, pw_setup);
  p->loop = pw_thread_loop_new("asekii-media", NULL);
  if (!p->loop) { say(p->warning, "PipeWire: no thread loop"); return -1; }
  struct pw_properties *props = pw_properties_new(
      PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Movie",
      PW_KEY_APP_NAME, "asekii", NULL);
  pw_properties_setf(props, PW_KEY_NODE_LATENCY, "%d/%d", p->info.sample_rate / 50, p->info.sample_rate);
  p->stream = pw_stream_new_simple(pw_thread_loop_get_loop(p->loop), "asekii-media", props, &stream_events, p);
  if (!p->stream) {
    say(p->warning, "PipeWire: no stream (%s)", strerror(errno));
    pw_thread_loop_destroy(p->loop);
    p->loop = NULL;
    return -1;
  }
  uint8_t pod[1024];
  struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod, sizeof pod);
  struct spa_audio_info_raw raw = {
      .format = SPA_AUDIO_FORMAT_F32,
      .rate = (uint32_t)p->info.sample_rate,
      .channels = CHANNELS,
  };
  raw.position[0] = SPA_AUDIO_CHANNEL_FL;
  raw.position[1] = SPA_AUDIO_CHANNEL_FR;
  const struct spa_pod *params[1] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &raw)};
  int r = pw_stream_connect(p->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                            PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, 1);
  if (r < 0 || pw_thread_loop_start(p->loop) < 0) {
    say(p->warning, "PipeWire: cannot connect (%s)", strerror(r < 0 ? -r : errno));
    pw_stream_destroy(p->stream);
    pw_thread_loop_destroy(p->loop);
    p->stream = NULL;
    p->loop = NULL;
    return -1;
  }
  return 0;
}

static int audio_setup(am_player *p) {
  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  int rate = p->adec.codec->sample_rate;
  if (swr_alloc_set_opts2(&p->swr, &stereo, AV_SAMPLE_FMT_FLT, rate, &p->adec.codec->ch_layout,
                          p->adec.codec->sample_fmt, rate, 0, NULL) < 0 || swr_init(p->swr) < 0) {
    say(p->warning, "audio: no conversion from %s", av_get_sample_fmt_name(p->adec.codec->sample_fmt));
    return -1;
  }
  p->cap = rate / 2;
  p->ring = malloc((size_t)p->cap * CHANNELS * sizeof(float));
  if (!p->ring) { say(p->warning, "out of memory"); return -1; }
  return audio_connect(p);
}

API void am_player_close(am_player *p);

// Opens *path*; *audio* 0 leaves the sound out, *hw* 0 keeps decoding on
// the CPU. NULL and *err* on failure.
API am_player *am_player_open(const char *path, int audio, int hw, char *err) {
  am_player *p = calloc(1, sizeof *p);
  if (!p) { say(err, "out of memory"); return NULL; }
  pthread_mutex_init(&p->lock, NULL);
  pthread_cond_init(&p->cond, NULL);
  p->volume = 1.0f;
  p->need_first = 1;

  int v = dec_open(&p->vdec, path, AVMEDIA_TYPE_VIDEO, hw ? SLOTS + HELD + 2 : 0, err);
  if (v < 0 && v != AVERROR_STREAM_NOT_FOUND) { am_player_close(p); return NULL; }
  int a = audio ? dec_open(&p->adec, path, AVMEDIA_TYPE_AUDIO, 0, err) : AVERROR_STREAM_NOT_FOUND;
  if (a < 0 && a != AVERROR_STREAM_NOT_FOUND) { am_player_close(p); return NULL; }
  if (v < 0 && a < 0) { say(err, "%s: no video or audio in it", path); am_player_close(p); return NULL; }
  fill_info(&p->info, &p->vdec, &p->adec);

  if (p->info.has_video) {
    size_t size = (size_t)p->info.width * p->info.height * 4;
    p->tmp = av_frame_alloc();
    if (!p->tmp) { say(err, "out of memory"); am_player_close(p); return NULL; }
    for (int i = 0; i < SLOTS; i++) {
      p->slots[i].pixels = malloc(size);
      p->slots[i].gpu = av_frame_alloc();
      if (!p->slots[i].pixels || !p->slots[i].gpu) { say(err, "out of memory"); am_player_close(p); return NULL; }
    }
    if (pthread_create(&p->vthread, NULL, video_main, p) != 0) { say(err, "no video thread"); am_player_close(p); return NULL; }
    p->vrunning = 1;
  }
  if (p->info.has_audio) {
    if (audio_setup(p) == 0) {
      p->audio_ok = 1;
      if (pthread_create(&p->athread, NULL, audio_main, p) == 0) p->arunning = 1;
      else { p->audio_ok = 0; say(p->warning, "no audio thread"); }
    }
  }
  if (!p->audio_ok) p->adone = 1;
  p->base_wall = mono();
  return p;
}

API void am_player_info(am_player *p, am_info *info) { *info = p->info; }
API int am_player_audio_ok(am_player *p) { return p->audio_ok; }
API int am_player_hardware(am_player *p) { return p->vdec.hw; }
API const char *am_player_warning(am_player *p) { return p->warning; }

API double am_player_clock(am_player *p) {
  pthread_mutex_lock(&p->lock);
  double t = clock_locked(p);
  pthread_mutex_unlock(&p->lock);
  return t;
}

API void am_player_play(am_player *p, int play) {
  pthread_mutex_lock(&p->lock);
  if (!play == !p->playing) { pthread_mutex_unlock(&p->lock); return; }
  if (play) {
    p->base_wall = mono();
  } else {
    p->base = clock_locked(p);
  }
  p->playing = play;
  p->a_valid = 0;
  pthread_mutex_unlock(&p->lock);
}

API void am_player_seek(am_player *p, double t) {
  if (t < 0) t = 0;
  pthread_mutex_lock(&p->lock);
  p->gen++;
  p->seek_to = t;
  p->vhead = p->vcount = p->vdone = 0;
  p->need_first = 1;
  p->ar = p->an = 0;
  p->ring_timed = 0;
  p->adone = !p->audio_ok;
  p->base = t;
  p->base_wall = mono();
  p->a_valid = 0;
  pthread_cond_broadcast(&p->cond);
  pthread_mutex_unlock(&p->lock);
}

API void am_player_volume(am_player *p, float volume) {
  pthread_mutex_lock(&p->lock);
  p->volume = volume < 0 ? 0 : volume;
  pthread_mutex_unlock(&p->lock);
}

// The slot am_player_frame would copy at *t*, dropping frames it passed,
// or -1 when there is no new one.
static int due_locked(am_player *p, double t) {
  int dropped = 0;
  while (p->vcount >= 2 && p->slots[(p->vhead + 1) % SLOTS].pts <= t) {
    p->vhead = (p->vhead + 1) % SLOTS;
    p->vcount--;
    dropped = 1;
  }
  if (dropped) pthread_cond_broadcast(&p->cond);
  if (p->vcount < 1) return -1;
  slot_t *s = &p->slots[p->vhead];
  return s->serial != p->shown && (s->pts <= t || p->need_first) ? p->vhead : -1;
}

// 1 when am_player_frame at *t* would copy a frame.
API int am_player_due(am_player *p, double t) {
  pthread_mutex_lock(&p->lock);
  int due = due_locked(p, t) >= 0;
  pthread_mutex_unlock(&p->lock);
  return due;
}

// Hands out the newest frame due at *t* when it was not handed out yet,
// with its time in *pts*: 1 after copying it into *dst* (width * height *
// 4 bytes), 2 after describing it in *buf* (the descriptors stay open
// until HELD more frames went out), 0 without a new frame.
API int am_player_frame(am_player *p, double t, uint8_t *dst, am_dmabuf *buf, double *pts) {
  pthread_mutex_lock(&p->lock);
  int i = due_locked(p, t);
  int kind = 0;
  if (i >= 0) {
    slot_t *s = &p->slots[i];
    if (s->gpu->buf[0]) {
      if (p->nheld == HELD) {
        av_frame_free(&p->held[0]);
        memmove(p->held, p->held + 1, (HELD - 1) * sizeof *p->held);
        p->nheld--;
      }
      AVFrame *f = av_frame_clone(s->gpu);
      if (f && describe(f, buf) == 0) {
        p->held[p->nheld++] = f;
        kind = 2;
      } else {
        av_frame_free(&f);
      }
    } else {
      memcpy(dst, s->pixels, (size_t)p->info.width * p->info.height * 4);
      kind = 1;
    }
    p->shown = s->serial;
    p->need_first = 0;
    *pts = s->pts;
  }
  pthread_mutex_unlock(&p->lock);
  return kind;
}

// 1 once every frame and sample was decoded and the last ones were
// handed out.
API int am_player_ended(am_player *p) {
  pthread_mutex_lock(&p->lock);
  int video = !p->info.has_video ||
              (p->vdone && (p->vcount == 0 || (p->vcount == 1 && p->slots[p->vhead].serial == p->shown)));
  int audio = p->adone && p->an == 0;
  int ended = video && audio;
  pthread_mutex_unlock(&p->lock);
  return ended;
}

API void am_player_close(am_player *p) {
  if (!p) return;
  if (p->loop) pw_thread_loop_stop(p->loop);
  pthread_mutex_lock(&p->lock);
  p->quit = 1;
  pthread_cond_broadcast(&p->cond);
  pthread_mutex_unlock(&p->lock);
  if (p->vrunning) pthread_join(p->vthread, NULL);
  if (p->arunning) pthread_join(p->athread, NULL);
  if (p->stream) pw_stream_destroy(p->stream);
  if (p->loop) pw_thread_loop_destroy(p->loop);
  for (int i = 0; i < SLOTS; i++) {
    free(p->slots[i].pixels);
    av_frame_free(&p->slots[i].gpu);
  }
  for (int i = 0; i < p->nheld; i++) av_frame_free(&p->held[i]);
  av_frame_free(&p->tmp);
  free(p->ring);
  swr_free(&p->swr);
  sws_freeContext(p->sws);
  dec_close(&p->vdec);
  dec_close(&p->adec);
  pthread_cond_destroy(&p->cond);
  pthread_mutex_destroy(&p->lock);
  free(p);
}
