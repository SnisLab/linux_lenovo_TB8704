# Lenovo Tab 4 8 Plus (TB-8704F) – Mainline Linux

Mainline Linux for the Lenovo Tab 4 8 Plus **TB-8704F** (Qualcomm MSM8953 / APQ8053, Adreno 506),
based on the [msm8953-mainline](https://github.com/msm8953-mainline/linux) tree.

All results below were verified on a real device (temporary `fastboot boot`, nothing flashed).

## Branches and tags

| Ref | Content |
|---|---|
| `tb8704f/6.12.y` | **Current branch.** Linux 6.12 LTS (now 6.12.120) + msm8953-mainline + TB-8704F patches, including the restart/battery fixes and the Android memfd shim (see below). Rebased onto each new 6.12.y stable release after testing. |
| `tb8704f-v6.12.119-1` | Last fully tested state (6.12.119, 2026-11-29). 6.12.120 plus the fixes below is on the branch but not yet tagged: the boot test is pending. |
| `tb8704f-v6.12.0-1` | Tested state on 6.12.0 (2026-11-28), superseded. |
| `msm8953-base/6.12.119` | msm8953-mainline patches on 6.12.119 (base of the TB-8704F patch series). |
| `base/msm8953-6.12-19eb0cc4` | Original bring-up base (msm8953-mainline 6.12 snapshot + first TB-8704F scaffold). |
| `main` | This documentation. |

Tags never move; the `tb8704f/6.12.y` branch is rewritten on every stable update, so always use a tag
for reproducible builds. The 6.12.119 base is imported as a single snapshot commit (no older history).

## Hardware status (6.12.119, restart/battery fixes since 6.12.120)

| Area | Status | Notes |
|---|---|---|
| CPU | ✔ | 8 cores up to 2016 MHz, CPR4 voltage scaling, thermal throttling |
| RAM | ✔ | 3.6 GB; the stock `other_ext` region (0x83300000–0x86afffff) must stay reserved |
| eMMC / microSD | ✔ | HS400 eMMC, sdhc_2 microSD |
| Display | ✔ | Innolux NT51021B DSI panel (new driver), backlight via DCS |
| Touch | ✔ | Goodix GT911 |
| Buttons | ✔ | Power, volume up/down |
| GPU | ✔ | Mesa freedreno (FD506), GLES 3.1 |
| Battery / charging | ✔ | qcom_fg + smbcharger, SDP/DCP, AICL |
| Wi-Fi | ✔ | wcn36xx, WPA2, power save |
| Bluetooth | ✔ | incl. A2DP (BlueZ + bluez-alsa) |
| Audio | ✔ | speakers (2× AW87318), headphone jack with detection, microphone; UCM profile |
| Vibration | ✔ | PMI8950 haptics |
| Sensors | ✔ | accelerometer and light/proximity via the ADSP sensor hub (QMI SMGR), hall sensor (cover), SAR SX9310 |
| USB | ✔ | gadget; USB-C OTG host via TI TUSB422 (new TCPCI driver); USB PD disabled |
| Cameras | ✔ (raw) | rear IMX219 + front OV5695 via CAMSS RDI (raw Bayer), DW9718S focus motor |
| Suspend | ✔ | s2idle, wake by RTC and power key |
| Power off / reboot | ✔ | PMIC PS_HOLD handling fixed; restart no longer powers off (qcom-pon sets the PS_HOLD type for power-off only) |
| Fingerprint | ✘ | Goodix sensor is owned by a TrustZone app; not usable on mainline |
| Headset microphone | ? | not tested (no headset) |

## Patches on top of msm8953-mainline

Device tree `arch/arm64/boot/dts/qcom/apq8053-lenovo-tb8704f.dts`, plus:

- `drm/panel`: Innolux NT51021B panel driver and binding
- `usb/typec`: TI TUSB422 TCPCI driver and binding
- `power/supply`: qcom-smbchg (SDP default, command-only OTG enable, OTG reset on shutdown),
  qcom_fg fixes (NULL deref, keep JEITA thresholds, register after SRAM setup)
- `ASoC`: msm8916-wcd-analog HPH PA sequence and idle clamp (fixes headphone noise),
  aw8738 enable delay
- `pmdomain`: cpr4pd mem-acc corner and word-aligned fuse reads (needed since 6.12.11x)
- `clk`: apcs-msm8953 XO parent
- `media`: DW9718S support (backport), camss power-domain fix
- `power/reset`: qcom-pon programs the PS_HOLD type for power-off only, restart keeps the warm reset; the restart path no longer runs the OTG/port power-off
- `power/supply`: qcom_fg ignores implausible readings after resume (a garbage reading caused a thermal shutdown)
- `mm`: ANDROID memfd ashmem shim (`CONFIG_MEMFD_ASHMEM_SHIM`, default off), see below
- QRTR bus + Qualcomm Sensor Manager (IIO) + in-kernel sensors registry (backports of posted series)
- fail-safe test infrastructure (only active with kernel command line options)

## Android

The same kernel runs **Android 16 (LineageOS 23.2)** from the internal eMMC. Android needs a few extra options
(cgroup v1 cpuset/memcg, dmabuf heaps, `SW_SYNC`, uinput, RTC to system time, exFAT, `MEMFD_ASHMEM_SHIM`); the
ready-made config is `config/tb8704f-android.config` in
[`SnisLab/tb8704f-build`](https://github.com/SnisLab/tb8704f-build). Mainline has no ashmem driver, so
`CONFIG_MEMFD_ASHMEM_SHIM` answers the ashmem ioctls on memfds the way the Android Common Kernel does.
The matching device tree, HALs and patches are in
[`SnisLab/android_device_lenovo_TB8704`](https://github.com/SnisLab/android_device_lenovo_TB8704).

## Automation

- `stable-check` (weekly): when a new 6.12.y stable release appears, a commit "Linux 6.12.N" (tree of the stable tag,
  child of the previous snapshot, so its diff is the stable update) is created, our patches are rebased onto it
  (branch `update/6.12.N`), compile-tested, and a **pull request** into `tb8704f/6.12.y` is opened with the results.
- After the device test, **merge the PR** (or label it `promote`): `promote` sets `tb8704f/6.12.y` to the tested PR head
  (the merge commit itself is discarded), tags `tb8704f-v6.12.N-1` and starts the release build.
- `build` (manual): builds a branch or tag; for `tb8704f-v*` tags it attaches the kernel (`Image.gz-dtb`), device
  tree and config to a GitHub release.

## Building

Build environment, kernel config, root file system and the test tools live in
[`SnisLab/tb8704f-build`](https://github.com/SnisLab/tb8704f-build).

## Safety notes

- The bootloader is not modified; test kernels are only started with `fastboot boot`.
- GPIOs 0–3 and 135–138 belong to TrustZone (`gpio-reserved-ranges`); touching them crashes the SoC.
- Do not use PSCI reset for test kernels; it causes a cold boot into Android.

## History

The project started in September 2026 with a diagnostic bring-up (former `diag/*` and
`review/KERN-1-docs` branches, now removed). The crashes found back then were caused by the missing
`other_ext` memory reservation.

## Related repositories

- [`SnisLab/tb8704f-build`](https://github.com/SnisLab/tb8704f-build) – build environment and tools
- [`SnisLab/android_device_lenovo_TB8704`](https://github.com/SnisLab/android_device_lenovo_TB8704) – Android 16 device tree (LineageOS 23.2, PixelOS next)
- [`SnisLab/android_recovery_lenovo_TB8704`](https://github.com/SnisLab/android_recovery_lenovo_TB8704) – TWRP recovery tree
- [`SnisLab/android_kernel_lenovo_msm8953`](https://github.com/SnisLab/android_kernel_lenovo_msm8953) – legacy 3.18 kernel (recovery)

## License

Kernel sources: GPL-2.0 (see `COPYING` in the kernel branches).
