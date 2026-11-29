#include <math.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "meter.h"

static const char *TAG = "ina226";
static i2c_master_dev_handle_t sensor;

static esp_err_t read_register(uint8_t reg, uint16_t *value)
{
    uint8_t bytes[2];
    esp_err_t result = i2c_master_transmit_receive(sensor, &reg, 1, bytes, sizeof(bytes), 100);
    if (result == ESP_OK) {
        *value = ((uint16_t)bytes[0] << 8) | bytes[1];
    }
    return result;
}

static esp_err_t take_reading(measurement_t *sample)
{
    // Trigger one shunt and bus conversion pair with 1.1 ms per input.
    const uint8_t trigger[] = {0x00, 0x41, 0x23};
    esp_err_t result = i2c_master_transmit(sensor, trigger, sizeof(trigger), 100);
    if (result != ESP_OK) {
        return result;
    }
    // Wait at least one full tick after the requested delay.
    vTaskDelay(pdMS_TO_TICKS(10) + 1);

    uint16_t shunt_raw;
    uint16_t bus_raw;
    uint16_t status;
    result = read_register(0x06, &status);
    if (result == ESP_OK && !(status & (1u << 3))) {
        result = ESP_ERR_TIMEOUT;
    }
    if (result == ESP_OK) {
        result = read_register(0x01, &shunt_raw);
    }
    if (result == ESP_OK) {
        result = read_register(0x02, &bus_raw);
    }
    if (result != ESP_OK) {
        return result;
    }
    sample->voltage = bus_raw * 0.00125;
    sample->current = (int16_t)shunt_raw * 0.0000025 / 0.0015;
    return ESP_OK;
}

static void measurement_task(void *arg)
{
    TickType_t next = xTaskGetTickCount();
    bool identified = false;
    while (true) {
        meter_calibration_t calibration;
        measurement_t sample = {.session = meter_measurement_settings(&calibration)};
        esp_err_t result = ESP_OK;
        if (!identified) {
            uint16_t manufacturer, die;
            result = read_register(0xfe, &manufacturer);
            if (result == ESP_OK) {
                result = read_register(0xff, &die);
            }
            if (result == ESP_OK && (manufacturer != 0x5449 || (die & 0xfff0) != 0x2260)) {
                result = ESP_ERR_INVALID_RESPONSE;
            }
            if (result == ESP_OK) {
                identified = true;
                ESP_LOGI(TAG, "Identified INA226 at 0x40 (die 0x%04x)", die);
            }
        }
        if (result == ESP_OK) {
            result = take_reading(&sample);
        }
        if (result == ESP_OK) {
            sample.voltage = sample.voltage * calibration.voltage_gain + calibration.voltage_offset;
            sample.current = sample.current * calibration.current_gain + calibration.current_offset;
            sample.power = sample.voltage * sample.current;
            if (isfinite(sample.voltage) && isfinite(sample.current) && isfinite(sample.power)) {
                meter_submit_measurement(&sample);
                ESP_LOGI(TAG, "%.3f V  %.3f A  %.3f W", sample.voltage, sample.current, sample.power);
            } else {
                ESP_LOGW(TAG, "Calibration produced an out-of-range reading");
            }
        } else {
            identified = false;
            ESP_LOGW(TAG, "INA226 read failed: %s", esp_err_to_name(result));
        }
        xTaskDelayUntil(&next, pdMS_TO_TICKS(5000));
    }
}

void measurement_start(void)
{
    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bus_config = {
        .i2c_port = -1,
        .sda_io_num = GPIO_NUM_4,
        .scl_io_num = GPIO_NUM_3,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    const i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x40,
        .scl_speed_hz = 100000,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &bus));
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &device_config, &sensor));
    ESP_ERROR_CHECK(xTaskCreate(measurement_task, "measurement", 4096, NULL, 5, NULL) == pdPASS
                        ? ESP_OK : ESP_ERR_NO_MEM);
}
