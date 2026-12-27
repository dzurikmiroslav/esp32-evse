#ifndef WIFI_H_
#define WIFI_H_

#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/queue.h>

#define WIFI_SSID_SIZE     32
#define WIFI_PASSWORD_SIZE 64

#define WIFI_AP_CONNECTED_BIT  BIT0
#define WIFI_STA_CONNECTED_BIT BIT1

#define wifi_is_ap_connected()      ((xEventGroupGetBits(wifi_event_group) & WIFI_AP_CONNECTED_BIT) != 0)
#define wifi_is_sta_connected()     ((xEventGroupGetBits(wifi_event_group) & WIFI_STA_CONNECTED_BIT) != 0)
#define wifi_sta_wait_connect(time) ((xEventGroupWaitBits(wifi_event_group, WIFI_STA_CONNECTED_BIT, pdFALSE, pdFALSE, (time)) & WIFI_STA_CONNECTED_BIT) != 0)

/**
 * @brief WiFi event group WIFI_AP_CONNECTED_BIT | WIFI_STA_CONNECTED_BIT | WIFI_AP_MODE_BIT | WIFI_STA_MODE_BIT | WIFI_STA_SCAN_BIT
 *
 */
extern EventGroupHandle_t wifi_event_group;

/**
 * @brief Initialize WiFi
 *
 */
void wifi_init(void);

/**
 * @brief Set WiFi config
 *
 * @param enabled
 * @param ssid NULL value will be skiped, max length 32
 * @param password NULL value will be skiped, max length 64
 * @return esp_err_t
 */
esp_err_t wifi_set_config(bool enabled, const char* ssid, const char* password);

/**
 * @brief Get WiFi STA enabled, stored in NVS
 *
 * @return true
 * @return false
 */
bool wifi_is_enabled(void);

/**
 * @brief Scan AP entry
 *
 */
typedef struct wifi_scan_ap_entry_s {
    char* ssid;
    int8_t rssi;
    bool auth;

    SLIST_ENTRY(wifi_scan_ap_entry_s) entries;
} wifi_scan_ap_entry_t;

/**
 * @brief Scan AP list
 *
 * @return typedef
 */
typedef SLIST_HEAD(wifi_scan_ap_list_s, wifi_scan_ap_entry_s) wifi_scan_ap_list_t;

/**
 * @brief Scan AP, return AP list
 *
 * @return wifi_scan_ap_list_t*
 */
wifi_scan_ap_list_t* wifi_scan_aps(void);

/**
 * @brief Free AP list with all entries
 *
 * @param list
 */
void wifi_scan_aps_free(wifi_scan_ap_list_t* list);

/**
 * @brief Fee AP list entry
 *
 * @param entry
 */
void wifi_scan_aps_entry_free(wifi_scan_ap_entry_t* entry);

/**
 * @brief Get WiFi STA ssid, stored in NVS
 *
 * @param value
 * @param value_size
 */
void wifi_get_ssid(char* value, size_t value_size);

/**
 * @brief Get WiFi AP ssid
 *
 * @param value
 * @param value_size
 */
void wifi_get_ap_ssid(char* value, size_t value_size);

/**
 * @brief Get WiFi STA password, stored in NVS
 *
 * @param value
 * @param value_size
 */
void wifi_get_password(char* value, size_t value_size);

/**
 * @brief Get WiFi STA rssi
 *
 */
int8_t wifi_get_rssi(void);

/**
 * @brief Start WiFi AP mode
 *
 */
void wifi_ap_start(void);

/**
 * @brief Stop WiFi AP mode
 *
 */
void wifi_ap_stop(void);

/**
 * @brief Get WiFI ip address str
 *
 * @param ap true means AP, false means STA
 * @param value
 * @param value_size
 */
void wifi_get_ip(bool ap, char* value, size_t value_size);

/**
 * @brief Get WiFI map address str
 *
 * @param ap true means AP, false means STA
 * @param value
 * @param value_size
 */
void wifi_get_mac(bool ap, char* value, size_t value_size);

bool wifi_is_static_enabled(void);

void wifi_get_static_ip(char* value, size_t value_size);

void wifi_get_static_gateway(char* value, size_t value_size);

void wifi_get_static_netmask(char* value, size_t value_size);

void wifi_get_static_dns(char* value, size_t value_size);

esp_err_t wifi_set_static_config(bool enabled, const char* ip, const char* gateway, const char* netmask, const char* dns);

/**
 * @brief Renew the DHCP lease of STA, when it has one, so the options of the new lease are applied (e.g. NTP server)
 */
void wifi_sta_renew_dhcp(void);

bool wifi_is_ap_enabled(void);

bool wifi_is_sta_enabled(void);

#endif /* WIFI_H_ */
