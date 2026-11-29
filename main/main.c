#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static uint16_t read_register(i2c_master_dev_handle_t device, uint8_t reg)
{
    uint8_t bytes[2];
    if (i2c_master_transmit_receive(device, &reg, 1, bytes, sizeof(bytes), 100) != ESP_OK) {
        return 0;
    }
    return (bytes[0] << 8) | bytes[1];
}

void app_main(void)
{
    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t config = {
        .i2c_port = -1,
        .sda_io_num = GPIO_NUM_4,
        .scl_io_num = GPIO_NUM_3,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&config, &bus));
    while (true) {
        unsigned found = 0;
        for (uint16_t address = 0x40; address <= 0x4f; ++address) {
            if (i2c_master_probe(bus, address, 100) != ESP_OK) {
                continue;
            }
            i2c_master_dev_handle_t device;
            const i2c_device_config_t spec = {
                .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                .device_address = address,
                .scl_speed_hz = 100000,
            };
            ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &spec, &device));
            uint16_t manufacturer = read_register(device, 0xfe);
            uint16_t die = read_register(device, 0xff);
            ESP_LOGI("ina226_probe", "address=0x%02x manufacturer=0x%04x die=0x%04x", address, manufacturer, die);
            if (manufacturer == 0x5449 && (die & 0xfff0) == 0x2260) {
                ++found;
            }
            ESP_ERROR_CHECK(i2c_master_bus_rm_device(device));
        }
        ESP_LOGI("ina226_probe", "INA226 devices found: %u", found);
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}
