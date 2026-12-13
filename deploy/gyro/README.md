# tb-gyro — On-Demand Gyroscope D-Bus Bridge (`org.tb710fu.Gyroscope`)

Exposes the TB710FU's BOSCH BMI3x0 gyroscope from the ADSP Sensor Core (`libssc`) over the system D-Bus without kernel or DT changes.

## Why

The Qualcomm ADSP streams gyroscope data (`ssccli --sensor gyroscope`, ~26 Hz), while AP-side direct I2C/SPI access is blocked by the hypervisor and `iio-sensor-proxy` does not expose a gyroscope D-Bus interface.

## On-Demand Behavior

- `tb-gyro.service` is `static` (no boot autostart).
- D-Bus activation (`/usr/share/dbus-1/system-services/org.tb710fu.Gyroscope.service`) launches `tb-gyro` on the first call or property read.
- If no client holds a `Subscribe()` lease, the daemon exits automatically after 15 seconds idle.
- Default mount matrix matches the accelerometer (`0,1,0;-1,0,0;0,0,1`); set `TB_GYRO_MOUNT_MATRIX=identity` for raw axes.

## Install (on the tablet as root)

Requires `gcc`, `pkg-config`, `libssc`, and `glib2` development headers:

```bash
sudo bash install.sh
```

## Quick Test

```bash
busctl --system call org.tb710fu.Gyroscope /org/tb710fu/Gyroscope org.tb710fu.Gyroscope GetAngularVelocity
busctl --system call org.tb710fu.Gyroscope /org/tb710fu/Gyroscope org.tb710fu.Gyroscope GetInfo
```
