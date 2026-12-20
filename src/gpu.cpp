#include <config.h>

#include "gpu.h"

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <glib/gi18n.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

/* Reads a small sysfs/proc file; empty if it can't be read. */
static std::string
read_file (const std::string&path)
{
  char buf[256];
  int fd = open (path.c_str (), O_RDONLY | O_CLOEXEC);

  if (fd < 0)
    return {}
  ;

  ssize_t n = read (fd, buf, sizeof buf - 1);
  close (fd);
  if (n <= 0)
    return {}
  ;

  buf[n] = '\0';
  g_strchomp (buf);
  return buf;
}

static bool
read_u64 (const std::string&path,
          guint64          *value)
{
  std::string s = read_file (path);

  if (s.empty ())
    return false;

  *value = g_ascii_strtoull (s.c_str (), NULL, 0);
  return true;
}

/* sysfs path of the PCI device, e.g. /sys/bus/pci/devices/0000:03:00.0 */
static bool
runtime_suspended (const std::string&pci_path)
{
  return read_file (pci_path + "/power/runtime_status") == "suspended";
}


/* NVIDIA, through NVML */

namespace {
typedef void *nvmlDevice_t;
struct nvmlUtilization_t
{
  unsigned gpu, memory;
};
struct nvmlMemory_t
{
  unsigned long long total, free, used;
};
struct nvmlFanSpeedInfo_t
{
  unsigned version, fan, speed;
};
struct nvmlProcessInfo_t
{
  unsigned pid;
  unsigned long long usedGpuMemory;
  unsigned gpuInstanceId, computeInstanceId;
};
struct nvmlProcessUtilizationSample_t
{
  unsigned pid;
  unsigned long long timeStamp;
  unsigned smUtil, memUtil, encUtil, decUtil;
};
enum
{
  NVML_SUCCESS = 0, NVML_ERROR_NOT_FOUND = 6, NVML_ERROR_INSUFFICIENT_SIZE = 7
};
enum
{
  NVML_TEMPERATURE_GPU = 0
};
const unsigned long long NVML_VALUE_NOT_AVAILABLE = ~0ULL;
typedef int (*ProcessListFunc) (nvmlDevice_t,
                                unsigned *,
                                nvmlProcessInfo_t *);

struct Nvml
{
  bool loaded = false;
  int (*DeviceGetHandleByPciBusId) (const char *,
                                    nvmlDevice_t *);
  int (*DeviceGetName) (nvmlDevice_t,
                        char *,
                        unsigned);
  int (*DeviceGetUtilizationRates) (nvmlDevice_t,
                                    nvmlUtilization_t *);
  int (*DeviceGetMemoryInfo) (nvmlDevice_t,
                              nvmlMemory_t *);
  int (*DeviceGetPowerUsage) (nvmlDevice_t,
                              unsigned *);
  int (*DeviceGetTemperature) (nvmlDevice_t,
                               int,
                               unsigned *);
  // optional
  int (*DeviceGetEncoderUtilization) (nvmlDevice_t,
                                      unsigned *,
                                      unsigned *);
  int (*DeviceGetDecoderUtilization) (nvmlDevice_t,
                                      unsigned *,
                                      unsigned *);
  int (*DeviceGetFanSpeed) (nvmlDevice_t,
                            unsigned *);
  int (*DeviceGetFanSpeedRPM) (nvmlDevice_t,
                               nvmlFanSpeedInfo_t *);   // driver 565+
  ProcessListFunc DeviceGetGraphicsRunningProcesses;
  ProcessListFunc DeviceGetComputeRunningProcesses;
  int (*DeviceGetProcessUtilization) (nvmlDevice_t,
                                      nvmlProcessUtilizationSample_t *,
                                      unsigned *,
                                      unsigned long long);

  /* Loads and initializes NVML on first use; false if unavailable. */
  bool
  load ()
  {
    static bool tried = false;

    if (tried)
      return loaded;
    tried = true;

    void *lib = dlopen ("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
      return false;

    auto init = (int (*)(void))dlsym (lib, "nvmlInit_v2");
    DeviceGetHandleByPciBusId = (decltype (DeviceGetHandleByPciBusId))dlsym (lib, "nvmlDeviceGetHandleByPciBusId_v2");
    DeviceGetName = (decltype (DeviceGetName))dlsym (lib, "nvmlDeviceGetName");
    DeviceGetUtilizationRates = (decltype (DeviceGetUtilizationRates))dlsym (lib, "nvmlDeviceGetUtilizationRates");
    DeviceGetMemoryInfo = (decltype (DeviceGetMemoryInfo))dlsym (lib, "nvmlDeviceGetMemoryInfo");
    DeviceGetPowerUsage = (decltype (DeviceGetPowerUsage))dlsym (lib, "nvmlDeviceGetPowerUsage");
    DeviceGetTemperature = (decltype (DeviceGetTemperature))dlsym (lib, "nvmlDeviceGetTemperature");
    DeviceGetFanSpeed = (decltype (DeviceGetFanSpeed))dlsym (lib, "nvmlDeviceGetFanSpeed");
    DeviceGetFanSpeedRPM = (decltype (DeviceGetFanSpeedRPM))dlsym (lib, "nvmlDeviceGetFanSpeedRPM");
    DeviceGetEncoderUtilization = (decltype (DeviceGetEncoderUtilization))dlsym (lib, "nvmlDeviceGetEncoderUtilization");
    DeviceGetDecoderUtilization = (decltype (DeviceGetDecoderUtilization))dlsym (lib, "nvmlDeviceGetDecoderUtilization");
    // the v2 and v3 entry points take the same struct
    for (const char *sym : { "nvmlDeviceGetGraphicsRunningProcesses_v3", "nvmlDeviceGetGraphicsRunningProcesses_v2" })
      if (!DeviceGetGraphicsRunningProcesses)
        DeviceGetGraphicsRunningProcesses = (ProcessListFunc)dlsym (lib, sym);
    for (const char *sym : { "nvmlDeviceGetComputeRunningProcesses_v3", "nvmlDeviceGetComputeRunningProcesses_v2" })
      if (!DeviceGetComputeRunningProcesses)
        DeviceGetComputeRunningProcesses = (ProcessListFunc)dlsym (lib, sym);
    DeviceGetProcessUtilization = (decltype (DeviceGetProcessUtilization))dlsym (lib, "nvmlDeviceGetProcessUtilization");

    if (!init || !DeviceGetHandleByPciBusId || !DeviceGetName || !DeviceGetUtilizationRates
        || !DeviceGetMemoryInfo || !DeviceGetPowerUsage || !DeviceGetTemperature || init () != NVML_SUCCESS)
      {
        dlclose (lib);
        return false;
      }

    loaded = true;
    return true;
  }
};

Nvml nvml;

class NvidiaGpu: public GpuDevice
{
std::string pci_path;
std::string bus_id;
std::string device_name;
nvmlDevice_t device = nullptr;
// newest per-process utilization sample seen, so each call only
// returns the samples taken since the previous one
unsigned long long last_utilization_sample = 0;
std::vector<nvmlProcessInfo_t> processes;
std::vector<nvmlProcessUtilizationSample_t> samples;

/* Gets the NVML handle on first use; false if the GPU can't be queried
   * now (NVML calls would wake a runtime-suspended GPU). */
bool
ensure_device ()
{
  if (runtime_suspended (pci_path))
    return false;

  if (device)
    return true;

  if (!nvml.load () || nvml.DeviceGetHandleByPciBusId (bus_id.c_str (), &device) != NVML_SUCCESS)
    {
      device = nullptr;
      return false;
    }

  char buf[96];
  if (nvml.DeviceGetName (device, buf, sizeof buf) == NVML_SUCCESS)
    device_name = buf;
  return true;
}

void
add_process_memory (ProcessListFunc func,
                    GpuProcessMap&  stats)
{
  if (!func)
    return;

  unsigned count = processes.size ();
  int rc = func (device, &count, processes.data ());
  if (rc == NVML_ERROR_INSUFFICIENT_SIZE)
    {
      processes.resize (count + 8);
      count = processes.size ();
      rc = func (device, &count, processes.data ());
    }
  if (rc != NVML_SUCCESS)
    return;

  for (unsigned i = 0; i < count; i++)
    {
      unsigned long long used = processes[i].usedGpuMemory;
      if (used == NVML_VALUE_NOT_AVAILABLE)
        continue;
      // a process with both a graphics and a compute context is listed
      // twice with the same usage
      auto&memory = stats[processes[i].pid].memory;
      memory = MAX (memory, used);
    }
}

public:
NvidiaGpu (const std::string&pci_path,
           const std::string&bus_id)
  : pci_path (pci_path), bus_id (bus_id), device_name (_("NVIDIA GPU"))
{
}

/* The kernel driver may be bound to a GPU it can't drive (e.g. a GPU which
   * needs NVIDIA's open kernel modules), and NVML may be missing or not match
   * the kernel module. A runtime-suspended GPU is not woken up to find out. */
bool
usable () override
{
  if (runtime_suspended (pci_path))
    return true;

  nvmlUtilization_t util;
  nvmlMemory_t mem;
  return ensure_device ()
         && (nvml.DeviceGetUtilizationRates (device, &util) == NVML_SUCCESS
             || nvml.DeviceGetMemoryInfo (device, &mem) == NVML_SUCCESS);
}

std::string
name () override
{
  return device_name;
}

GpuSample
sample (bool details) override
{
  GpuSample s;

  if (!ensure_device ())
    {
      s.suspended = runtime_suspended (pci_path);
      return s;
    }

  nvmlUtilization_t util;
  if (nvml.DeviceGetUtilizationRates (device, &util) == NVML_SUCCESS)
    {
      s.load = util.gpu / 100.0;
      s.memory_bus = util.memory / 100.0;
    }

  unsigned percentage, period;
  if (nvml.DeviceGetEncoderUtilization && nvml.DeviceGetEncoderUtilization (device, &percentage, &period) == NVML_SUCCESS)
    s.encoder = percentage / 100.0;
  if (nvml.DeviceGetDecoderUtilization && nvml.DeviceGetDecoderUtilization (device, &percentage, &period) == NVML_SUCCESS)
    s.decoder = percentage / 100.0;

  nvmlMemory_t mem;
  if (nvml.DeviceGetMemoryInfo (device, &mem) == NVML_SUCCESS)
    {
      s.vram_used = mem.used;
      s.vram_total = mem.total;
    }

  // NVML's power and fan queries are its slowest by far (each a round trip
  // through the driver to the GPU's firmware), and they are only shown as text
  if (!details)
    return s;

  unsigned milliwatts;
  if (nvml.DeviceGetPowerUsage (device, &milliwatts) == NVML_SUCCESS)
    s.power = milliwatts / 1000.0;

  unsigned celsius;
  if (nvml.DeviceGetTemperature (device, NVML_TEMPERATURE_GPU, &celsius) == NVML_SUCCESS)
    s.temperature = celsius;

  // fails on passively cooled and most laptop GPUs
  unsigned percent;
  if (nvml.DeviceGetFanSpeed && nvml.DeviceGetFanSpeed (device, &percent) == NVML_SUCCESS)
    s.fan_percent = percent;

  // the first fan; NVML's version field is the struct size and version 1
  nvmlFanSpeedInfo_t fan = { sizeof (nvmlFanSpeedInfo_t) | 1u << 24, 0, 0 };
  if (nvml.DeviceGetFanSpeedRPM && nvml.DeviceGetFanSpeedRPM (device, &fan) == NVML_SUCCESS)
    s.fan_rpm = fan.speed;

  return s;
}

bool
has_process_stats () const override
{
  return true;
}

void
add_process_stats (GpuProcessMap&stats) override
{
  if (!ensure_device ())
    return;

  add_process_memory (nvml.DeviceGetGraphicsRunningProcesses, stats);
  add_process_memory (nvml.DeviceGetComputeRunningProcesses, stats);

  if (!nvml.DeviceGetProcessUtilization)
    return;

  if (samples.empty ())
    samples.resize (64);

  unsigned count = samples.size ();
  int rc = nvml.DeviceGetProcessUtilization (device, samples.data (), &count, last_utilization_sample);
  if (rc == NVML_ERROR_INSUFFICIENT_SIZE)
    {
      samples.resize (count + 16);
      count = samples.size ();
      rc = nvml.DeviceGetProcessUtilization (device, samples.data (), &count, last_utilization_sample);
    }
  if (rc != NVML_SUCCESS)     // NVML_ERROR_NOT_FOUND: no samples since the last call
    return;

  // The driver samples each process' utilization a few times per second;
  // average them per process. Like other system monitors, a process' load
  // is that of its busiest engine.
  std::unordered_map<pid_t, std::pair<double, unsigned> > sums;
  for (unsigned i = 0; i < count; i++)
    {
      const auto&u = samples[i];
      auto&sum = sums[u.pid];
      sum.first += MAX (u.smUtil, MAX (u.encUtil, u.decUtil));
      sum.second++;
      last_utilization_sample = MAX (last_utilization_sample, u.timeStamp);
    }
  for (const auto&i : sums)
    stats[i.first].load += MIN (100.0, i.second.first / i.second.second);
}
};


/* AMD, through amdgpu's sysfs attributes */

class AmdGpu: public GpuDevice
{
std::string pci_path;
std::string power_path;
std::string temperature_path;
std::string fan_rpm_path;
std::string fan_pwm_path;
std::string device_name;

public:
AmdGpu (const std::string&pci_path)
  : pci_path (pci_path)
{
  device_name = read_file (pci_path + "/product_name");
  if (device_name.empty ())
    device_name = _("AMD GPU");

  // average power (newer kernels report the current draw as power1_input)
  std::string hwmon = pci_path + "/hwmon";
  if (DIR *dir = opendir (hwmon.c_str ()))
    {
      while (struct dirent *e = readdir (dir))
        {
          if (strncmp (e->d_name, "hwmon", 5) != 0)
            continue;
          for (const char *file : { "/power1_average", "/power1_input" })
            {
              std::string path = hwmon + "/" + e->d_name + file;
              if (power_path.empty () && access (path.c_str (), R_OK) == 0)
                power_path = path;
            }
          // temp1 is the "edge" sensor
          std::string path = hwmon + "/" + e->d_name + "/temp1_input";
          if (temperature_path.empty () && access (path.c_str (), R_OK) == 0)
            temperature_path = path;
          path = hwmon + "/" + e->d_name + "/fan1_input";
          if (fan_rpm_path.empty () && access (path.c_str (), R_OK) == 0)
            fan_rpm_path = path;
          path = hwmon + "/" + e->d_name + "/pwm1";
          if (fan_pwm_path.empty () && access (path.c_str (), R_OK) == 0)
            fan_pwm_path = path;
        }
      closedir (dir);
    }
}

bool
usable () override
{
  guint64 value;

  return runtime_suspended (pci_path)
         || read_u64 (pci_path + "/gpu_busy_percent", &value);
}

std::string
name () override
{
  return device_name;
}

GpuSample
sample (bool details) override
{
  GpuSample s;

  // reading the attributes resumes a runtime-suspended GPU
  if (runtime_suspended (pci_path))
    {
      s.suspended = true;
      return s;
    }

  guint64 value;
  if (read_u64 (pci_path + "/gpu_busy_percent", &value))
    s.load = value / 100.0;
  if (read_u64 (pci_path + "/mem_busy_percent", &value))
    s.memory_bus = value / 100.0;

  read_u64 (pci_path + "/mem_info_vram_used", &s.vram_used);
  read_u64 (pci_path + "/mem_info_vram_total", &s.vram_total);

  if (!details)
    return s;

  if (!power_path.empty () && read_u64 (power_path, &value))
    s.power = value / 1e6;      // microwatts

  if (!temperature_path.empty () && read_u64 (temperature_path, &value))
    s.temperature = value / 1000.0;     // millidegrees

  if (!fan_rpm_path.empty () && read_u64 (fan_rpm_path, &value))
    s.fan_rpm = value;

  if (!fan_pwm_path.empty () && read_u64 (fan_pwm_path, &value))
    s.fan_percent = (value * 100 + 127) / 255;  // PWM duty, 0..255

  return s;
}
};

}

/* DRM clients' use, from /proc/<pid>/fdinfo (see gpu.h) */

/* "123 ns", "4096 KiB" or "12" as a number of the base unit */
static guint64
parse_value (const char *s)
{
  char *end;
  guint64 v = g_ascii_strtoull (s, &end, 10);

  while (*end == ' ' || *end == '\t')
    end++;
  if (g_str_has_prefix (end, "KiB"))
    v <<= 10;
  else if (g_str_has_prefix (end, "MiB"))
    v <<= 20;
  else if (g_str_has_prefix (end, "GiB"))
    v <<= 30;
  return v;
}

static int
engine_of (const char *name)
{
  // i915: render, copy, video, video-enhance, compute; xe: rcs, bcs, vcs, vecs, ccs
  if (!strcmp (name, "render") || !strcmp (name, "compute") || !strcmp (name, "rcs") || !strcmp (name, "ccs"))
    return DRM_ENGINE_3D;
  if (!strcmp (name, "video") || !strcmp (name, "vcs"))
    return DRM_ENGINE_VIDEO;
  if (!strcmp (name, "copy") || !strcmp (name, "bcs"))
    return DRM_ENGINE_COPY;
  return -1;
}

bool
drm_fdinfo_parse (const char   *text,
                  DrmClientUse *use)
{
  bool has_id = false;
  gchar **lines = g_strsplit (text, "\n", -1);

  for (gchar **l = lines; *l; l++)
    {
      char *colon = strchr (*l, ':');
      if (!colon)
        continue;
      *colon = '\0';
      const char *key = *l, *value = colon + 1;
      int e;
      if (!strcmp (key, "drm-client-id"))
        use->client_id = g_ascii_strtoull (value, NULL, 10), has_id = true;
      else if (g_str_has_prefix (key, "drm-engine-capacity-"))
        {
          if (engine_of (key + 20) == DRM_ENGINE_VIDEO)
            use->video_engines = MAX (use->video_engines, (unsigned) g_ascii_strtoull (value, NULL, 10));
        }
      else if (g_str_has_prefix (key, "drm-engine-") && (e = engine_of (key + 11)) >= 0)
        use->busy[e] += parse_value (value);
      else if (g_str_has_prefix (key, "drm-cycles-") && (e = engine_of (key + 11)) >= 0)
        use->busy[e] += parse_value (value);
      else if (g_str_has_prefix (key, "drm-total-cycles-") && (e = engine_of (key + 17)) >= 0)
        use->total[e] = MAX (use->total[e], parse_value (value));
      else if (g_str_has_prefix (key, "drm-resident-"))
        use->memory += parse_value (value);
    }
  g_strfreev (lines);
  return has_id;
}

double
drm_engine_busy (const DrmClientUse&now,
                 const DrmClientUse&before,
                 int                 engine,
                 gint64              elapsed)
{
  if (now.busy[engine] < before.busy[engine] || elapsed <= 0)
    return -1;
  if (now.total[engine])        // xe: cycles of the GPU's clock
    return now.total[engine] > before.total[engine]
           ? (double) (now.busy[engine] - before.busy[engine]) / (now.total[engine] - before.total[engine])
           : 0;
  return (now.busy[engine] - before.busy[engine]) / (elapsed * 1000.0);
}

namespace {

/* Intel (i915 and xe drivers). There is no load attribute in sysfs, and
 * the engine counters of i915's perf PMU need CAP_PERFMON. Each DRM client
 * (an open /dev/dri file) reports its own engine time in
 * /proc/<pid>/fdinfo, though: summed over the clients that is the GPU's
 * load, and per process it gives the Processes tab columns. Only the
 * processes whose descriptors may be read (the user's own) are seen; the
 * desktop's compositor and apps are among them. Which descriptors are DRM
 * clients is found by a full scan of /proc every few seconds (~5 ms with
 * 2500 descriptors); a sample reads only those clients' fdinfo.
 * Encoding and decoding run on the same video engines, shown as one
 * "Video" value. The clock is in sysfs; an integrated GPU has no memory,
 * temperature or power of its own that a user may read. */

class IntelGpu: public GpuDevice
{
struct Client: DrmClientUse
{
  pid_t pid;
};

/* clients by id, with their counters at the previous sample or query */
typedef std::unordered_map<guint64, Client> Clients;

std::string pci_path;
std::string address;
std::string freq_path;
std::string device_name;
std::string model;
unsigned video_engines = 1;      /* how many there are (a client says) */

std::vector<std::pair<pid_t, std::string> > fdinfo;     /* the clients' fdinfo files */
gint64 scanned = 0;
Clients sample_prev;
gint64 sample_time = 0;
Clients process_prev;
gint64 process_time = 0;

/* Finds the descriptors of all readable processes that are DRM files of
 * this GPU. */
void
scan ()
{
  fdinfo.clear ();
  DIR *proc = opendir ("/proc");
  if (!proc)
    return;

  while (struct dirent *p = readdir (proc))
    {
      if (!g_ascii_isdigit (p->d_name[0]))
        continue;
      std::string fd_dir = std::string ("/proc/") + p->d_name + "/fd";
      DIR *fds = opendir (fd_dir.c_str ());
      if (!fds)
        continue;           // another user's process, or gone
      while (struct dirent *f = readdir (fds))
        {
          if (f->d_name[0] == '.')
            continue;
          char target[64];
          ssize_t n = readlinkat (dirfd (fds), f->d_name, target, sizeof target - 1);
          if (n <= 0)
            continue;
          target[n] = '\0';
          if (strncmp (target, "/dev/dri/", 9) != 0)
            continue;
          std::string info = std::string ("/proc/") + p->d_name + "/fdinfo/" + f->d_name;
          gchar *text = NULL;
          if (g_file_get_contents (info.c_str (), &text, NULL, NULL))
            {
              const char *pdev = strstr (text, "drm-pdev:");
              if (pdev && g_str_has_prefix (pdev + 9 + strspn (pdev + 9, " \t"), address.c_str ()))
                fdinfo.emplace_back (atoi (p->d_name), info);
              g_free (text);
            }
        }
      closedir (fds);
    }
  closedir (proc);
  scanned = g_get_monotonic_time ();
}

/* The current counters of each client of this GPU, by client id (a client
 * shared by several descriptors or processes is counted once). */
Clients
read_clients ()
{
  if (g_get_monotonic_time () - scanned > 5 * G_TIME_SPAN_SECOND)
    scan ();

  Clients clients;
  for (const auto&[pid, path] : fdinfo)
    {
      gchar *text = NULL;
      if (!g_file_get_contents (path.c_str (), &text, NULL, NULL))
        continue;               // closed since the scan

      Client c;
      c.pid = pid;
      bool ok = drm_fdinfo_parse (text, &c);
      g_free (text);
      if (ok)
        {
          video_engines = MAX (video_engines, c.video_engines);
          clients.emplace (c.client_id, c);
        }
    }
  return clients;
}

/* Busy fraction of engine class @e of client @id since @prev, or -1 if it
 * is new there. */
static double
busy (const Client&c,
      const Clients&prev,
      guint64 id,
      int e,
      gint64 elapsed)
{
  auto it = prev.find (id);

  return it == prev.end () ? -1 : drm_engine_busy (c, it->second, e, elapsed);
}

public:
IntelGpu (const std::string&pci_path,
          const std::string&address)
  : pci_path (pci_path),
    address (address)
{
  // the PCI database's name, as udev stored it: "TigerLake-H GT1 [UHD Graphics]"
  gchar *udev = NULL;
  if (g_file_get_contents (("/run/udev/data/+pci:" + address).c_str (), &udev, NULL, NULL))
    {
      const char *m = strstr (udev, "E:ID_MODEL_FROM_DATABASE=");
      if (m)
        model = std::string (m + 25, strcspn (m + 25, "\n"));
      g_free (udev);
    }
  if (model.empty ())
    model = _("Intel GPU");
  device_name = model;

  std::string drm = pci_path + "/drm";
  if (DIR *dir = opendir (drm.c_str ()))
    {
      while (struct dirent *e = readdir (dir))
        {
          if (strncmp (e->d_name, "card", 4) != 0)
            continue;
          for (const char *file : { "/gt/gt0/rps_act_freq_mhz", "/gt_act_freq_mhz" })
            {
              std::string path = drm + "/" + e->d_name + file;
              if (freq_path.empty () && access (path.c_str (), R_OK) == 0)
                freq_path = path;
            }
        }
      closedir (dir);
    }
  std::string xe_freq = pci_path + "/tile0/gt0/freq0/act_freq";
  if (freq_path.empty () && access (xe_freq.c_str (), R_OK) == 0)
    freq_path = xe_freq;
}

bool
usable () override
{
  scan ();
  return true;
}

std::string
name () override
{
  return device_name;
}

bool
video_engines_shared () const override
{
  return true;
}

GpuSample
sample (bool) override
{
  GpuSample s;
  gint64 now = g_get_monotonic_time ();
  Clients clients = read_clients ();
  double load[N_DRM_ENGINES] = {};

  for (const auto&[id, c] : clients)
    for (int e = 0; e < N_DRM_ENGINES; e++)
      {
        double b = busy (c, sample_prev, id, e, now - sample_time);
        if (b > 0)
          load[e] += b;
      }
  // nothing to compare the first sample with
  if (sample_time)
    {
      s.load = MIN (1.0, load[DRM_ENGINE_3D]);
      s.decoder = MIN (1.0, load[DRM_ENGINE_VIDEO] / video_engines);
    }
  sample_prev = std::move (clients);
  sample_time = now;

  // the clock, while the GPU is awake (0 in its sleep state)
  guint64 mhz;
  device_name = model;
  if (!freq_path.empty () && read_u64 (freq_path, &mhz) && mhz)
    {
      // Translators: GPU name and clock: Mali GPU, 600 MHz
      gchar *text = g_strdup_printf (_("%s, %u MHz"), model.c_str (), (unsigned) mhz);
      device_name = text;
      g_free (text);
    }
  return s;
}

bool
has_process_stats () const override
{
  return true;
}

void
add_process_stats (GpuProcessMap&stats) override
{
  gint64 now = g_get_monotonic_time ();
  Clients clients = read_clients ();
  std::unordered_map<pid_t, std::array<double, N_DRM_ENGINES> > loads;

  for (const auto&[id, c] : clients)
    {
      auto&l = loads[c.pid];
      for (int e = 0; e < N_DRM_ENGINES; e++)
        {
          double b = busy (c, process_prev, id, e, now - process_time);
          if (b > 0)
            l[e] += b;
        }
      stats[c.pid].memory += c.memory;
    }
  for (auto&[pid, l] : loads)
    {
      double busiest = MAX (l[DRM_ENGINE_3D], MAX (l[DRM_ENGINE_VIDEO] / video_engines, l[DRM_ENGINE_COPY]));
      stats[pid].load += MIN (1.0, busiest) * 100.0;
    }
  process_prev = std::move (clients);
  process_time = now;
}
};

/* Arm Mali on a system on chip (the panthor driver), through sysfs: the GPU's
 * devfreq load and clock, the memory controller's devfreq load and the
 * "gpu-thermal" zone (no fan: a board's PWM output says nothing about whether
 * one is connected, and there is no tachometer). Video is done by separate
 * blocks; on Rockchip their load is in /proc/mpp_service/load, filled once
 * load_interval has been set (by root). Memory is the system's, so there is
 * no video memory to show. Reading none of these wakes the GPU. */

class MaliGpu: public GpuDevice
{
std::string load_path;
std::string memory_load_path;
std::string temperature_path;
std::string device_name;

/* devfreq's "load@frequency": "38@600000000Hz" */
static bool
read_devfreq (const std::string&path,
              double           *load,
              guint64          *hz)
{
  std::string s = read_file (path);
  auto at = s.find ('@');

  if (at == std::string::npos)
    return false;

  *load = MIN (1.0, g_ascii_strtoull (s.c_str (), NULL, 10) / 100.0);
  if (hz)
    *hz = g_ascii_strtoull (s.c_str () + at + 1, NULL, 10);
  return true;
}

/* The mean utilization of the video blocks whose name holds @block, or -1. */
static double
video_load (const std::string&table,
            const char       *block)
{
  double sum = 0;
  int cores = 0;

  for (size_t pos = table.find (block); pos != std::string::npos; pos = table.find (block, pos + 1))
    {
      size_t end = table.find ('\n', pos);
      size_t value = table.find ("utilization:", pos);
      if (value == std::string::npos || value > end)
        continue;
      sum += g_ascii_strtod (table.c_str () + value + strlen ("utilization:"), NULL);
      cores++;
    }
  return cores ? MIN (1.0, sum / cores / 100.0) : -1;
}

public:
MaliGpu (const std::string&device_path,
         const std::string&devfreq_name)
  : load_path (device_path + "/devfreq/" + devfreq_name + "/load"),
    device_name (_("Mali GPU"))
{
  memory_load_path = "/sys/class/devfreq/dmc/load";

  if (DIR *dir = opendir ("/sys/class/thermal"))
    {
      while (struct dirent *e = readdir (dir))
        {
          std::string zone = std::string ("/sys/class/thermal/") + e->d_name;
          std::string type = read_file (zone + "/type");
          if (type == "gpu-thermal" || type == "gpu_thermal")
            temperature_path = zone + "/temp";
        }
      closedir (dir);
    }
}

bool
usable () override
{
  double load;

  return read_devfreq (load_path, &load, NULL);
}

/* with the clock of the last sample: the load means little without it */
std::string
name () override
{
  return device_name;
}

GpuSample
sample (bool details) override
{
  GpuSample s;
  guint64 value, hz = 0;
  double load;

  if (read_devfreq (load_path, &load, &hz))
    {
      s.load = load;
      // Translators: GPU name and clock: Mali GPU, 600 MHz
      gchar *text = g_strdup_printf (_("%s, %u MHz"), _("Mali GPU"), (unsigned) (hz / 1000000));
      device_name = text;
      g_free (text);
    }
  if (read_devfreq (memory_load_path, &load, NULL))
    s.memory_bus = load;

  // longer than read_file()'s buffer
  gchar *table = NULL;
  if (g_file_get_contents ("/proc/mpp_service/load", &table, NULL, NULL))
    {
      s.encoder = video_load (table, "rkvenc");
      s.decoder = MAX (video_load (table, "rkvdec"), video_load (table, "av1d"));
      g_free (table);
    }

  if (details && !temperature_path.empty () && read_u64 (temperature_path, &value))
    s.temperature = value / 1000.0;     // millidegrees

  return s;
}
};

/* Mali GPUs are platform devices, found by their DRM card. */
static void
probe_mali (std::vector<std::unique_ptr<GpuDevice> >&gpus)
{
  DIR *dir = opendir ("/sys/class/drm");

  if (!dir)
    return;

  while (struct dirent *e = readdir (dir))
    {
      // cardN, not the connectors (cardN-HDMI-A-1)
      if (strncmp (e->d_name, "card", 4) != 0 || strchr (e->d_name, '-'))
        continue;
      std::string device = std::string ("/sys/class/drm/") + e->d_name + "/device";

      char *driver_link = g_file_read_link ((device + "/driver").c_str (), NULL);
      if (!driver_link)
        continue;
      gchar *driver = g_path_get_basename (driver_link);
      bool mali = strcmp (driver, "panthor") == 0;
      g_free (driver);
      g_free (driver_link);
      if (!mali)
        continue;

      // its one devfreq device, named as the platform device
      DIR *devfreq = opendir ((device + "/devfreq").c_str ());
      if (!devfreq)
        continue;
      while (struct dirent *f = readdir (devfreq))
        {
          if (f->d_name[0] == '.')
            continue;
          std::unique_ptr<GpuDevice> gpu (new MaliGpu (device, f->d_name));
          if (gpu->usable ())
            gpus.push_back (std::move (gpu));
          break;
        }
      closedir (devfreq);
    }
  closedir (dir);
}
}


static std::vector<std::unique_ptr<GpuDevice> >
probe_gpus ()
{
  std::vector<std::unique_ptr<GpuDevice> > gpus;
  const std::string base = "/sys/bus/pci/devices";
  std::vector<std::string> addresses;

  if (DIR *dir = opendir (base.c_str ()))
    {
      while (struct dirent *e = readdir (dir))
        {
          if (e->d_name[0] != '.')
            addresses.push_back (e->d_name);
        }
      closedir (dir);
    }
  std::sort (addresses.begin (), addresses.end ());

  for (const auto&address : addresses)
    {
      std::string path = base + "/" + address;

      // PCI class 0x03xxxx: display controller
      if (read_file (path + "/class").rfind ("0x03", 0) != 0)
        continue;

      char *driver_link = g_file_read_link ((path + "/driver").c_str (), NULL);
      if (!driver_link)
        continue;
      gchar *driver_name = g_path_get_basename (driver_link);
      std::string driver = driver_name;
      g_free (driver_name);
      g_free (driver_link);

      std::unique_ptr<GpuDevice> gpu;
      if (driver == "nvidia")
        gpu.reset (new NvidiaGpu (path, address));
      else if (driver == "amdgpu")
        gpu.reset (new AmdGpu (path));
      else if (driver == "i915" || driver == "xe")
        gpu.reset (new IntelGpu (path, address));

      if (gpu && gpu->usable ())
        gpus.push_back (std::move (gpu));
    }

  probe_mali (gpus);
  return gpus;
}

const std::vector<std::unique_ptr<GpuDevice> >&
gpu_devices ()
{
  static auto gpus = probe_gpus ();

  return gpus;
}

bool
gpu_has_process_stats ()
{
  for (const auto&gpu : gpu_devices ())
    if (gpu->has_process_stats ())
      return true;
  return false;
}

GpuProcessMap
gpu_process_stats ()
{
  GpuProcessMap stats;

  for (const auto&gpu : gpu_devices ())
    gpu->add_process_stats (stats);
  return stats;
}
