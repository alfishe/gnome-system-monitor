#ifndef _GSM_GPU_H_
#define _GSM_GPU_H_

#include <glib.h>

#include <sys/types.h>

#include <memory>
#include <unordered_map>
#include <string>
#include <vector>

/* GPU telemetry for the Resources tab.
 *
 * GPUs are found through sysfs (PCI display controllers bound to a
 * supported driver), so no GPU is touched just to find out whether
 * there is one:
 *  - nvidia: NVML (libnvidia-ml.so.1, the library nvidia-smi is built
 *    on), loaded with dlopen() on first use; a sample is a few direct
 *    library calls, no process is spawned.
 *  - amdgpu: plain sysfs attributes.
 *  - i915, xe (Intel): each DRM client's engine time and memory from
 *    /proc/<pid>/fdinfo (of the processes the user may inspect), and the
 *    clock, sleep state and throttle reasons from sysfs; an integrated
 *    GPU's temperature is the CPU package's (coretemp), it has no sensor
 *    of its own.
 *  - panthor (Arm Mali, a platform device): devfreq and thermal sysfs, and
 *    Rockchip's video block load from /proc.
 * A GPU whose PCI device is runtime-suspended (e.g. an idle laptop dGPU)
 * is not queried, as that would wake it up.
 * A GPU that can't be queried (driver failed to initialize it, no NVML)
 * is left out, so no empty section or columns are shown for it. */

struct GpuSample
{
  bool suspended = false;
  double load = -1;           /* 3D and compute, 0..1, < 0 if unknown */
  guint64 vram_used = 0;      /* bytes */
  guint64 vram_total = 0;     /* bytes, 0 if unknown */
  double encoder = -1;        /* video encoder, 0..1, < 0 if unknown */
  double decoder = -1;        /* video decoder, 0..1, < 0 if unknown */
  double memory_bus = -1;     /* memory controller, 0..1, < 0 if unknown */
  double power = -1;          /* watts, < 0 if unknown */
  double temperature = -1;    /* degrees Celsius, < 0 if unknown */
  int fan_percent = -1;       /* % of full speed, < 0 if unknown */
  int fan_rpm = -1;           /* < 0 if unknown */
  bool temperature_is_cpu = false;  /* the CPU package's (integrated GPU) */
  bool memory_shared = false; /* vram_used is system memory (integrated GPU) */
  double video_enhance = -1;  /* video processing engine (Intel), 0..1 */
  double clock_mhz = -1;      /* current core clock, 0 asleep, < 0 if unknown */
  double asleep = -1;         /* time in the sleep state (RC6), 0..1 */
  double clock_max_mhz = -1;  /* its current upper limit, < 0 if unknown */
  int throttle = -1;          /* GPU_THROTTLE_* flags, 0 none, < 0 if unknown */
};

/* Why a GPU runs below the clock it asks for. */
enum
{
  GPU_THROTTLE_POWER = 1 << 0,        /* a power limit */
  GPU_THROTTLE_THERMAL = 1 << 1,      /* temperature */
  GPU_THROTTLE_CURRENT = 1 << 2,      /* the voltage regulator's current limit */
  GPU_THROTTLE_OTHER = 1 << 3,
};

/* GPU_THROTTLE_* flags of NVML's clock event (throttle) reasons. */
int    gpu_nvml_throttle (unsigned long long reasons);

/* Per-process GPU use, summed over all GPUs. */
struct GpuProcessStats
{
  double load = 0;            /* % of one GPU, busiest engine (3D/compute, encode or decode) */
  guint64 memory = 0;         /* bytes of video memory */
};

typedef std::unordered_map<pid_t, GpuProcessStats> GpuProcessMap;

class GpuDevice
{
public:
virtual ~GpuDevice() = default;
/* whether telemetry can be read; checked once, when probing */
virtual bool        usable () = 0;
/* may change after the first successful sample (NVML loads lazily) */
virtual std::string name () = 0;
/* @details: also read the values only shown as text (power, temperature,
 * fans); false while the GPU's labels are hidden, as on the Processes tab,
 * where only the graph's history is kept up. */
virtual GpuSample   sample (bool details) = 0;
/* Adds this GPU's per-process use to @stats. */
virtual void
add_process_stats (GpuProcessMap&)
{
}
virtual bool
has_process_stats () const
{
  return false;
}
/* whether encoding and decoding run on the same engines (Intel): their
 * load is reported as the decoder's and shown as "Video" */
virtual bool
video_engines_shared () const
{
  return false;
}
};

/* One DRM client's use of a GPU as its /proc/<pid>/fdinfo entry tells it
 * (drivers that report it, e.g. i915 and xe). */
enum
{
  DRM_ENGINE_3D,              /* render and compute */
  DRM_ENGINE_VIDEO,           /* video encode and decode */
  DRM_ENGINE_COPY,
  DRM_ENGINE_VIDEO_ENHANCE,   /* video processing: scaling, colour conversion */
  N_DRM_ENGINES
};

struct DrmClientUse
{
  guint64 client_id = 0;
  guint64 busy[N_DRM_ENGINES] = {};   /* ns (i915) or GPU clock cycles (xe) */
  guint64 total[N_DRM_ENGINES] = {};  /* xe: the GPU clock's cycles then */
  guint64 memory = 0;                 /* bytes resident */
  unsigned video_engines = 1;         /* video engines the client may use */
  unsigned video_enhance_engines = 1;
  bool has_video_enhance = false;     /* the GPU has such engines */
};

/* Adds an fdinfo entry's counters to @use; false if it is no DRM client. */
bool   drm_fdinfo_parse (const char *text,
                         DrmClientUse *use);

/* Busy fraction (several engines of a class can each be busy) of @engine
 * between two readings @elapsed us apart, or -1 if the counter went back. */
double drm_engine_busy (const DrmClientUse&now,
                        const DrmClientUse&before,
                        int engine,
                        gint64 elapsed);

/* Supported GPUs of this machine that can be queried, probed once. */
const std::vector<std::unique_ptr<GpuDevice> >&gpu_devices ();

/* Whether any GPU reports per-process use (NVIDIA and Intel). */
bool                                           gpu_has_process_stats ();

/* Per-process use of all GPUs, since the previous call for the load. */
GpuProcessMap                                  gpu_process_stats ();

#endif /* _GSM_GPU_H_ */
