#include "rg_system.h"
#include "rg_network.h"

#include <stdlib.h>
#include <string.h>

#define TRY(x)                           \
    if ((err = (x)) != ESP_OK)           \
    {                                    \
        RG_LOGE("%s = 0x%x\n", #x, err); \
        goto fail;                       \
    }

#define SETTING_WIFI_ENABLE   "Enable"
#define SETTING_WIFI_SLOT     "Slot"
#define SETTING_WIFI_SSID     "ssid"
#define SETTING_WIFI_PASSWORD "password"
#define SETTING_WIFI_CHANNEL  "channel"
#define SETTING_WIFI_MODE     "mode"

#ifdef RG_ENABLE_NETWORKING
#include <esp_idf_version.h>
#include <esp_http_client.h>
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include <esp_crt_bundle.h>
#endif
#include <esp_system.h>
#include <esp_sntp.h>
#include <esp_wifi.h>
#ifdef CONFIG_ESP_HOSTED_ENABLED
#include <esp_hosted.h>
#endif
#ifdef CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
#include <driver/gpio.h>
#endif
#include <esp_event.h>
#include <nvs_flash.h>
#include <lwip/err.h>
#include <lwip/sys.h>

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 1, 0)
#define esp_sntp_init sntp_init
#define esp_sntp_stop sntp_stop
#define esp_sntp_setoperatingmode sntp_setoperatingmode
#define esp_sntp_setservername sntp_setservername
#endif

static rg_network_state_t network_state = RG_NETWORK_DISABLED;
static rg_wifi_config_t wifi_config = {0};
static esp_netif_t *netif_sta, *netif_ap, *netif;
static bool network_stopping = false;
static bool wifi_driver_initialized = false;

static esp_err_t init_wifi_driver(void)
{
    if (wifi_driver_initialized)
        return ESP_OK;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK)
    {
#ifdef CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
        RG_LOGE("SDIO radio initialization failed: %s; CMD GPIO%d=%d, DAT0 GPIO%d=%d, DAT1 GPIO%d=%d",
                esp_err_to_name(err),
                CONFIG_ESP_HOSTED_SDIO_PIN_CMD, gpio_get_level(CONFIG_ESP_HOSTED_SDIO_PIN_CMD),
                CONFIG_ESP_HOSTED_SDIO_PIN_D0, gpio_get_level(CONFIG_ESP_HOSTED_SDIO_PIN_D0),
                CONFIG_ESP_HOSTED_SDIO_PIN_D1, gpio_get_level(CONFIG_ESP_HOSTED_SDIO_PIN_D1));
        gpio_dump_io_configuration(stdout,
            (1ULL << CONFIG_ESP_HOSTED_SDIO_PIN_CLK) | (1ULL << CONFIG_ESP_HOSTED_SDIO_PIN_CMD) |
            (1ULL << CONFIG_ESP_HOSTED_SDIO_PIN_D0) | (1ULL << CONFIG_ESP_HOSTED_SDIO_PIN_D1) |
            (1ULL << CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE));
#endif
        return err;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK)
    {
        esp_wifi_deinit();
        return err;
    }
    wifi_driver_initialized = true;
    return ESP_OK;
}

static void network_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT)
    {
        if (event_id == WIFI_EVENT_STA_STOP || event_id == WIFI_EVENT_AP_STOP)
        {
            network_state = RG_NETWORK_DISCONNECTED;
            RG_LOGI("Wifi stopped.");
        }
        else if (event_id == WIFI_EVENT_STA_START)
        {
            network_state = RG_NETWORK_CONNECTING;
            RG_LOGI("Connecting to '%s'...", wifi_config.ssid);
            if (!network_stopping)
                esp_wifi_connect();
        }
        else if (event_id == WIFI_EVENT_STA_DISCONNECTED)
        {
            const wifi_event_sta_disconnected_t *event = event_data;
            RG_LOGW("Wi-Fi station disconnected (reason=%u)", (unsigned)event->reason);
            rg_system_event(RG_EVENT_NETWORK_DISCONNECTED, NULL);
            if (network_stopping)
            {
                network_state = RG_NETWORK_DISCONNECTED;
                RG_LOGI("Disconnected from AP.");
            }
            else
            {
                network_state = RG_NETWORK_CONNECTING;
                RG_LOGW("Got disconnected from AP. Reconnecting...");
                esp_wifi_connect();
            }
        }
        else if (event_id == WIFI_EVENT_AP_START)
        {
            if (network_stopping)
                return;
            network_state = RG_NETWORK_CONNECTED;
            rg_network_t info = rg_network_get_info();
            RG_LOGI("Access point started! IP: %s", info.ip_addr);
            rg_system_event(RG_EVENT_NETWORK_CONNECTED, NULL);
        }
    }
    else if (event_base == IP_EVENT)
    {
        if (event_id == IP_EVENT_STA_GOT_IP)
        {
            if (network_stopping)
                return;
            network_state = RG_NETWORK_CONNECTED;
            rg_network_t info = rg_network_get_info();
            RG_LOGI("Connected! IP: %s, Chan: %d, RSSI: %d", info.ip_addr, info.channel, info.rssi);
            esp_sntp_stop();
            esp_sntp_init();
            rg_system_event(RG_EVENT_NETWORK_CONNECTED, NULL);
        }
        else if (event_id == IP_EVENT_AP_STAIPASSIGNED)
        {
            ip_event_ap_staipassigned_t* event = (ip_event_ap_staipassigned_t*) event_data;
            RG_LOGI("Access point assigned IP to client: "IPSTR, IP2STR(&event->ip));
        }
    }

    RG_LOGV("Event: %d %d\n", (int)event_base, (int)event_id);
}
#endif

#define CFG_KEY(key, slot) ({snprintf(key_buffer, sizeof(key_buffer), "%s%d", key, slot); key_buffer;})

bool rg_network_wifi_read_config(int slot, rg_wifi_config_t *out)
{
    if (slot < 0 || slot > 99)
        return false;

    rg_wifi_config_t config = {0};
    char key_buffer[64] = {0};
    char *ptr;

    RG_LOGD("Looking for '%s' (slot %d)", CFG_KEY(SETTING_WIFI_SSID, slot), slot);

    if ((ptr = rg_settings_get_string(NS_WIFI, CFG_KEY(SETTING_WIFI_SSID, slot), NULL)))
        memccpy(config.ssid, ptr, 0, 32), free(ptr);
    if ((ptr = rg_settings_get_string(NS_WIFI, CFG_KEY(SETTING_WIFI_PASSWORD, slot), NULL)))
        memccpy(config.password, ptr, 0, 64), free(ptr);
    config.channel = rg_settings_get_number(NS_WIFI, CFG_KEY(SETTING_WIFI_CHANNEL, slot), 0);
    config.ap_mode = rg_settings_get_number(NS_WIFI, CFG_KEY(SETTING_WIFI_MODE, slot), 0);

    if (!config.ssid[0] && slot == 0)
    {
        RG_LOGD("Looking for '%s' (slot %d)", SETTING_WIFI_SSID, slot);
        if ((ptr = rg_settings_get_string(NS_WIFI, SETTING_WIFI_SSID, NULL)))
            memccpy(config.ssid, ptr, 0, 32), free(ptr);
        if ((ptr = rg_settings_get_string(NS_WIFI, SETTING_WIFI_PASSWORD, NULL)))
            memccpy(config.password, ptr, 0, 64), free(ptr);
        config.channel = rg_settings_get_number(NS_WIFI, SETTING_WIFI_CHANNEL, 0);
        config.ap_mode = rg_settings_get_number(NS_WIFI, SETTING_WIFI_MODE, 0);
    }

    if (!config.ssid[0])
        return false;

    *out = config;
    return true;
}

bool rg_network_wifi_write_config(int slot, const rg_wifi_config_t *config)
{
    if (slot < 0 || slot > 99 || !config)
        return false;

    RG_LOGD("Writing config to slot %d", slot);

    char key_buffer[64] = {0};
    rg_settings_set_string(NS_WIFI, CFG_KEY(SETTING_WIFI_SSID, slot), config->ssid);
    rg_settings_set_string(NS_WIFI, CFG_KEY(SETTING_WIFI_PASSWORD, slot), config->password);
    rg_settings_set_number(NS_WIFI, CFG_KEY(SETTING_WIFI_CHANNEL, slot), config->channel);
    rg_settings_set_number(NS_WIFI, CFG_KEY(SETTING_WIFI_MODE, slot), config->ap_mode);

    return true;
}

bool rg_network_wifi_delete_config(int slot)
{
    if (slot < 0 || slot > 99)
        return false;

    RG_LOGD("Deleting config in slot %d", slot);

    char key_buffer[64] = {0};
    rg_settings_delete(NS_WIFI, CFG_KEY(SETTING_WIFI_SSID, slot));
    rg_settings_delete(NS_WIFI, CFG_KEY(SETTING_WIFI_PASSWORD, slot));
    rg_settings_delete(NS_WIFI, CFG_KEY(SETTING_WIFI_CHANNEL, slot));
    rg_settings_delete(NS_WIFI, CFG_KEY(SETTING_WIFI_MODE, slot));

    return true;
}

bool rg_network_wifi_set_config(const rg_wifi_config_t *config)
{
#ifdef RG_ENABLE_NETWORKING
    if (config)
        memcpy(&wifi_config, config, sizeof(wifi_config));
    else
        memset(&wifi_config, 0, sizeof(wifi_config));
    return true;
#else
    return false;
#endif
}

bool rg_network_wifi_start(void)
{
#ifdef RG_ENABLE_NETWORKING
    RG_ASSERT(network_state > RG_NETWORK_DISABLED, "Please call rg_network_init() first");
    wifi_config_t config = {0};
    esp_err_t err;

    if (!wifi_config.ssid[0])
    {
        RG_LOGW("Can't start wifi: No SSID has been configured.\n");
        return false;
    }

    network_stopping = false;

    // A hosted radio may not be wired yet. Contact it only when Wi-Fi is enabled.
    TRY(init_wifi_driver());

    if (wifi_config.ap_mode)
    {
        netif = netif_ap;
        memcpy(config.ap.ssid, wifi_config.ssid, 32);
        memcpy(config.ap.password, wifi_config.password, 64);
        config.ap.authmode = wifi_config.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        config.ap.channel = wifi_config.channel;
        config.ap.max_connection = 1;
        TRY(esp_wifi_set_mode(WIFI_MODE_AP));
        TRY(esp_wifi_set_config(WIFI_IF_AP, &config));
        TRY(esp_wifi_start());
    }
    else
    {
        netif = netif_sta;
        memcpy(config.sta.ssid, wifi_config.ssid, 32);
        memcpy(config.sta.password, wifi_config.password, 64);
        config.sta.channel = wifi_config.channel;
        TRY(esp_wifi_set_mode(WIFI_MODE_STA));
        TRY(esp_wifi_set_config(WIFI_IF_STA, &config));
        TRY(esp_wifi_start());
        // esp_wifi defaults to WIFI_PS_MIN_MODEM, where the radio sleeps between beacons. That adds
        // up to a beacon interval of latency to every round trip, which is brutal for TCP and was a
        // large part of why a firmware download crawled along at 20 KB/s. Wi-Fi here is only ever on
        // because the user asked for something over the network, so throughput wins over the idle
        // power that sleeping would have saved.
        //
        // Not fatal: a driver that refuses the request still gives a working (if slower) connection,
        // and failing the whole connect over it would be a poor trade.
        wifi_ps_type_t power = WIFI_PS_NONE;
#ifdef CONFIG_RG_BLUETOOTH
        if (strcmp(rg_system_get_app()->name, "launcher") && rg_settings_get_number("Controllers", "WiFi", 0) == 2)
            power = WIFI_PS_MIN_MODEM;
#endif
        if ((err = esp_wifi_set_ps(power)) != ESP_OK)
            RG_LOGW("Could not disable Wi-Fi power save: 0x%x", err);
    }
    return true;
fail:
#endif
    return false;
}

void rg_network_wifi_stop(void)
{
#ifdef RG_ENABLE_NETWORKING
    RG_ASSERT(network_state > RG_NETWORK_DISABLED, "Please call rg_network_init() first");
    network_stopping = true;
    if (wifi_driver_initialized)
        esp_wifi_stop();
    netif = NULL;
#endif
}

rg_network_t rg_network_get_info(void)
{
    rg_network_t info = {0};
#ifdef RG_ENABLE_NETWORKING
    info.ap_mode = wifi_config.ap_mode;
    if (netif)
    {
        memcpy(info.name, wifi_config.ssid, 32);
        info.channel = wifi_config.channel;
        esp_netif_ip_info_t ip_info;
        if (esp_netif_get_ip_info(netif, &ip_info) == ESP_OK)
            snprintf(info.ip_addr, 16, IPSTR, IP2STR(&ip_info.ip));
        wifi_ap_record_t ap_info;
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK)
        {
            memcpy(info.name, ap_info.ssid, 32);
            info.channel = ap_info.primary;
            info.rssi = ap_info.rssi;
        }
    }
    info.state = network_state;
#endif
    return info;
}

void rg_network_deinit(void)
{
#ifdef RG_ENABLE_NETWORKING
    if (network_state == RG_NETWORK_DISABLED)
        return;
    network_stopping = true;
    esp_sntp_stop();
    esp_event_handler_unregister(IP_EVENT, ESP_EVENT_ANY_ID, &network_event_handler);
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &network_event_handler);
    if (wifi_driver_initialized)
    {
        esp_wifi_stop();
        esp_wifi_deinit();
        wifi_driver_initialized = false;
    }
    netif = netif_ap = netif_sta = NULL;
    network_state = RG_NETWORK_DISABLED;
#endif
}

#if defined(CONFIG_ESP_HOSTED_ENABLED) && defined(RG_ENABLE_NETWORKING)
bool rg_network_hosted_init(void)
{
    static bool ready;
    if (ready)
        return true;
    esp_err_t err;
#ifdef CONFIG_ESP_HOSTED_ENABLED
    // Initialize the local transport after the runtime is ready, rather than
    // in ESP-Hosted's global constructor. This does not contact the radio.
    // Keep the card I/O rail powered on boards that use a software-managed LDO.
    if (!rg_storage_init_sdcard_power())
        goto fail;
    TRY(esp_hosted_init());
#ifdef CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
    // Assist prototype wiring. Fit the companion's external CMD/DAT pull-ups
    // for reliable operation, including unused data lines in 1-bit mode.
    TRY(gpio_pullup_en(CONFIG_ESP_HOSTED_SDIO_PIN_CMD));
    TRY(gpio_pullup_en(CONFIG_ESP_HOSTED_SDIO_PIN_D0));
    TRY(gpio_pullup_en(CONFIG_ESP_HOSTED_SDIO_PIN_D1));
    TRY(gpio_input_enable(CONFIG_ESP_HOSTED_SDIO_PIN_D1));
#endif
#endif
    ready = true;
    return true;
fail:
    return false;
}
#endif

bool rg_network_init(void)
{
#ifdef RG_ENABLE_NETWORKING
    if (network_state > RG_NETWORK_DISABLED)
        return true;
    network_state = RG_NETWORK_DISCONNECTED;
    network_stopping = false;

    // Init event loop first
    esp_err_t err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        goto fail;
    TRY(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &network_event_handler, NULL));
    TRY(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, &network_event_handler, NULL));

    // Then TCP stack
    TRY(esp_netif_init());
#ifdef CONFIG_ESP_HOSTED_ENABLED
    if (!rg_network_hosted_init())
        goto fail;
#endif
    netif_sta = esp_netif_create_default_wifi_sta();
    netif_ap = esp_netif_create_default_wifi_ap();

    esp_netif_set_hostname(netif_sta, RG_TARGET_NAME);
    esp_netif_set_hostname(netif_ap, RG_TARGET_NAME);

    // Wifi may use nvs for calibration data
#ifdef CONFIG_RG_BLUETOOTH
    if (nvs_flash_init() != ESP_OK)
        goto fail;
#else
    if (nvs_flash_init() != ESP_OK && nvs_flash_erase() == ESP_OK)
        nvs_flash_init();
#endif

    // Initialize wifi driver (it won't enable the radio yet)
#ifndef CONFIG_ESP_WIFI_REMOTE_ENABLED
    TRY(init_wifi_driver());
#endif

    // Setup SNTP client but don't query it yet
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    // esp_sntp_init();

    // Load the user's chosen config profile, if any
    int slot = rg_settings_get_number(NS_WIFI, SETTING_WIFI_SLOT, 0);
    rg_network_wifi_read_config(slot, &wifi_config);

    // Auto-start?
#ifdef CONFIG_RG_BLUETOOTH
    if (!rg_system_get_app()->isLauncher && rg_settings_get_number("Controllers", "WiFi", 0) != 1)
        return true;
#endif
    if (rg_settings_get_boolean(NS_WIFI, SETTING_WIFI_ENABLE, false))
        rg_network_wifi_start();

    return true;
fail:
    network_state = RG_NETWORK_DISABLED;
#else
    RG_LOGE("Network was disabled at build time!\n");
#endif
    return false;
}

#ifdef RG_ENABLE_NETWORKING
static esp_err_t http_event_handler(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_HEADER)
        return ESP_OK;

    rg_http_req_t *req = event->user_data;
    if (req && req->config.on_header && event->header_key)
        req->config.on_header(event->header_key, event->header_value ?: "",
                              req->config.on_header_arg);
    return ESP_OK;
}
#endif

rg_http_req_t *rg_network_http_open(const char *url, const rg_http_cfg_t *cfg)
{
    RG_ASSERT_ARG(url != NULL);
#ifdef RG_ENABLE_NETWORKING
    rg_http_req_t *req = calloc(1, sizeof(rg_http_req_t));
    if (!req)
    {
        RG_LOGE("Out of memory");
        return NULL;
    }

    req->config = cfg ? *cfg : (rg_http_cfg_t)RG_HTTP_DEFAULT_CONFIG();
#ifndef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    if (req->config.verify_server)
    {
        RG_LOGE("Verified HTTPS requires the certificate bundle");
        free(req);
        return NULL;
    }
#endif
    req->client = esp_http_client_init(&(esp_http_client_config_t){
        .url = url,
        .buffer_size = req->config.buffer_size > 0 ? req->config.buffer_size : 4096,
        .buffer_size_tx = 1024,
        .method = req->config.post_data ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .timeout_ms = req->config.timeout_ms,
        .event_handler = req->config.on_header ? http_event_handler : NULL,
        .user_data = req,
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
    });

    if (!req->client)
    {
        RG_LOGE("Error creating client");
        goto fail;
    }

    for (const rg_http_header_t *header = req->config.headers; header && header->name; ++header)
        esp_http_client_set_header(req->client, header->name, header->value ?: "");

try_again:
    if (req->config.verify_server && esp_http_client_get_transport_type(req->client) != HTTP_TRANSPORT_OVER_SSL)
    {
        RG_LOGE("Refusing an unencrypted firmware request or redirect");
        goto fail;
    }
    if (esp_http_client_open(req->client, req->config.post_len) != ESP_OK)
    {
        RG_LOGE("Error opening connection");
        goto fail;
    }

    if (req->config.post_data)
    {
        esp_http_client_write(req->client, req->config.post_data, req->config.post_len);
        // Check for errors?
    }

    if (esp_http_client_fetch_headers(req->client) < 0)
    {
        RG_LOGE("Error fetching headers");
        goto fail;
    }

    req->status_code = esp_http_client_get_status_code(req->client);
    req->content_length = esp_http_client_get_content_length(req->client);

    // We must handle redirections manually because we're not using esp_http_client_perform.
    // 303/307/308 matter for streaming: CDNs hand out signed per-session URLs that way.
    if (req->status_code == 301 || req->status_code == 302 || req->status_code == 303 ||
        req->status_code == 307 || req->status_code == 308)
    {
        if (req->redirections < req->config.max_redirections)
        {
            esp_http_client_set_redirection(req->client);
            esp_http_client_close(req->client);
            req->redirections++;
            goto try_again;
        }
    }

    return req;

fail:
    esp_http_client_cleanup(req->client);
    free(req);
#endif
    return NULL;
}

int rg_network_http_read(rg_http_req_t *req, void *buffer, size_t buffer_len)
{
    RG_ASSERT_ARG(req && buffer);
#ifdef RG_ENABLE_NETWORKING
    // if (req->content_length >= 0 && req->received_bytes >= req->content_length)
    //     return 0;
    int len = esp_http_client_read_response(req->client, buffer, buffer_len);
    if (len > 0)
        req->received_bytes += len;
    else
        esp_http_client_close(req->client);
    return len;
#else
    return -1;
#endif
}

void rg_network_http_close(rg_http_req_t *req)
{
#ifdef RG_ENABLE_NETWORKING
    if (req == NULL)
        return;
    esp_http_client_cleanup(req->client);
    req->client = NULL;
    free(req);
#endif
}
