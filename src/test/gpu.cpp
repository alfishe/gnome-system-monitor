#include "../gpu.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

using Catch::Matchers::WithinAbs;

// as i915 writes it (Tiger Lake, kernel 7.0)
static const char i915[] =
  "pos:\t0\nflags:\t02100002\nmnt_id:\t30\nino:\t809\n"
  "drm-driver:\ti915\ndrm-client-id:\t54\ndrm-pdev:\t0000:00:02.0\n"
  "drm-total-system0:\t8192 KiB\ndrm-resident-system0:\t4096 KiB\n"
  "drm-resident-stolen-system0:\t1 MiB\n"
  "drm-engine-render:\t2000000000 ns\ndrm-engine-copy:\t5 ns\n"
  "drm-engine-video:\t300000000 ns\ndrm-engine-capacity-video:\t2\n"
  "drm-engine-video-enhance:\t0 ns\n";

// as xe writes it: cycles of the GPU clock, per engine class
static const char xe[] =
  "drm-driver:\txe\ndrm-client-id:\t7\ndrm-pdev:\t0000:00:02.0\n"
  "drm-resident-vram0:\t2 MiB\n"
  "drm-cycles-rcs:\t1000\ndrm-total-cycles-rcs:\t4000\n"
  "drm-cycles-ccs:\t500\ndrm-total-cycles-ccs:\t4000\n"
  "drm-cycles-vcs:\t200\ndrm-total-cycles-vcs:\t4000\n"
  "drm-engine-capacity-vcs:\t2\n";

TEST_CASE("drm_fdinfo_parse i915", "[gpu]") {
  DrmClientUse u;
  REQUIRE(drm_fdinfo_parse(i915, &u));
  CHECK(u.client_id == 54);
  CHECK(u.busy[DRM_ENGINE_3D] == 2000000000ULL);
  CHECK(u.busy[DRM_ENGINE_VIDEO] == 300000000ULL);
  CHECK(u.busy[DRM_ENGINE_COPY] == 5);
  CHECK(u.total[DRM_ENGINE_3D] == 0);
  CHECK(u.video_engines == 2);
  CHECK(u.has_video_enhance);
  CHECK(u.busy[DRM_ENGINE_VIDEO_ENHANCE] == 0);
  // resident memory of all regions, not the allocated total
  CHECK(u.memory == (4096ULL << 10) + (1ULL << 20));
}

TEST_CASE("drm_fdinfo_parse xe", "[gpu]") {
  DrmClientUse u;
  REQUIRE(drm_fdinfo_parse(xe, &u));
  CHECK(u.client_id == 7);
  // render and compute are one class here
  CHECK(u.busy[DRM_ENGINE_3D] == 1500);
  CHECK(u.total[DRM_ENGINE_3D] == 4000);
  CHECK(u.busy[DRM_ENGINE_VIDEO] == 200);
  CHECK(u.video_engines == 2);
  // this xe GPU has no video enhancement engines: no value for them
  CHECK_FALSE(u.has_video_enhance);
  CHECK(u.memory == 2ULL << 20);
}

TEST_CASE("drm_fdinfo_parse no DRM client", "[gpu]") {
  DrmClientUse u;
  CHECK_FALSE(drm_fdinfo_parse("pos:\t0\nflags:\t02\n", &u));
}

TEST_CASE("drm_engine_busy", "[gpu]") {
  DrmClientUse a, b;
  // i915: 250 ms of engine time in 500 ms
  a.busy[DRM_ENGINE_3D] = 1000000000ULL;
  b.busy[DRM_ENGINE_3D] = 1250000000ULL;
  CHECK_THAT(drm_engine_busy(b, a, DRM_ENGINE_3D, 500000), WithinAbs(0.5, 1e-9));
  // a counter that went back (another client reusing the id): no value
  CHECK(drm_engine_busy(a, b, DRM_ENGINE_3D, 500000) < 0);
  // xe: busy cycles over the GPU clock's cycles, whatever the wall time
  a.busy[DRM_ENGINE_VIDEO] = 100; a.total[DRM_ENGINE_VIDEO] = 1000;
  b.busy[DRM_ENGINE_VIDEO] = 400; b.total[DRM_ENGINE_VIDEO] = 2000;
  CHECK_THAT(drm_engine_busy(b, a, DRM_ENGINE_VIDEO, 123), WithinAbs(0.3, 1e-9));
}

TEST_CASE("drm_fdinfo_parse xe video enhance", "[gpu]") {
  DrmClientUse u;
  REQUIRE(drm_fdinfo_parse("drm-client-id:\t3\ndrm-cycles-vecs:\t70\ndrm-total-cycles-vecs:\t100\n"
                           "drm-engine-capacity-vecs:\t2\n", &u));
  CHECK(u.has_video_enhance);
  CHECK(u.busy[DRM_ENGINE_VIDEO_ENHANCE] == 70);
  CHECK(u.total[DRM_ENGINE_VIDEO_ENHANCE] == 100);
  CHECK(u.video_enhance_engines == 2);
}

TEST_CASE("gpu_nvml_throttle", "[gpu]") {
  // idle is no slowdown
  CHECK(gpu_nvml_throttle(0x1) == 0);
  CHECK(gpu_nvml_throttle(0) == 0);
  CHECK(gpu_nvml_throttle(0x4) == GPU_THROTTLE_POWER);
  CHECK(gpu_nvml_throttle(0x80) == GPU_THROTTLE_POWER);
  CHECK(gpu_nvml_throttle(0x40 | 0x1) == GPU_THROTTLE_THERMAL);
  CHECK(gpu_nvml_throttle(0x4 | 0x20 | 0x8) == (GPU_THROTTLE_POWER | GPU_THROTTLE_THERMAL | GPU_THROTTLE_OTHER));
}
