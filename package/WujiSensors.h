/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* wuji's sensors (WujiSensors.c, wuji-f bit 0x40). Callers:
 *   LegacyDisplayProbe.cpp     wuji_sensors_start() once, after wuji_battery_start() (reads the gate only)
 *   the IPC router owner       (the ADSP port: UniXNU-sheng ShengQrtr.c's role) wuji_sensors_attach() when the DSP announces service
 *                              0x190, wuji_sensors_receive() for every data packet from it, wuji_sensors_detach() on DEL_SERVER/BYE;
 *                              all from its DSP thread, none blocks
 *   the future HID device      wuji_sensors_set_sink() for orientation changes (UIDeviceOrientation numbers, WSN_ORIENT_*) */
#ifndef WUJI_SENSORS_H
#define WUJI_SENSORS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Queues one QMI message to service 0x190 on the DSP's node; 0 when queued. Must not block. */
typedef int (*WujiSensorsSend)(void *context, const uint8_t *message, uint32_t length);
/* An orientation change and the accelerometer sample (x, y, z in mm/s^2, display frame) that decided it. */
typedef void (*WujiSensorsSink)(void *context, uint32_t orientation, const int32_t *accel_mms2);

void wuji_sensors_start(void);
int wuji_sensors_attach(WujiSensorsSend send, void *context);
void wuji_sensors_detach(void);
void wuji_sensors_receive(const uint8_t *data, uint32_t length);
void wuji_sensors_set_sink(WujiSensorsSink sink, void *context);

extern volatile int32_t wuji_sensors_stats[16];
extern volatile int32_t wuji_sensors_accel[4];
extern volatile int32_t wuji_sensors_lux_milli;
extern volatile uint32_t wuji_sensors_orientation;

#ifdef __cplusplus
}
#endif
#endif
