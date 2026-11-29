#ifndef METER_H
#define METER_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    double voltage_gain;
    double current_gain;
    double voltage_offset;
    double current_offset;
} meter_calibration_t;

typedef struct {
    char ssid[33];
    char wifi_password[65];
    char broker[254];
    char mqtt_user[129];
    char mqtt_password[129];
    char topic[129];
    uint16_t port;
    meter_calibration_t calibration;
} meter_config_t;

typedef struct {
    double voltage;
    double current;
    double power;
    unsigned session;
} measurement_t;

void measurement_start(void);
unsigned meter_measurement_settings(meter_calibration_t *calibration);
void meter_submit_measurement(const measurement_t *measurement);
bool meter_latest_reading(measurement_t *reading, unsigned *age_seconds);
esp_err_t meter_save_calibration(const meter_calibration_t *calibration);
const char *meter_parse_calibration(const char *body, meter_calibration_t *calibration);

void dashboard_start(void);
void dashboard_stop(void);

void portal_start(const meter_config_t *saved);
void portal_stop(void);
bool portal_take_submission(meter_config_t *candidate);
void portal_set_status(const char *status);
void portal_validation_finished(const char *status);
void portal_validation_succeeded(void);

#endif
