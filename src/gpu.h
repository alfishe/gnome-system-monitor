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
};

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
virtual GpuSample   sample () = 0;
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
};

/* Supported GPUs of this machine that can be queried, probed once. */
const std::vector<std::unique_ptr<GpuDevice> >&gpu_devices ();

/* Whether any GPU reports per-process use (only NVIDIA for now). */
bool                                           gpu_has_process_stats ();

/* Per-process use of all GPUs, since the previous call for the load. */
GpuProcessMap                                  gpu_process_stats ();

#endif /* _GSM_GPU_H_ */
