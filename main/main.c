#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"
#include "lwip/apps/netbiosns.h"
#include "lwip/tcpip.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "meter.h"

static const char *TAG = "SolarPowerMeter";
static const char *LAN_HOSTNAME = "solarpowermeter";
static const meter_config_t defaults = {
    .topic = "solar-power-meter/telemetry",
    .port = 1883,
    .calibration = {.voltage_gain = 1.0, .current_gain = 1.0},
};
static meter_config_t saved;
static meter_config_t candidate;
static nvs_handle_t storage;
static QueueHandle_t readings;
static SemaphoreHandle_t runtime_lock;
static SemaphoreHandle_t calibration_lock;
static esp_mqtt_client_handle_t mqtt;
static atomic_bool wifi_ready;
static atomic_bool wifi_associated;
static atomic_bool wifi_rejected;
static atomic_bool mqtt_ready;
static atomic_bool mqtt_rejected;
static atomic_uint mqtt_session = 1;
static bool publish_enabled;
static measurement_t latest_reading;
static TickType_t latest_reading_time;
static bool has_reading;

typedef enum { SETUP, CHECK_WIFI, CHECK_MQTT, SETUP_COMPLETE, RUN } meter_mode_t;

unsigned meter_measurement_settings(meter_calibration_t *calibration)
{
    xSemaphoreTake(calibration_lock, portMAX_DELAY);
    *calibration = saved.calibration;
    unsigned session = atomic_load(&mqtt_session);
    xSemaphoreGive(calibration_lock);
    return session;
}

void meter_submit_measurement(const measurement_t *measurement)
{
    xSemaphoreTake(calibration_lock, portMAX_DELAY);
    latest_reading = *measurement;
    latest_reading_time = xTaskGetTickCount();
    has_reading = true;
    xSemaphoreGive(calibration_lock);
    xQueueOverwrite(readings, measurement);
}

bool meter_latest_reading(measurement_t *reading, unsigned *age_seconds)
{
    xSemaphoreTake(calibration_lock, portMAX_DELAY);
    *reading = latest_reading;
    *age_seconds = (xTaskGetTickCount() - latest_reading_time) / configTICK_RATE_HZ;
    bool available = has_reading;
    xSemaphoreGive(calibration_lock);
    return available;
}

esp_err_t meter_save_calibration(const meter_calibration_t *calibration)
{
    xSemaphoreTake(calibration_lock, portMAX_DELAY);
    meter_config_t updated = saved;
    updated.calibration = *calibration;
    esp_err_t result = nvs_set_blob(storage, "settings", &updated, sizeof(updated));
    if (result == ESP_OK) {
        result = nvs_commit(storage);
    }
    if (result == ESP_OK) {
        saved.calibration = *calibration;
        atomic_fetch_add(&mqtt_session, 1);
    }
    xSemaphoreGive(calibration_lock);
    return result;
}

static void publish_task(void *arg)
{
    measurement_t sample;
    while (xQueueReceive(readings, &sample, portMAX_DELAY) == pdTRUE) {
        char message[128];
        int size = snprintf(message, sizeof(message),
                            "{\"voltage_v\":%.10g,\"current_a\":%.10g,\"power_w\":%.10g}",
                            sample.voltage, sample.current, sample.power);
        xSemaphoreTake(runtime_lock, portMAX_DELAY);
        if (size > 0 && (size_t)size < sizeof(message) && publish_enabled && mqtt &&
            atomic_load(&wifi_ready) && atomic_load(&mqtt_ready) &&
            sample.session == atomic_load(&mqtt_session)) {
            if (esp_mqtt_client_publish(mqtt, saved.topic, message, size, 0, 0) < 0) {
                ESP_LOGW(TAG, "MQTT publish failed");
            }
        }
        xSemaphoreGive(runtime_lock);
    }
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP) {
        atomic_store(&wifi_ready, true);
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_STA_CONNECTED) {
        atomic_store(&wifi_associated, true);
    } else if (base == WIFI_EVENT && event == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *reason = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %u)", (unsigned)reason->reason);
        atomic_store(&wifi_ready, false);
        atomic_store(&wifi_associated, false);
        atomic_fetch_add(&mqtt_session, 1);
        if (reason->reason == WIFI_REASON_AUTH_FAIL || reason->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT) {
            atomic_store(&wifi_rejected, true);
        }
    }
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    esp_mqtt_event_handle_t report = data;
    switch (event) {
    case MQTT_EVENT_CONNECTED:
        atomic_fetch_add(&mqtt_session, 1);
        atomic_store(&mqtt_ready, true);
        break;
    case MQTT_EVENT_DISCONNECTED:
        atomic_store(&mqtt_ready, false);
        atomic_fetch_add(&mqtt_session, 1);
        break;
    case MQTT_EVENT_ERROR:
        if (report->error_handle &&
            report->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            atomic_store(&mqtt_rejected, true);
        }
        break;
    default:
        break;
    }
}

static void stop_mqtt(void)
{
    xSemaphoreTake(runtime_lock, portMAX_DELAY);
    publish_enabled = false;
    if (mqtt) {
        esp_mqtt_client_destroy(mqtt);
        mqtt = NULL;
    }
    atomic_store(&mqtt_ready, false);
    atomic_store(&mqtt_rejected, false);
    atomic_fetch_add(&mqtt_session, 1);
    xSemaphoreGive(runtime_lock);
}

static esp_err_t start_mqtt(const meter_config_t *config, bool validating)
{
    const esp_mqtt_client_config_t connection = {
        .broker.address.hostname = config->broker,
        .broker.address.transport = MQTT_TRANSPORT_OVER_TCP,
        .broker.address.port = config->port,
        .credentials.username = config->mqtt_user[0] ? config->mqtt_user : NULL,
        .credentials.authentication.password = config->mqtt_password[0] ? config->mqtt_password : NULL,
        .network.timeout_ms = 3000,
        .network.disable_auto_reconnect = validating,
    };
    xSemaphoreTake(runtime_lock, portMAX_DELAY);
    mqtt = esp_mqtt_client_init(&connection);
    esp_err_t result = mqtt ? esp_mqtt_client_register_event(mqtt, ESP_EVENT_ANY_ID, mqtt_event, NULL)
                            : ESP_ERR_NO_MEM;
    if (result == ESP_OK) {
        result = esp_mqtt_client_start(mqtt);
    }
    xSemaphoreGive(runtime_lock);
    if (result != ESP_OK) {
        stop_mqtt();
    }
    return result;
}

static esp_err_t configure_wifi(const meter_config_t *config)
{
    wifi_config_t station = {
        .sta.scan_method = WIFI_ALL_CHANNEL_SCAN,
        .sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL,
    };
    memcpy(station.sta.ssid, config->ssid, strlen(config->ssid));
    memcpy(station.sta.password, config->wifi_password, strlen(config->wifi_password));
    atomic_store(&wifi_ready, false);
    atomic_store(&wifi_rejected, false);
    return esp_wifi_set_config(WIFI_IF_STA, &station);
}

static void open_setup(void)
{
    dashboard_stop();
    stop_mqtt();
    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    portal_start(&saved);
    ESP_LOGI(TAG, "Setup active at 192.168.20.1");
}

static void validation_failed(const char *message)
{
    stop_mqtt();
    esp_wifi_disconnect();
    portal_validation_finished(message);
}

static esp_err_t store_candidate(void)
{
    esp_err_t result = nvs_set_blob(storage, "settings", &candidate, sizeof(candidate));
    return result == ESP_OK ? nvs_commit(storage) : result;
}

static bool setup_pressed(void)
{
    static TickType_t pressed_at;
    static bool held;
    static bool handled;
    if (gpio_get_level(GPIO_NUM_9)) {
        held = false;
        handled = false;
        return false;
    }
    if (!held) {
        held = true;
        pressed_at = xTaskGetTickCount();
    }
    if (!handled && xTaskGetTickCount() - pressed_at >= pdMS_TO_TICKS(3000)) {
        handled = true;
        return true;
    }
    return false;
}

static void start_netbios(void *arg)
{
    netbiosns_set_name(LAN_HOSTNAME);
    netbiosns_init();
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("solar_meter", NVS_READWRITE, &storage));
    size_t size = sizeof(saved);
    // The previous layout ended immediately before the two offset fields.
    const size_t legacy_size = offsetof(meter_config_t, calibration.voltage_offset);
    if (nvs_get_blob(storage, "settings", &saved, &size) != ESP_OK ||
        (size != sizeof(saved) && size != legacy_size)) {
        saved = defaults;
    } else if (size == legacy_size) {
        saved.calibration.voltage_offset = 0.0;
        saved.calibration.current_offset = 0.0;
    }

    readings = xQueueCreate(1, sizeof(measurement_t));
    runtime_lock = xSemaphoreCreateMutex();
    calibration_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(readings && runtime_lock && calibration_lock ? ESP_OK : ESP_ERR_NO_MEM);
    const gpio_config_t boot_button = {
        .pin_bit_mask = 1ULL << GPIO_NUM_9,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&boot_button));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *station = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_netif_set_hostname(station, LAN_HOSTNAME));
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();
    esp_err_t dhcp_status = esp_netif_dhcps_stop(ap);
    if (dhcp_status != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) ESP_ERROR_CHECK(dhcp_status);
    esp_netif_ip_info_t ap_ip = {0};
    IP4_ADDR(&ap_ip.ip, 192, 168, 20, 1);
    ap_ip.gw = ap_ip.ip;
    IP4_ADDR(&ap_ip.netmask, 255, 255, 255, 0);
    ESP_ERROR_CHECK(esp_netif_set_ip_info(ap, &ap_ip));
    esp_netif_dns_info_t ap_dns = {.ip = {.type = ESP_IPADDR_TYPE_V4, .u_addr.ip4 = ap_ip.ip}};
    ESP_ERROR_CHECK(esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &ap_dns));
    ESP_ERROR_CHECK(esp_netif_dhcps_start(ap));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(tcpip_callback(start_netbios, NULL) == ERR_OK ? ESP_OK : ESP_FAIL);
    // Keep the mains/USB-powered meter listening for access point beacons.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    measurement_start();
    ESP_ERROR_CHECK(xTaskCreate(publish_task, "publish", 4096, NULL, 4, NULL) == pdPASS
                        ? ESP_OK : ESP_ERR_NO_MEM);

    const TickType_t retry_interval = pdMS_TO_TICKS(3000);
    TickType_t attempt_started = xTaskGetTickCount();
    TickType_t last_retry = attempt_started - retry_interval;
    meter_mode_t mode = saved.ssid[0] ? RUN : SETUP;
    if (mode == SETUP) {
        open_setup();
    } else {
        ESP_ERROR_CHECK(configure_wifi(&saved));
        dashboard_start();
    }
    while (true) {
        TickType_t now = xTaskGetTickCount();
        bool button = setup_pressed();
        if (mode == RUN && button) {
            open_setup();
            mode = SETUP;
        }

        switch (mode) {
        case SETUP:
            if (portal_take_submission(&candidate)) {
                attempt_started = xTaskGetTickCount();
                last_retry = attempt_started;
                portal_set_status("Testing Wi-Fi…");
                if (configure_wifi(&candidate) == ESP_OK && esp_wifi_connect() == ESP_OK) {
                    mode = CHECK_WIFI;
                } else {
                    validation_failed("Wi-Fi connection could not start.");
                }
            }
            break;
        case CHECK_WIFI:
            if (atomic_load(&wifi_ready)) {
                attempt_started = xTaskGetTickCount();
                portal_set_status("Testing MQTT…");
                if (start_mqtt(&candidate, true) == ESP_OK) {
                    mode = CHECK_MQTT;
                } else {
                    validation_failed("MQTT connection could not start.");
                    mode = SETUP;
                }
            } else if (atomic_load(&wifi_rejected) || now - attempt_started >= pdMS_TO_TICKS(30000)) {
                validation_failed("Wi-Fi connection failed. Check the network name and password.");
                mode = SETUP;
            } else if (!atomic_load(&wifi_associated) && now - last_retry >= retry_interval) {
                esp_wifi_connect();
                last_retry = now;
            }
            break;
        case CHECK_MQTT:
            if (!atomic_load(&wifi_ready)) {
                validation_failed("Wi-Fi disconnected during MQTT validation.");
                mode = SETUP;
            } else if (atomic_load(&mqtt_ready)) {
                if (store_candidate() != ESP_OK) {
                    validation_failed("Could not save settings.");
                    mode = SETUP;
                    break;
                }
                stop_mqtt();
                xSemaphoreTake(runtime_lock, portMAX_DELAY);
                xSemaphoreTake(calibration_lock, portMAX_DELAY);
                saved = candidate;
                xSemaphoreGive(calibration_lock);
                xSemaphoreGive(runtime_lock);
                portal_validation_succeeded();
                attempt_started = xTaskGetTickCount();
                mode = SETUP_COMPLETE;
            } else if (atomic_load(&mqtt_rejected) || now - attempt_started >= pdMS_TO_TICKS(15000)) {
                validation_failed("MQTT connection failed. Check the broker, port, and credentials.");
                mode = SETUP;
            }
            break;
        case SETUP_COMPLETE:
            if (now - attempt_started >= pdMS_TO_TICKS(12000)) {
                portal_stop();
                ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
                dashboard_start();
                last_retry = xTaskGetTickCount() - retry_interval;
                mode = RUN;
            }
            break;
        case RUN:
            if (!atomic_load(&wifi_ready)) {
                if (mqtt) {
                    stop_mqtt();
                }
                if (now - last_retry >= retry_interval) {
                    if (!atomic_load(&wifi_associated)) {
                        esp_wifi_connect();
                        last_retry = now;
                    } else if (now - last_retry >= pdMS_TO_TICKS(20000)) {
                        esp_wifi_disconnect();
                        last_retry = now;
                    }
                }
            } else if (!mqtt && now - last_retry >= retry_interval) {
                if (start_mqtt(&saved, false) == ESP_OK) {
                    xSemaphoreTake(runtime_lock, portMAX_DELAY);
                    publish_enabled = true;
                    xSemaphoreGive(runtime_lock);
                }
                last_retry = now;
            }
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
