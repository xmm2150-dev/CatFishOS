/*
 * wifi_svc.h - Asynchronous kernel worker service for AR6005G Wi-Fi & IPv4.
 *
 * Runs blocking SPI/BMI firmware download, PBKDF2-SHA1 key derivation,
 * scan/connect polling loops, background MBOX0 RX polling, DHCPv4, ICMP ping,
 * DNS resolution, and TCP/HTTP requests on a dedicated low-priority SVC32
 * thread so IPC_PORT_SHELL and the UI remain completely responsive.
 */
#ifndef CATFISHOS_WIFI_SVC_H
#define CATFISHOS_WIFI_SVC_H

#include <stdint.h>

#define WIFI_SVC_OK       0
#define WIFI_SVC_ERR     (-1)
#define WIFI_SVC_BUSY    (-2)

enum wifi_pm_policy {
    WIFI_PM_AUTO = 0U,
    WIFI_PM_LOW  = 1U,
    WIFI_PM_PERF = 2U
};

int wifi_svc_init(void);
int wifi_svc_is_running(void);
int wifi_svc_is_busy(void);
int wifi_svc_hw_try_lock(int require_off);
void wifi_svc_hw_unlock(void);
int wifi_svc_has_saved_cred(const char *ssid);
uint32_t wifi_svc_get_saved(char out_ssids[][33], uint8_t *out_has_pass, uint32_t max_entries);
int wifi_svc_forget_cred(const char *ssid);

int wifi_svc_boot(uint32_t mode);
int wifi_svc_scan(const char *ssid);
int wifi_svc_connect(const char *ssid, const char *passphrase);
int wifi_svc_disconnect(void);
int wifi_svc_off(void);

int wifi_svc_dhcp(void);
int wifi_svc_ping(const char *host, uint32_t count);
int wifi_svc_ping6(const char *host, uint32_t count);
int wifi_svc_dns(const char *host);
int wifi_svc_dns6(const char *host);
int wifi_svc_http(const char *host, const char *path);
int wifi_svc_set_pm_policy(uint32_t policy);
uint32_t wifi_svc_get_pm_policy(void);

#endif /* CATFISHOS_WIFI_SVC_H */
