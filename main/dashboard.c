#include <stdio.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "meter.h"
#include "web_assets.h"

extern const char dashboard_html_start[] asm("_binary_dashboard_html_start");
extern const char favicon_start[] asm("_binary_favicon_png_start");
extern const char favicon_end[] asm("_binary_favicon_png_end");
static httpd_handle_t server;

static esp_err_t send_favicon(httpd_req_t *request)
{
    httpd_resp_set_type(request, "image/png");
    httpd_resp_set_hdr(request, "Cache-Control", "public, max-age=86400");
    return httpd_resp_send(request, favicon_start, favicon_end - favicon_start);
}

const httpd_uri_t meter_favicon_uri = {
    .uri = "/favicon-sun.png",
    .method = HTTP_GET,
    .handler = send_favicon,
};

static esp_err_t show_dashboard(httpd_req_t *request)
{
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_sendstr(request, dashboard_html_start);
}

static esp_err_t send_reading(httpd_req_t *request)
{
    measurement_t reading;
    unsigned age_seconds;
    char response[192];
    if (meter_latest_reading(&reading, &age_seconds)) {
        snprintf(response, sizeof(response),
                 "{\"voltage_v\":%.10g,\"current_a\":%.10g,\"power_w\":%.10g,\"age_s\":%u}",
                 reading.voltage, reading.current, reading.power, age_seconds);
    } else {
        snprintf(response, sizeof(response), "null");
    }
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, response);
}

static esp_err_t send_calibration(httpd_req_t *request)
{
    meter_calibration_t calibration;
    char response[192];
    meter_measurement_settings(&calibration);
    snprintf(response, sizeof(response),
             "{\"voltage_gain\":%.17g,\"current_gain\":%.17g,\"voltage_offset\":%.17g,\"current_offset\":%.17g}",
             calibration.voltage_gain, calibration.current_gain,
             calibration.voltage_offset, calibration.current_offset);
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, response);
}

static esp_err_t save_calibration(httpd_req_t *request)
{
    char body[256];
    if (!request->content_len || request->content_len >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid calibration form.");
    }
    size_t length = 0;
    while (length < request->content_len) {
        int received = httpd_req_recv(request, body + length, request->content_len - length);
        if (received <= 0) {
            return ESP_FAIL;
        }
        length += received;
    }
    body[length] = '\0';

    meter_calibration_t calibration;
    const char *error = meter_parse_calibration(body, &calibration);
    if (error) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, error);
    }
    if (meter_save_calibration(&calibration) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save calibration.");
    }
    return httpd_resp_sendstr(request, "Calibration saved. The next reading will use the new values.");
}

void dashboard_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = show_dashboard},
        meter_favicon_uri,
        {.uri = "/api/reading", .method = HTTP_GET, .handler = send_reading},
        {.uri = "/api/calibration", .method = HTTP_GET, .handler = send_calibration},
        {.uri = "/api/calibration", .method = HTTP_PUT, .handler = save_calibration},
    };
    for (size_t index = 0; index < sizeof(routes) / sizeof(routes[0]); ++index) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[index]));
    }
}

void dashboard_stop(void)
{
    if (server) {
        ESP_ERROR_CHECK(httpd_stop(server));
        server = NULL;
    }
}
