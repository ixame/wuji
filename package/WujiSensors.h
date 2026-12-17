/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* wuji's sensors (WujiSensors.c, wuji-f bit 0x40). Callers:
 *   LegacyDisplayProbe.cpp     wuji_sensors_start() once, after wuji_battery_start() (reads the gate only)
 *   the IPC router owner       (the ADSP port: UniXNU-sheng ShengQrtr.c's role) wuji_sensors_attach() when the DSP announces service
 *                              0x190, wuji_sensors_receive() for every data packet from it, wuji_sensors_detach() on DEL_SERVER/BYE;
 *                              all from its DSP thread, none blocks
 *   HidDevices/NativeHidInput.cpp  wuji_sensors_set_sink() for orientation changes (UIDeviceOrientation numbers, WSN_ORIENT_*) and
 *                              wuji_sensors_set_sample_sink() for the samples of one sensor; both on the DSP thread;
 *                              wuji_sensors_set_interval() when a client of iPadOS asks for another rate */
#ifndef WUJI_SENSORS_H
#define WUJI_SENSORS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Queues one QMI message to service 0x190 on the DSP's node; 0 when queued. Must not block. */
typedef int (*WujiSensorsSend)(void *context, const uint8_t *message, uint32_t length);
enum {WUJI_SENSOR_ACCEL, WUJI_SENSOR_LIGHT, WUJI_SENSOR_GYRO, WUJI_SENSOR_HALL, WUJI_SENSOR_MAG,
      WUJI_SENSOR_FUSION, WUJI_SENSOR_GRAVITY, WUJI_SENSOR_GYRO_BIAS, WUJI_SENSORS};
/* An orientation change and the accelerometer sample (x, y, z in mm/s^2, display frame) that decided it. */
typedef void (*WujiSensorsSink)(void *context, uint32_t orientation, const int32_t *accel_mms2);

void wuji_sensors_start(void);
int wuji_sensors_attach(WujiSensorsSend send, void *context);
void wuji_sensors_detach(void);
/* Looks up the wanted sensors that are not streaming yet; the number of them. */
int wuji_sensors_retry(void);
void wuji_sensors_receive(const uint8_t *data, uint32_t length);
void wuji_sensors_set_sink(WujiSensorsSink sink, void *context);
/* What WUJI_SENSOR_FUSION passes on: the attitude (quaternion x y z w, device to world, 2^-30), the rotation rate without the gyroscope's
 * bias (rad/s, 2^-20) and the acceleration without gravity (g, 2^-20, Android's sign). */
enum {WUJI_FUSION_ATTITUDE = 0, WUJI_FUSION_RATE = 4, WUJI_FUSION_ACCELERATION = 7, WUJI_FUSION_VALUES = 10};
/* A sample of one sensor (accelerometer mm/s^2, gyroscope 1/1000 degree per second, magnetometer nT) and its time (mach_absolute_time). They
 * are the sensor's samples brought to the interval that was asked for: the DSP only has its own rates (117 Hz for 100), and CoreMotion
 * drops a sample that comes sooner than its interval, which leaves every second one. */
typedef void (*WujiSensorsSampleSink)(void *context, const int32_t *sample, uint64_t time);
void wuji_sensors_set_sample_sink(unsigned sensor, WujiSensorsSampleSink sink, void *context);
/* The sample interval a client wants of a motion sensor, in microseconds; 0 for none (the accelerometer then keeps 10 Hz, the others stop).
 * Any thread; the DSP thread sends the request with the next message. */
void wuji_sensors_set_interval(unsigned sensor, uint32_t microseconds);

extern volatile int32_t wuji_sensors_stats[16];
extern volatile int32_t wuji_sensors_accel[4];
extern volatile int32_t wuji_sensors_lux_milli;
extern volatile uint32_t wuji_sensors_orientation;
extern volatile int32_t wuji_sensors_cover;          /* -1 not known yet, 0 no magnet (open), 1 a magnet: the cover is closed */
extern volatile int32_t wuji_sensors_motion[2][4];   /* newest gyroscope and magnetometer sample, and their count */

#ifdef __cplusplus
}
#endif
#endif
