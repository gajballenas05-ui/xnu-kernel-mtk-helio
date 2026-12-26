# Rear camera on dew (Redmi 15C 4G, MT6768/6769)

## State
Works: live preview in the Camera app (about 15 frames a second in a dim room), colours, contrast autofocus.
Does not: saving a photo, video, the front camera (SC820CS), flash.

## Hardware, as read from this phone
| What | Value |
| --- | --- |
| Sensor | S5KJNS, I2C address 0x10, ID 0x38ee |
| I2C | GPIO103 (SCL), GPIO104 (SDA), driven by hand |
| Reset, MCLK | GPIO102, GPIO100 |
| Supplies (MT6358 enable registers) | I/O 0x1cb0, digital 0x1c9c (1.1 V), analog 0x1c88 (2.8 V), focus 0x1ad8 |
| Focus motor | GT9764, I2C address 0x0c, power 0x02, position 0x03/0x04 (10 bits) |
| Frame | 4080x3072, **8 bits a pixel** (4080-byte lines), sites G B / R G |

Do not use the first phone's pins or rails on this one (GPIO23 and GPIO98 are left alone).

## Tables (from your own phone, never committed)
1. Sensor writes: an Android i2c trace of the camera starting, in `logs/camera/dew-main-i2c.txt`,
   then `tools/camtable_dew.py`.
2. Receiver: with the camera open in Android, `HAKIOS_SERIAL=... tools/camdump.sh` (live registers);
   then the reset state from the loader, `tools/cam-probe.sh -DCAM_DEW=2`, its log saved as
   `logs/camera/dew-cam-probe-sys.log`; then
   `tools/camrx.py logs/camera/regs_auto_rear logs/camera/dew-cam-probe-sys.log`.

## Loader probes (each flashes boot_a)
`tools/cam-probe.sh -DCAM_DEW=1` reads the sensor's ID. `-DCAM_DEW=3` takes one frame;
`tools/camcolor_dew.py logs/cam-probe.log out.png swap` makes a colour picture of it.

## In the system
    tools/camtables_dew.sh
    kernel/build.sh -j8 -k
    tools/mkpayload.sh
    XNU_ARGS="<your usual boot args> mtkcam=5" tools/xnu-cycle.sh -DNVT_TOUCH=1

`mtkcam=1` takes a single frame and logs a thumbnail. `cam_af=0` turns autofocus off.
`-DNVT_TOUCH=1` is needed every time, or touch is dead. `tools/xnu-cycle.sh` does not rebuild the
payload: run `tools/mkpayload.sh` after every kernel build.
