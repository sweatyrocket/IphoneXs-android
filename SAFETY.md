# Safety

Use this only on a phone you own. There is no warranty and no guarantee of recovery.

## What it changes on the phone

- **It erases iOS.** The installer writes a new GPT and the Android partitions into NVMe namespace 1, over iOS's
  APFS container. All iOS data is lost. Going back means a full restore to iOS with Finder or iTunes.
- **Everything else is left alone.** Apple's other NVMe namespaces (2–8) are never written: the kernel's NVMe driver
  refuses writes outside namespace 1, LBA 256–15624959 (`apple,write-ranges` in the device tree). NVRAM is not
  written. The runner scripts never send `setenv` or `saveenv` to iBoot.
- **Tethered:** every boot needs the computer and the exploit board. A force restart (volume up, volume down, hold
  the side button) ends the session, and the phone then shows recovery mode, because iOS is gone.

## Guards in the kernel patch

The power-management and system controllers can damage hardware if written wrongly, so the patch keeps them
read-only:

- **SMC:** read-only (`drivers/mfd/macsmc.c`), except:
  - `NTAP` = 1, for button events;
  - `gP0e`, Wi-Fi power;
  - `D1AR`, `D1VR`, `D1IR`, `D1NO`: the USB input current limit, set to 1000 mA for charging.
  - `apple_smc_write_atomic` refuses every write.
- **PMIC:** writes allowed only to the touch rail register (`simple-mfd-i2c.c`); the RTC and nvmem are read-only.
  The RTC alarm stays off.
- **Coprocessors:** only Apple's own firmware for SmartIO, the GPU and the ISP is loaded. The audio coprocessor
  (AOP) is disabled, because its firmware crashes on the XS.

`boot/scripts/verify-r.sh` checks these guards, the kernel config, the device tree diff and the image
reproducibility before any payload is sent.

## How the work was done

- **One step per run:** each hardware run was a single, frozen, checksummed payload, sent once after the owner
  authorized it; failed runs were analysed offline, never retried automatically.
- **Read-only first:** risky subsystems were first brought up read-only and observed before any write path was
  enabled.

## Known risks

- **Battery:** Android charges at up to 1 A. If the battery runs empty, the phone needs a new tethered boot.
- **Wake-up:** sleep works, but alarms can't wake the phone.
- **Security:** SELinux is permissive and the build is debuggable. Treat the phone as a test device.
