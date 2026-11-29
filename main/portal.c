#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "meter.h"
#include "web_assets.h"

#define SETUP_URL "http://192.168.20.1/"
#define FORM_LIMIT 4096

extern const char portal_html_start[] asm("_binary_portal_html_start");
static httpd_handle_t server;
static QueueHandle_t submissions;
static meter_config_t origin;
static atomic_bool busy;
static atomic_bool succeeded;
static atomic_bool dns_active;
static atomic_bool dns_running;
static _Atomic(const char *) status_text;

static int hex_value(char digit)
{
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    return -1;
}

static bool form_value(const char *body, const char *name, char *output, size_t capacity)
{
    size_t length = strlen(name);
    while (*body) {
        const char *end = strchr(body, '&');
        if (!end) end = body + strlen(body);
        if ((size_t)(end - body) > length && body[length] == '=' && !strncmp(body, name, length)) {
            body += length + 1;
            while (body < end) {
                unsigned char value = *body++;
                if (value == '+') {
                    value = ' ';
                } else if (value == '%') {
                    if (end - body < 2) return false;
                    int hi = hex_value(body[0]);
                    int lo = hex_value(body[1]);
                    if (hi < 0 || lo < 0) return false;
                    value = (hi << 4) | lo;
                    body += 2;
                }
                if (!value || capacity <= 1) return false;
                *output++ = value;
                --capacity;
            }
            *output = '\0';
            return true;
        }
        body = *end ? end + 1 : end;
    }
    return false;
}

static bool parse_decimal(const char *body, const char *field, double *number)
{
    char value[64];
    if (!form_value(body, field, value, sizeof(value)) || !value[0] ||
        strspn(value, "+-0123456789.eE") != strlen(value)) return false;
    char *end;
    *number = strtod(value, &end);
    return !*end && end != value && isfinite(*number);
}

const char *meter_parse_calibration(const char *body, meter_calibration_t *calibration)
{
    bool voltage_ok = parse_decimal(body, "voltage_gain", &calibration->voltage_gain) &&
                      calibration->voltage_gain > 0;
    bool current_ok = parse_decimal(body, "current_gain", &calibration->current_gain) &&
                      calibration->current_gain > 0;
    if (!voltage_ok && !current_ok) return "Voltage gain and current gain must be finite positive decimals.";
    if (!voltage_ok) return "Voltage gain must be a finite positive decimal.";
    if (!current_ok) return "Current gain must be a finite positive decimal.";

    voltage_ok = parse_decimal(body, "voltage_offset", &calibration->voltage_offset);
    current_ok = parse_decimal(body, "current_offset", &calibration->current_offset);
    if (!voltage_ok && !current_ok) return "Voltage offset and current offset must be finite decimals.";
    if (!voltage_ok) return "Voltage offset must be a finite decimal.";
    if (!current_ok) return "Current offset must be a finite decimal.";
    return NULL;
}

static const char *parse_submission(const char *body, meter_config_t *settings)
{
    char port[8];
    if (!form_value(body, "ssid", settings->ssid, sizeof(settings->ssid)) || !settings->ssid[0] ||
        !form_value(body, "wifi_password", settings->wifi_password, sizeof(settings->wifi_password))) {
        return "Check Wi-Fi network name and password.";
    }
    if (!form_value(body, "broker", settings->broker, sizeof(settings->broker)) ||
        !settings->broker[0] ||
        strspn(settings->broker, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-") !=
            strlen(settings->broker)) {
        return "Enter a broker hostname or IPv4 address.";
    }
    if (!form_value(body, "port", port, sizeof(port)) || strspn(port, "0123456789") != strlen(port)) {
        return "Enter an MQTT port from 1 to 65535.";
    }
    unsigned long port_number = port[0] ? strtoul(port, NULL, 10) : 1883;
    if (!port_number || port_number > UINT16_MAX) {
        return "Enter an MQTT port from 1 to 65535.";
    }
    settings->port = port_number;

    if (!form_value(body, "mqtt_user", settings->mqtt_user, sizeof(settings->mqtt_user)) ||
        !form_value(body, "mqtt_password", settings->mqtt_password, sizeof(settings->mqtt_password))) {
        return "Check MQTT username and password.";
    }
    if (!form_value(body, "topic", settings->topic, sizeof(settings->topic)) ||
        !settings->topic[0] || strpbrk(settings->topic, "+#")) {
        return "Enter a topic without MQTT wildcards.";
    }

    return meter_parse_calibration(body, &settings->calibration);
}

static esp_err_t receive_settings(httpd_req_t *request)
{
    if (request->content_len == 0 || request->content_len >= FORM_LIMIT) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid form size.");
    }
    char *body = malloc(request->content_len + 1);
    if (!body) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, NULL);
    size_t received = 0;
    while (received < request->content_len) {
        int count = httpd_req_recv(request, body + received, request->content_len - received);
        if (count <= 0) {
            free(body);
            return ESP_FAIL;
        }
        received += count;
    }
    body[received] = '\0';
    meter_config_t settings = {0};
    const char *error = parse_submission(body, &settings);
    free(body);
    if (error) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, error);
    if (atomic_exchange(&busy, true)) {
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request, "A connection test is already running.");
    }
    atomic_store(&status_text, "Testing settings…");
    xQueueOverwrite(submissions, &settings);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Testing settings…");
}

static esp_err_t send_field(httpd_req_t *request, const char *name, const char *value)
{
    static const char hex[] = "0123456789ABCDEF";
    char encoded[3 * sizeof(origin.broker) + 32];
    char *cursor = encoded + sprintf(encoded, "%s=", name);
    while (*value) {
        unsigned char byte = *value++;
        *cursor++ = '%';
        *cursor++ = hex[byte >> 4];
        *cursor++ = hex[byte & 15];
    }
    *cursor++ = '&';
    return httpd_resp_send_chunk(request, encoded, cursor - encoded);
}

static esp_err_t send_settings(httpd_req_t *request)
{
    char port[8], voltage_gain[32], current_gain[32], voltage_offset[32], current_offset[32];
    snprintf(port, sizeof(port), "%u", origin.port);
    snprintf(voltage_gain, sizeof(voltage_gain), "%.17g", origin.calibration.voltage_gain);
    snprintf(current_gain, sizeof(current_gain), "%.17g", origin.calibration.current_gain);
    snprintf(voltage_offset, sizeof(voltage_offset), "%.17g", origin.calibration.voltage_offset);
    snprintf(current_offset, sizeof(current_offset), "%.17g", origin.calibration.current_offset);
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_type(request, "text/plain");
    if (send_field(request, "ssid", origin.ssid) != ESP_OK ||
        send_field(request, "broker", origin.broker) != ESP_OK ||
        send_field(request, "mqtt_user", origin.mqtt_user) != ESP_OK ||
        send_field(request, "topic", origin.topic) != ESP_OK ||
        send_field(request, "port", port) != ESP_OK ||
        send_field(request, "voltage_gain", voltage_gain) != ESP_OK ||
        send_field(request, "current_gain", current_gain) != ESP_OK ||
        send_field(request, "voltage_offset", voltage_offset) != ESP_OK ||
        send_field(request, "current_offset", current_offset) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, NULL, 0);
}

static esp_err_t send_status(httpd_req_t *request)
{
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    if (atomic_load(&succeeded)) {
        httpd_resp_set_hdr(request, "X-Setup-Succeeded", "1");
    } else if (atomic_load(&busy)) {
        httpd_resp_set_status(request, "202 Accepted");
    }
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(request, atomic_load(&status_text));
}

static esp_err_t send_page(httpd_req_t *request)
{
    if (strcmp(request->uri, "/")) {
        httpd_resp_set_status(request, "302 Found");
        httpd_resp_set_hdr(request, "Location", SETUP_URL);
        return httpd_resp_sendstr(request, "Open " SETUP_URL);
    }
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, portal_html_start);
}

static esp_err_t accept_setup_client(httpd_handle_t handle, int socket_fd)
{
    struct sockaddr_storage local;
    socklen_t length = sizeof(local);
    if (getsockname(socket_fd, (struct sockaddr *)&local, &length) != 0) {
        return ESP_FAIL;
    }
    uint32_t address = inet_addr("192.168.20.1");
    if (local.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&local)->sin_addr.s_addr == address ? ESP_OK : ESP_FAIL;
    }
#if CONFIG_LWIP_IPV6
    if (local.ss_family == AF_INET6) {
        const struct in6_addr *ip = &((struct sockaddr_in6 *)&local)->sin6_addr;
        if (IN6_IS_ADDR_V4MAPPED(ip) && !memcmp(&ip->s6_addr[12], &address, sizeof(address))) {
            return ESP_OK;
        }
    }
#endif
    return ESP_FAIL;
}

static size_t dns_response(uint8_t *packet, size_t length)
{
    if (length < 17 || packet[2] & 0xf8 || packet[4] != 0 || packet[5] != 1) return 0;
    size_t end = 12;
    while (end < length && packet[end]) {
        if (packet[end] > 63) return 0;
        end += 1 + packet[end];
    }
    if (end + 5 > length) return 0;
    bool answer = packet[end + 1] == 0 && packet[end + 2] == 1 &&
                  packet[end + 3] == 0 && packet[end + 4] == 1;
    end += 5;
    packet[2] = 0x81;
    packet[3] = 0x80;
    memset(packet + 6, 0, 6);
    if (answer) {
        const uint8_t record[] = {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 168, 20, 1};
        packet[7] = 1;
        memcpy(packet + end, record, sizeof(record));
        end += sizeof(record);
    }
    return end;
}

static void dns_task(void *arg)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        .sin_addr.s_addr = inet_addr("192.168.20.1"),
    };
    const struct timeval timeout = {.tv_usec = 200000};
    if (fd >= 0 &&
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0 &&
        bind(fd, (const struct sockaddr *)&address, sizeof(address)) == 0) {
        while (atomic_load(&dns_active)) {
            uint8_t packet[528];
            struct sockaddr_in client;
            socklen_t client_size = sizeof(client);
            int length = recvfrom(fd, packet, 512, 0, (struct sockaddr *)&client, &client_size);
            if (length > 0) {
                size_t response = dns_response(packet, length);
                if (response) sendto(fd, packet, response, 0, (struct sockaddr *)&client, client_size);
            }
        }
    } else {
        ESP_LOGW("portal", "Could not start captive DNS (errno %d)", errno);
    }
    if (fd >= 0) close(fd);
    atomic_store(&dns_running, false);
    vTaskDelete(NULL);
}

void portal_start(const meter_config_t *saved)
{
    origin = *saved;
    if (!submissions) submissions = xQueueCreate(1, sizeof(meter_config_t));
    ESP_ERROR_CHECK(submissions ? ESP_OK : ESP_ERR_NO_MEM);
    xQueueReset(submissions);
    atomic_store(&busy, false);
    atomic_store(&succeeded, false);
    atomic_store(&status_text, "");

    wifi_config_t ap = {
        .ap.ssid = "SolarPowerMeter Setup",
        .ap.channel = 1,
        .ap.authmode = WIFI_AUTH_OPEN,
        .ap.max_connection = 4,
    };
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.open_fn = accept_setup_client;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    const httpd_uri_t routes[] = {
        meter_favicon_uri,
        {.uri = "/settings", .method = HTTP_GET, .handler = send_settings},
        {.uri = "/settings", .method = HTTP_POST, .handler = receive_settings},
        {.uri = "/status", .method = HTTP_GET, .handler = send_status},
        {.uri = "/*", .method = HTTP_GET, .handler = send_page},
    };
    for (size_t index = 0; index < sizeof(routes) / sizeof(routes[0]); ++index) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[index]));
    }
    atomic_store(&dns_active, true);
    atomic_store(&dns_running, true);
    ESP_ERROR_CHECK(xTaskCreate(dns_task, "captive_dns", 3072, NULL, 4, NULL) == pdPASS
                        ? ESP_OK : ESP_ERR_NO_MEM);
}

void portal_stop(void)
{
    httpd_stop(server);
    server = NULL;
    atomic_store(&dns_active, false);
    while (atomic_load(&dns_running)) vTaskDelay(1);
}

bool portal_take_submission(meter_config_t *candidate)
{
    return xQueueReceive(submissions, candidate, 0) == pdTRUE;
}

void portal_set_status(const char *status)
{
    atomic_store(&status_text, status);
}

void portal_validation_finished(const char *status)
{
    portal_set_status(status);
    atomic_store(&busy, false);
}

void portal_validation_succeeded(void)
{
    portal_set_status("Setup successful. Wi-Fi and MQTT connected, and your settings were saved. "
                      "Reconnect to your normal Wi-Fi when the setup network closes.");
    atomic_store(&succeeded, true);
}
