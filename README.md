# System Monitor 46.0 — optimized build for Ubuntu 24.04.5 LTS

This branch (`perf/graph-rendering`) is GNOME System Monitor **46.0**, the
version shipped in **Ubuntu 24.04.5 LTS** (package `46.0-1build1`), with
performance optimizations, leak fixes and a GPU monitor added on top. It builds
against the stock 24.04 stack (GTK 4.14.5, gtkmm 4.10, libadwaita 1.5,
libgtop 2.41) and is a drop-in replacement for the distribution package.

It is not meant for upstream: GNOME `main` (51.x) needs GTK ≥ 4.17.5 and
libadwaita ≥ 1.8, and has since rewritten many of the files touched here.

## Results

Measured on an 88-CPU machine (NVIDIA GTX 980 Ti, ~1100 processes), main-thread
CPU of the app with the same settings, stock 46.0 vs this branch:

| | Stock 46.0 | This branch |
|---|---|---|
| Resources tab: CPU | 20–25 % | **11.2–12 %** |
| Resources tab: frame rate | ~10 fps, steps visibly | **~20 fps, continuous scroll** (cap 30) |
| Resources tab: render cost per frame | 18–23 ms | **4.6–4.9 ms** |
| Processes tab: CPU | 4.1–9.2 % | **3.2–3.3 %** |
| Heap growth (100 ms update interval) | ~20 kB/s (~1.7 GB/day) | **0** |
| Child processes spawned (Resources tab) | 6 per second (`lsblk \| sed …`) | **0** |

## Graph rendering (Resources tab)

- **Cached layers.** Each graph renders its background (grid, labels) and its
  curves into cached surfaces; animation frames only move the curves layer.
  Before, all curves (88 antialiased Bézier curves for the CPU graph) were
  re-rasterized on every animation tick just to shift them by a fraction of a
  pixel (~41 % of the profile). Software GL (llvmpipe): 79–87 % → 15 % CPU.
- **Smooth scrolling.** Scrolling follows elapsed time instead of a 10-step
  counter, moves in whole device pixels, redraws only when the offset changes,
  and is capped at 30 fps.
- **Reused render nodes.** The same GSK nodes are appended every frame, so GTK
  only repaints the plot strips instead of the whole window
  (4.04 → 3.55 ms paint per frame).
- **One shared animation timer** instead of a frame-clock tick per graph:
  frame clock cycles 100 → 31 per second.
- **One shared sampling clock.** All graphs sample together and scroll in
  lockstep: 31 → 20 window repaints/s, 13.2 → 11.3 % CPU.
- **Cached layers are textures for the GPU renderers.** GL and Vulkan upload
  a texture once and only composite it afterwards, but rasterize and upload a
  cairo node again on every frame. The cairo renderer still gets cairo nodes,
  which it paints directly.
- **Cairo renderer only under software GL** (llvmpipe: remote and headless
  sessions, VMs), where it is several times cheaper than the GL renderer on
  llvmpipe. With a GPU, GTK chooses. An explicit `GSK_RENDERER` still wins.
  (Measured on the 49.1 port, `ubuntu-26.04` branch: with Vulkan the
  Resources tab went from 20–22 % to 5.5–7.5 % CPU.)
- **Hidden graphs don't touch their labels.** ~95 labels were rewritten every
  second while another tab was shown, each forcing a layout cycle.
- **Disk I/O read directly from `/proc/diskstats`.** `glibtop_get_disk()` ran a
  six-process `lsblk | sed | sed | sed | sed | tr` pipeline on every sample and
  over-counted md RAID I/O ~1.75×; totals are now exact.

## Processes tab

- **Translations cached** for per-cell strings (`gettext` was ~14 % of the
  profile): full list redraw 42 → 32 ms.
- **`/proc/<pid>/cgroup` read once per update.** It was read four times per
  process (once directly, three times by `sd_pid_get_*`), about half of each
  update. The systemd unit/session/seat/owner are recomputed only when it
  changes: 163k → 95k syscalls per 30 s.
- **Fixed-height rows** in the tree view, so changed rows aren't re-measured:
  5–15 % → 2.7–5.3 % CPU in interleaved runs.
- **Waiting Channel read only while its column is shown** (hidden by default;
  was ~19 % of each update).

## GPU monitoring (new)

- **Resources tab: GPU section** with a graph per GPU: load (3D and compute),
  video memory, video encoder and video decoder, plus current values including
  power draw, temperature, memory bus load and fan speed (% and RPM). Values a
  GPU doesn't report are hidden. Shown only when a supported GPU is found and
  can be queried; colors configurable (`gpu-colors` key).
- **Processes tab: "% GPU" and "GPU Memory" columns**, placed next to % CPU and
  Memory. Load is the busiest engine (3D/compute, encode, decode) averaged
  since the previous update.
- **NVIDIA** via NVML (`libnvidia-ml.so.1`, the library behind `nvidia-smi`),
  loaded with `dlopen()` on first use, so there's no build or package
  dependency. A full sample is ~0.65 ms of direct library calls; no process
  is spawned. **AMD** via amdgpu sysfs (no per-process columns yet).
- **Arm Mali** (`panthor`, e.g. RK3588) via sysfs: load and clock, memory bus
  load, temperature; video encoder and decoder load from
  `/proc/mpp_service/load`, once something with root has written an interval to
  `/proc/mpp_service/load_interval` (e.g. a tmpfiles.d rule). No video memory
  (the GPU uses the system's) and no per-process columns.
- **Intel** (`i915` and `xe`) via the DRM fdinfo files in `/proc/<pid>/fdinfo`
  (no root): render/compute, video and video enhancement engine load, the
  memory the clients' buffers take (on an integrated GPU out of all of system
  memory, which it may grow into: there is no fixed share), and
  the per-process columns. Only processes of the same user are counted (the
  kernel hides other users' fdinfo). From sysfs: the clock (the one the GPU
  wakes up with while it sleeps), its limit, the share of time asleep (RC6) and
  the throttle reasons. An integrated GPU has no temperature sensor: the CPU
  package's (`coretemp`) is shown, marked as such. Its power is not shown (see
  below: root only). Encoding and decoding share the video
  engines and no counter tells them apart: one "Video" value. Intel and NVIDIA
  GPUs in one machine (hybrid laptops) are shown side by side.
- **Not shown: data only root can read.** The kernel has more on Intel, all
  readable by root; showing it would take a privileged helper (a small
  service handing the values to System Monitor), which is not written:
  - power of the GPU, the CPU package, the CPU cores and the platform: RAPL
    energy counters (`/sys/class/powercap/intel-rapl:*/energy_uj`, or
    `perf stat -e power/energy-gpu/,power/energy-pkg/`); on current kernels
    the files are root only;
  - busy time of each engine instance (e.g. the two video engines `vcs0` and
    `vcs1` apart), RC6, the actual and requested clock and interrupts for the
    whole GPU, not per process: the i915 PMU (`perf stat -e
    i915/vcs0-busy/,...`), which needs `perf_event_paranoid` 0 or root;
  - memory controller traffic (read and write, GB/s): the uncore IMC
    counters (`uncore_imc_free_running_*/data_read/`), CPU and GPU together:
    the GPU's share is not counted apart.

  Not available at all, root or not: encode apart from decode (the video
  engines do both), a GPU temperature on an integrated GPU, and a PCIe link
  for it (it sits on the CPU's own bus).
- **Clock and throttling** for NVIDIA too (NVML): the graphics clock, its
  maximum and the clock event reasons (power, thermal, other).
- **Driver per NVIDIA generation:** RTX 50 (Blackwell) works only with NVIDIA's
  open kernel modules (`nvidia-driver-580-open`); Maxwell cards such as the GTX
  980 Ti only with the proprietary ones (`nvidia-driver-580`). System Monitor
  works with either. With the wrong one the GPU is hidden; `dmesg | grep NVRM`
  tells why.
- **Cheap sampling.** Each NVML utilization query costs 0.65–1.2 ms of CPU
  time in the driver. The GPU's, the memory bus' and the video engines' load
  come from one dynamic P-states query; the encoder and the decoder are asked
  apart only while the video engines are busy (2.6 → 0.65 ms per second
  while idle). Intel: one fdinfo file per client is kept open and read again
  (a process often has a client under several descriptors: 33 files for 8
  clients on the test laptop); the Processes tab uses the graphs' reading of
  the last second; the descriptors of new processes are looked at every 5 s,
  those of all processes every 30 s (a running process' first GPU client
  shows up within 30 s).
- **Zero overhead without a GPU:** no section, no columns, NVML never loaded.
  The per-process query runs only while a GPU column is visible. While the
  Resources tab is hidden only the graphed values are read (no power,
  temperature or fan queries). A
  runtime-suspended GPU (idle laptop dGPU) shows "Suspended" and isn't woken up.

## Memory leak fixes

Found with AddressSanitizer and valgrind, all in code that runs repeatedly
(several are also fixed upstream since 48–50):

- **Color buttons** leaked the cairo context and its recording surface on every
  redraw: the whole ~20 kB/s heap growth. Their arrow icon is now rasterized
  once per process instead of replaying the SVG on each redraw.
- **Memory label** text leaked on every sample.
- **SELinux** security context leaked for every new process.
- **File Systems tab** leaked each filesystem's icon, pixbuf and mount names on
  every refresh.

Leaked at exit under valgrind: 495 KB → 34 KB (the rest is one-time startup
allocations).

## Testing

- ASan + UBSan: no memory errors or undefined behaviour across all tabs and
  settings.
- valgrind memcheck: no invalid accesses in System Monitor code.
- TSan: no races in System Monitor data (it creates no threads; all reports
  pair the main thread with GLib/GTK library threads).
- The desktop and appdata validation tests pass. The `formatting` suite fails
  only on the six files that already fail it in stock 46.0.

## Installing on Ubuntu 24.04 as a .deb (replacing the stock package)

### Prebuilt package

A prebuilt `amd64` package for Ubuntu 24.04 is attached to the
[v46.0-perf7 release](https://github.com/alfishe/gnome-system-monitor/releases/tag/v46.0-perf7):

```sh
wget https://github.com/alfishe/gnome-system-monitor/releases/download/v46.0-perf7/gnome-system-monitor_46.0-1build1+perf7_amd64.deb
sudo apt install ./gnome-system-monitor_46.0-1build1+perf7_amd64.deb
sudo apt-mark hold gnome-system-monitor
```

### Building the package yourself

The `packaging/debian/` directory is Ubuntu's packaging for
`46.0-1build1` with the build switched to LTO + profile-guided optimization.
It produces `gnome-system-monitor_46.0-1build1+perf14_amd64.deb`, which has a
higher version than the stock package, so it upgrades it in place.

1. Install the build tools and dependencies:

   ```sh
   sudo apt install git build-essential devscripts equivs
   git clone -b perf/graph-rendering https://github.com/alfishe/gnome-system-monitor.git
   cd gnome-system-monitor
   cp -r packaging/debian debian
   sudo mk-build-deps -i -r debian/control
   ```

2. Build the package. Run this from a terminal inside your desktop session:
   the profile-guided build starts the app for about 100 s (Resources,
   Processes and File Systems tabs) to collect a profile. Windows will open and
   close on their own; leave them alone.

   ```sh
   dpkg-buildpackage -us -uc -b
   ```

   Without a graphical session (SSH, container, CI), build with LTO only.
   It ran at the same speed in testing:

   ```sh
   DEB_BUILD_OPTIONS=nopgo dpkg-buildpackage -us -uc -b
   ```

3. Install it and hold it, so `apt upgrade` and unattended upgrades don't
   replace it with Ubuntu's build:

   ```sh
   sudo apt install ../gnome-system-monitor_46.0-1build1+perf14_amd64.deb
   sudo apt-mark hold gnome-system-monitor
   ```

   Check: `apt-mark showhold` lists `gnome-system-monitor`, and
   `dpkg -l gnome-system-monitor` shows `hi` and version `46.0-1build1+perf14`.
   Restart System Monitor if it was running.

**Updating** to a newer build of this branch: unhold, install, hold again
(apt won't change a held package):

```sh
git pull && rm -rf debian && cp -r packaging/debian debian
dpkg-buildpackage -us -uc -b
sudo apt-mark unhold gnome-system-monitor
sudo apt install ../gnome-system-monitor_46.0-1build1+perf14_amd64.deb
sudo apt-mark hold gnome-system-monitor
```

If the version in `packaging/debian/changelog` didn't change, use
`sudo apt install --reinstall ../gnome-system-monitor_*.deb` instead.

**Going back** to Ubuntu's package:

```sh
sudo apt-mark unhold gnome-system-monitor
sudo apt install --allow-downgrades gnome-system-monitor=46.0-1build1
```

While the package is held, Ubuntu security or bug-fix updates to
`gnome-system-monitor` aren't installed: `apt list --upgradable` will still
show them.

## Building without packaging

```sh
meson setup build --buildtype=release
ninja -C build
sudo ninja -C build install   # installs to /usr/local, alongside the stock package
```

---

# System Monitor
GNOME System Monitor is a GNOME process viewer and system monitor with an attractive, 
easy-to-use interface, It has features, such as a tree view for process dependencies,
icons for processes, the ability to hide processes that you don't want to see,
graphical time histories of CPU/memory/swap usage,
the ability to kill/renice processes needing root access,
as well as the standard features that you might expect from a process viewer.

## License
This project is licensed under the **GNU General Public License v2.0**. [Learn more](https://choosealicense.com/licenses/gpl-2.0/)

## Building
The steps described below show how to compile and install Gnome-System-Monitor from its source.

### Install required dependencies
To build the application, the following dependencies are required:

#### apt-get (Debian/Ubuntu/derivatives - deb-based package management)
Use the following command to install dependencies:
`sudo apt-get install meson gettext appstream-util itstool libglibmm-2.4-dev libgtkmm-3.0-dev libgtop2-dev librsvg2-dev libxml2-dev libhandy-1-dev libsystemd-dev`

#### dnf (Fedora/Centos/etc - rpm-based package management)
Use the following command to install dependencies:
`sudo dnf install meson gettext appstream itstool glibmm24-devel gtkmm30-devel libgtop2-devel librsvg2-devel libxml2-devel libhandy1-devel systemd-devel`

#### Optional dependencies:
- polkit - recommended
- gksu2
- libgnomesu
- libselinux
- lsb_release in PATH - recommended on linux
- libwnck


### Building and installing
Before following the steps below, clone the repository and change to its working directory.

##### Configure and create the build directory with Meson.
`meson build`

Where `build` is just a directory name, and is up to your chosing.
##### Build the application - this compiles the source.
`ninja -C build`
 
##### Install the application on your system - required to run Gnome-System-Monitor.
`ninja -C build install`

### Cleanup

##### Use the following command to clean up the build directory and remove old build files.
`ninja -C build -t clean`

##### Remove the build directory to rebuild from scratch.
`rm -rf build`

## Bugs

Please file System-Monitor bugs at:
https://gitlab.gnome.org/GNOME/gnome-system-monitor/issues
