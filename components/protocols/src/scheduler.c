
#include "scheduler.h"

#include <esp_log.h>
#include <esp_netif_sntp.h>
#include <esp_sntp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/timers.h>
#include <nvs.h>
#include <time.h>

#include "evse.h"
#include "wifi.h"

#define NVS_NAMESPACE     "scheduler"
#define NVS_NTP_ENABLED   "ntp_en"
#define NVS_NTP_SERVER    "ntp_server"
#define NVS_NTP_FROM_DHCP "ntp_from_dhcp"
#define NVS_TIMEZONE      "timezone"
#define NVS_SCHEDULES     "schedules"

#define STATE_NONE 0
#define STATE_ON   1
#define STATE_OFF  2

#define DEFAULT_TIMEZONE "Etc/UTC"

static const char* TAG = "scheduler";

static nvs_handle nvs;

static SemaphoreHandle_t mutex;

static TimerHandle_t timer = NULL;

static char ntp_server[64];  // SNTP keeps a reference to this string

static uint8_t schedule_count = 0;

static scheduler_schedule_t* schedules = NULL;

static uint8_t* schedules_state = NULL;

static const char* tz_data[][2] = {
#include "tz_data.h"
    { NULL, NULL }
};

static const char* find_tz(const char* name)
{
    if (name != NULL) {
        int index = 0;
        while (true) {
            if (tz_data[index][0] == NULL) {
                return NULL;
            }
            if (strcmp(tz_data[index][0], name) == 0) {
                return tz_data[index][1];
            }
            index++;
        }
    }
    return NULL;
}

void ntp_sync_cb(struct timeval* tv)
{
    char buf[20];
    time_t now = tv->tv_sec;
    struct tm timeinfo = { 0 };
    localtime_r(&now, &timeinfo);
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &timeinfo);

    ESP_LOGI(TAG, "NTP sync: %s", buf);

    scheduler_execute_schedules();
}

static esp_err_t ntp_start(bool from_dhcp)
{
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(ntp_server);
    config.sync_cb = ntp_sync_cb;
    // without server only the server from DHCP is used
    config.num_of_servers = ntp_server[0] != '\0' ? 1 : 0;

    // forget the server of the previous config, also the one from DHCP
    esp_sntp_setserver(0, NULL);

#ifdef CONFIG_LWIP_DHCP_GET_NTP_SRV
    // the server from DHCP (option 42) replaces the configured server, when the DHCP server sends one
    config.server_from_dhcp = from_dhcp;
    if (!from_dhcp) {
        // esp_netif_sntp_init() only enables it
        esp_sntp_servermode_dhcp(false);
    }
#else
    if (from_dhcp) {
        ESP_LOGW(TAG, "NTP server from DHCP not available, enable CONFIG_LWIP_DHCP_GET_NTP_SRV");
    }
#endif

    esp_err_t ret = esp_netif_sntp_init(&config);

#ifdef CONFIG_LWIP_DHCP_GET_NTP_SRV
    if (ret == ESP_OK && from_dhcp) {
        // the server is taken from the next DHCP lease, renew the current one
        wifi_sta_renew_dhcp();
    }
#endif

    return ret;
}

static uint32_t ms_to_next_hour(void)
{
    time_t now = time(NULL);
    struct tm timeinfo = { 0 };
    localtime_r(&now, &timeinfo);

    uint32_t elapsed = (timeinfo.tm_min * 60) + timeinfo.tm_sec;
    uint32_t to_next_hour = 3600 - elapsed;

    return to_next_hour * 1000UL;
}

static void on_action(scheduler_action_t action)
{
    switch (action) {
    case SCHEDULER_ACTION_ENABLE:
        evse_set_enabled(true);
        break;
    case SCHEDULER_ACTION_AVAILABLE:
        evse_set_available(true);
        break;
    case SCHEDULER_ACTION_CHARGING_CURRENT_6A:
        evse_set_charging_current(60);
        break;
    case SCHEDULER_ACTION_CHARGING_CURRENT_8A:
        evse_set_charging_current(80);
        break;
    case SCHEDULER_ACTION_CHARGING_CURRENT_10A:
        evse_set_charging_current(100);
        break;
    }
}

static void off_action(scheduler_action_t action)
{
    switch (action) {
    case SCHEDULER_ACTION_ENABLE:
        evse_set_enabled(false);
        break;
    case SCHEDULER_ACTION_AVAILABLE:
        evse_set_available(false);
        break;
    case SCHEDULER_ACTION_CHARGING_CURRENT_6A:
    case SCHEDULER_ACTION_CHARGING_CURRENT_8A:
    case SCHEDULER_ACTION_CHARGING_CURRENT_10A:
        evse_set_charging_current(evse_get_default_charging_current());
        break;
    }
}

static void check_triggers(void)
{
    time_t now = time(NULL);
    struct tm timeinfo = { 0 };
    localtime_r(&now, &timeinfo);

    ESP_LOGD(TAG, "Check triggers %02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);

    for (int i = 0; i < schedule_count; i++) {
        uint32_t day = schedules[i].days.order[timeinfo.tm_wday];
        if (day & (1 << timeinfo.tm_hour)) {
            if (schedules_state[i] != STATE_ON) {
                ESP_LOGI(TAG, "Trigger %s scheduler %d", "on", i);
                on_action(schedules[i].action);
                schedules_state[i] = STATE_ON;
            }
        } else {
            if (schedules_state[i] != STATE_OFF) {
                ESP_LOGI(TAG, "Trigger %s scheduler %d", "off", i);
                off_action(schedules[i].action);
                schedules_state[i] = STATE_OFF;
            }
        }
    }
}

static void timer_callback(TimerHandle_t _timer)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    check_triggers();
    xSemaphoreGive(mutex);

    xTimerChangePeriod(timer, pdMS_TO_TICKS(ms_to_next_hour()), 0);
    xTimerStart(timer, 0);
}

void scheduler_init(void)
{
    ESP_ERROR_CHECK(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs));

    if (scheduler_is_ntp_enabled()) {
        scheduler_get_ntp_server(ntp_server, sizeof(ntp_server));
        bool from_dhcp = scheduler_is_ntp_from_dhcp();

        esp_err_t ret = ntp_start(from_dhcp);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "NTP init return %s", esp_err_to_name(ret));
        } else {
            ESP_LOGI(TAG, "NTP enabled, server '%s', from DHCP %s", ntp_server, from_dhcp ? "yes" : "no");
        }
    } else {
        ESP_LOGI(TAG, "NTP disabled");
    }

    char str[64];
    scheduler_get_timezone(str, sizeof(str));
    const char* tz = find_tz(str);
    if (tz) {
        setenv("TZ", tz, 1);
        tzset();
    } else {
        ESP_LOGW(TAG, "Unknown timezone %s", str);
    }

    size_t size = 0;
    nvs_get_blob(nvs, NVS_SCHEDULES, NULL, &size);
    if (size > 0) {
        if (size % sizeof(scheduler_schedule_t) > 0) {
            ESP_LOGW(TAG, "Schedules NVS incompatible size, schedules will be cleared");
        } else {
            schedule_count = size / sizeof(scheduler_schedule_t);
            schedules = (scheduler_schedule_t*)malloc(sizeof(scheduler_schedule_t) * schedule_count);
            nvs_get_blob(nvs, NVS_SCHEDULES, (void*)schedules, &size);

            schedules_state = (uint8_t*)realloc((void*)schedules_state, sizeof(uint8_t) * schedule_count);
            memset((void*)schedules_state, STATE_NONE, sizeof(uint8_t) * schedule_count);
        }
    }

    mutex = xSemaphoreCreateMutex();

    timer = xTimerCreate("scheduler", pdMS_TO_TICKS(1000), pdFALSE, NULL, timer_callback);
    xTimerStart(timer, 0);
}

void scheduler_execute_schedules(void)
{
    xTimerChangePeriod(timer, 1, 0);
}

uint8_t scheduler_get_schedule_count(void)
{
    return schedule_count;
}

scheduler_schedule_t* scheduler_get_schedules(void)
{
    return schedules;
}

void scheduler_set_schedule_config(const scheduler_schedule_t* _schedules, uint8_t _num_of_schedules)
{
    xSemaphoreTake(mutex, portMAX_DELAY);

    schedule_count = _num_of_schedules;
    if (schedule_count > 0) {
        schedules_state = (uint8_t*)realloc((void*)schedules_state, sizeof(uint8_t) * schedule_count);
        memset((void*)schedules_state, STATE_NONE, sizeof(uint8_t) * schedule_count);

        size_t size = sizeof(scheduler_schedule_t) * schedule_count;
        schedules = (scheduler_schedule_t*)realloc((void*)schedules, size);
        memcpy((void*)schedules, _schedules, size);
        nvs_set_blob(nvs, NVS_SCHEDULES, (void*)schedules, size);

        check_triggers();
    } else {
        free((void*)schedules_state);
        free((void*)schedules);
        nvs_erase_key(nvs, NVS_SCHEDULES);
    }

    nvs_commit(nvs);

    xSemaphoreGive(mutex);
}

bool scheduler_is_ntp_enabled(void)
{
    uint8_t value = false;
    nvs_get_u8(nvs, NVS_NTP_ENABLED, &value);
    return value;
}

void scheduler_get_ntp_server(char* value, size_t value_size)
{
    value[0] = '\0';
    nvs_get_str(nvs, NVS_NTP_SERVER, value, &value_size);
}

bool scheduler_is_ntp_from_dhcp(void)
{
    uint8_t value = false;
    nvs_get_u8(nvs, NVS_NTP_FROM_DHCP, &value);
    return value;
}

esp_err_t scheduler_set_ntp_config(bool enabled, const char* server, bool from_dhcp)
{
    esp_err_t ret = ESP_OK;

    esp_netif_sntp_deinit();
    if (enabled) {
        strlcpy(ntp_server, server, sizeof(ntp_server));
        ret = ntp_start(from_dhcp);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "SNTP init return %s", esp_err_to_name(ret));
        } else {
            ESP_LOGI(TAG, "NTP config changed: server '%s', from DHCP %s", server, from_dhcp ? "yes" : "no");
        }
    } else {
        ESP_LOGI(TAG, "NTP disabled");
    }

    if (ret == ESP_OK) {
        nvs_set_u8(nvs, NVS_NTP_ENABLED, enabled);
        nvs_set_str(nvs, NVS_NTP_SERVER, server);
        nvs_set_u8(nvs, NVS_NTP_FROM_DHCP, from_dhcp);
        nvs_commit(nvs);
    }

    return ret;
}

void scheduler_get_timezone(char* value, size_t value_size)
{
    size_t len = value_size;
    if (nvs_get_str(nvs, NVS_TIMEZONE, value, &len) != ESP_OK) {
        strlcpy(value, DEFAULT_TIMEZONE, value_size);
    }
}

esp_err_t scheduler_set_timezone(const char* value)
{
    const char* tz = find_tz(value);

    if (tz) {
        setenv("TZ", tz, 1);
        tzset();

        nvs_set_str(nvs, NVS_TIMEZONE, value);

        return ESP_OK;
    } else {
        ESP_LOGW(TAG, "Unknown timezone %s", value);

        return ESP_ERR_INVALID_ARG;
    }
}

const char* scheduler_action_to_str(scheduler_action_t action)
{
    switch (action) {
    case SCHEDULER_ACTION_AVAILABLE:
        return "available";
    case SCHEDULER_ACTION_CHARGING_CURRENT_6A:
        return "ch_cur_6a";
    case SCHEDULER_ACTION_CHARGING_CURRENT_8A:
        return "ch_cur_8a";
    case SCHEDULER_ACTION_CHARGING_CURRENT_10A:
        return "ch_cur_10a";
    default:
        return "enable";
    }
}

scheduler_action_t scheduler_str_to_action(const char* str)
{
    if (!strcmp(str, "available")) {
        return SCHEDULER_ACTION_AVAILABLE;
    }
    if (!strcmp(str, "ch_cur_6a")) {
        return SCHEDULER_ACTION_CHARGING_CURRENT_6A;
    }
    if (!strcmp(str, "ch_cur_8a")) {
        return SCHEDULER_ACTION_CHARGING_CURRENT_8A;
    }
    if (!strcmp(str, "ch_cur_10a")) {
        return SCHEDULER_ACTION_CHARGING_CURRENT_10A;
    }
    return SCHEDULER_ACTION_ENABLE;
}