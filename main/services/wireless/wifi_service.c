/**
    wifi_service.c : Hotspotter Wi-Fi observation and station service
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "wifi_service.h"

#include "services/memory/memory.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "lwip/etharp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#include <string.h>

#define PASSIVE_SCAN_DWELL_MS 200U
#define HIDDEN_IDENTITY_MAX HOTSPOTTER_WIFI_SCAN_MAX_RESULTS
#define IEEE80211_MGMT_HEADER_LENGTH 24U
#define IEEE80211_PROBE_RESPONSE_FIXED_LENGTH 12U
#define IEEE80211_SSID_ELEMENT_ID 0U

typedef struct
{
    uint8_t bssid[ 6 ];
    char ssid[ HOTSPOTTER_WIFI_SSID_MAX_LENGTH + 1U ];
} hidden_identity_t;

static portMUX_TYPE state_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE hidden_identity_lock = portMUX_INITIALIZER_UNLOCKED;
static hidden_identity_t hidden_identities[ HIDDEN_IDENTITY_MAX ];
static size_t hidden_identity_count;
static hotspotter_wifi_ap_t *scan_results;
static wifi_ap_record_t *scan_record_scratch;
static size_t scan_result_count;
static hotspotter_wifi_status_t status;
static bool initialized;
static bool disconnect_requested;
static bool sniffer_enabled;
static esp_netif_t *station_netif;
static volatile wifi_service_frame_sink_t frame_sink;
static uint8_t factory_mac[ 6 ];
static uint8_t current_mac[ 6 ];
static bool factory_mac_valid;

/*
 * Hidden-SSID identity capture uses promiscuous management-frame reception during passive
 * scans. Scans run back to back, so the sniffer stays enabled between them and is turned
 * off only before station association; toggling it per scan only produced driver log noise.
 * Called from the service's API task only (never from the Wi-Fi event task).
 */
static esp_err_t set_sniffer( bool a_enabled )
{
    if( sniffer_enabled == a_enabled )
        return ESP_OK;

    const esp_err_t result = esp_wifi_set_promiscuous( a_enabled );
    if( ESP_OK == result )
        sniffer_enabled = a_enabled;
    return result;
}

static wifi_auth_mode_t minimum_auth_mode( wifi_auth_mode_t a_expected )
{
    switch( a_expected )
    {
        case WIFI_AUTH_WPA_WPA2_PSK:
        case WIFI_AUTH_WPA2_WPA3_PSK:
            /* Transition modes: accept the weaker member the AP also advertises. */
            return WIFI_AUTH_WPA2_PSK;
        default:
            return a_expected;
    }
}

static bool parse_probe_response_identity( const uint8_t *a_frame,
                                           size_t a_length,
                                           hidden_identity_t *a_identity )
{
    if( NULL == a_frame || NULL == a_identity )
        return false;

    const size_t fixed_length =
        IEEE80211_MGMT_HEADER_LENGTH + IEEE80211_PROBE_RESPONSE_FIXED_LENGTH;
    if( a_length < fixed_length + 2U || 0x50U != ( a_frame[ 0 ] & 0xFCU ) )
        return false;

    const uint8_t *source = &a_frame[ 10 ];
    const uint8_t *bssid = &a_frame[ 16 ];
    if( 0 != memcmp( source, bssid, sizeof( a_identity->bssid ) ) )
        return false;

    size_t offset = fixed_length;
    while( offset + 2U <= a_length )
    {
        const uint8_t element_id = a_frame[ offset ];
        const size_t element_length = a_frame[ offset + 1U ];
        offset += 2U;
        if( offset + element_length > a_length )
            return false;

        if( IEEE80211_SSID_ELEMENT_ID == element_id )
        {
            if( 0U == element_length || element_length > HOTSPOTTER_WIFI_SSID_MAX_LENGTH )
                return false;
            if( NULL != memchr( &a_frame[ offset ], '\0', element_length ) )
                return false;

            memset( a_identity, 0, sizeof( *a_identity ) );
            memcpy( a_identity->bssid, bssid, sizeof( a_identity->bssid ) );
            memcpy( a_identity->ssid, &a_frame[ offset ], element_length );
            return true;
        }
        offset += element_length;
    }

    return false;
}

static void record_hidden_identity( const hidden_identity_t *a_identity )
{
    if( NULL == a_identity )
        return;

    portENTER_CRITICAL( &hidden_identity_lock );
    for( size_t index = 0U; index < hidden_identity_count; ++index )
    {
        if( 0 == memcmp( hidden_identities[ index ].bssid,
                         a_identity->bssid,
                         sizeof( a_identity->bssid ) ) )
        {
            hidden_identities[ index ] = *a_identity;
            portEXIT_CRITICAL( &hidden_identity_lock );
            return;
        }
    }

    if( hidden_identity_count < HIDDEN_IDENTITY_MAX )
        hidden_identities[ hidden_identity_count++ ] = *a_identity;
    portEXIT_CRITICAL( &hidden_identity_lock );
}

static void promiscuous_rx( void *a_buffer, wifi_promiscuous_pkt_type_t a_type )
{
    if( NULL == a_buffer )
        return;
    const wifi_service_frame_sink_t sink = frame_sink;
    if( NULL != sink )
        sink( a_buffer, (int)a_type );
    if( WIFI_PKT_MGMT != a_type )
        return;

    const wifi_promiscuous_pkt_t *packet = a_buffer;
    hidden_identity_t identity;
    if( parse_probe_response_identity( packet->payload, packet->rx_ctrl.sig_len, &identity ) )
        record_hidden_identity( &identity );
}

static void reset_hidden_identities( void )
{
    portENTER_CRITICAL( &hidden_identity_lock );
    hidden_identity_count = 0U;
    portEXIT_CRITICAL( &hidden_identity_lock );
}

static void apply_hidden_identities( wifi_ap_record_t *a_records, size_t a_count )
{
    if( NULL == a_records || 0U == a_count )
        return;

    portENTER_CRITICAL( &hidden_identity_lock );
    for( size_t record = 0U; record < a_count; ++record )
    {
        wifi_ap_record_t *ap = &a_records[ record ];
        if( '\0' != ap->ssid[ 0 ] )
            continue;

        for( size_t identity = 0U; identity < hidden_identity_count; ++identity )
        {
            if( 0 != memcmp( ap->bssid, hidden_identities[ identity ].bssid, sizeof( ap->bssid ) ) )
                continue;

            const size_t length =
                strnlen( hidden_identities[ identity ].ssid, HOTSPOTTER_WIFI_SSID_MAX_LENGTH );
            memcpy( ap->ssid, hidden_identities[ identity ].ssid, length );
            break;
        }
    }
    hidden_identity_count = 0U;
    portEXIT_CRITICAL( &hidden_identity_lock );
}

static void set_state( hotspotter_wifi_state_t a_state, int32_t a_reason )
{
    portENTER_CRITICAL( &state_lock );
    status.state = a_state;
    status.disconnect_reason = a_reason;
    portEXIT_CRITICAL( &state_lock );
}

static void capture_scan_results( void )
{
    if( NULL == scan_record_scratch )
    {
        set_state( HOTSPOTTER_WIFI_FAILED, ESP_ERR_NO_MEM );
        return;
    }

    uint16_t count = HOTSPOTTER_WIFI_SCAN_MAX_RESULTS;
    memset(
        scan_record_scratch, 0, HOTSPOTTER_WIFI_SCAN_MAX_RESULTS * sizeof( *scan_record_scratch ) );

    if( ESP_OK != esp_wifi_scan_get_ap_records( &count, scan_record_scratch ) )
    {
        set_state( HOTSPOTTER_WIFI_FAILED, ESP_FAIL );
        return;
    }

    apply_hidden_identities( scan_record_scratch, count );

    portENTER_CRITICAL( &state_lock );
    scan_result_count = count;
    for( size_t index = 0U; index < scan_result_count; ++index )
    {
        hotspotter_wifi_ap_t *out = &scan_results[ index ];
        const wifi_ap_record_t *in = &scan_record_scratch[ index ];
        memset( out, 0, sizeof( *out ) );
        memcpy( out->ssid, in->ssid, HOTSPOTTER_WIFI_SSID_MAX_LENGTH );
        memcpy( out->bssid, in->bssid, sizeof( out->bssid ) );
        out->rssi_dbm = in->rssi;
        out->channel = in->primary;
        out->auth_mode = in->authmode;
    }
    ++status.scan_generation;
    status.state = HOTSPOTTER_WIFI_IDLE;
    status.disconnect_reason = 0;
    portEXIT_CRITICAL( &state_lock );
}

static void wifi_event( void *a_arg, esp_event_base_t a_base, int32_t a_id, void *a_data )
{
    (void)a_arg;

    if( WIFI_EVENT == a_base )
    {
        if( WIFI_EVENT_SCAN_DONE == a_id )
        {
            capture_scan_results();
        }
        else if( WIFI_EVENT_STA_CONNECTED == a_id )
        {
            wifi_event_sta_connected_t *event = a_data;
            portENTER_CRITICAL( &state_lock );
            status.state = HOTSPOTTER_WIFI_CONNECTING;
            if( NULL != event )
            {
                memcpy( status.bssid, event->bssid, sizeof( status.bssid ) );
            }
            portEXIT_CRITICAL( &state_lock );
        }
        else if( WIFI_EVENT_STA_DISCONNECTED == a_id )
        {
            wifi_event_sta_disconnected_t *event = a_data;
            const int32_t reason = NULL != event ? event->reason : 0;
            portENTER_CRITICAL( &state_lock );
            status.ipv4_address = 0U;
            status.ipv4_netmask = 0U;
            status.ipv4_gateway = 0U;
            status.dns_main = 0U;
            status.dns_backup = 0U;
            status.dns_fallback = 0U;
            status.disconnect_reason = reason;
            status.state = disconnect_requested ? HOTSPOTTER_WIFI_IDLE : HOTSPOTTER_WIFI_FAILED;
            disconnect_requested = false;
            portEXIT_CRITICAL( &state_lock );
        }
    }
    else if( IP_EVENT == a_base && IP_EVENT_STA_GOT_IP == a_id )
    {
        ip_event_got_ip_t *event = a_data;
        uint32_t dns_main = 0U;
        uint32_t dns_backup = 0U;
        uint32_t dns_fallback = 0U;
        esp_netif_t *netif =
            NULL != event && NULL != event->esp_netif ? event->esp_netif : station_netif;

        if( NULL != netif )
        {
            esp_netif_dns_info_t dns;
            if( ESP_OK == esp_netif_get_dns_info( netif, ESP_NETIF_DNS_MAIN, &dns ) &&
                ESP_IPADDR_TYPE_V4 == dns.ip.type )
                dns_main = dns.ip.u_addr.ip4.addr;
            if( ESP_OK == esp_netif_get_dns_info( netif, ESP_NETIF_DNS_BACKUP, &dns ) &&
                ESP_IPADDR_TYPE_V4 == dns.ip.type )
                dns_backup = dns.ip.u_addr.ip4.addr;
            if( ESP_OK == esp_netif_get_dns_info( netif, ESP_NETIF_DNS_FALLBACK, &dns ) &&
                ESP_IPADDR_TYPE_V4 == dns.ip.type )
                dns_fallback = dns.ip.u_addr.ip4.addr;
        }

        portENTER_CRITICAL( &state_lock );
        status.state = HOTSPOTTER_WIFI_CONNECTED;
        status.ipv4_address = NULL != event ? event->ip_info.ip.addr : 0U;
        status.ipv4_netmask = NULL != event ? event->ip_info.netmask.addr : 0U;
        status.ipv4_gateway = NULL != event ? event->ip_info.gw.addr : 0U;
        status.dns_main = dns_main;
        status.dns_backup = dns_backup;
        status.dns_fallback = dns_fallback;
        status.disconnect_reason = 0;
        portEXIT_CRITICAL( &state_lock );
    }
}

esp_err_t wifi_service_init( void )
{
    if( initialized )
    {
        return ESP_OK;
    }

    scan_results = memory_calloc(
        MEMORY_OWNER_WIFI, HOTSPOTTER_WIFI_SCAN_MAX_RESULTS, sizeof( *scan_results ) );
    scan_record_scratch = memory_calloc(
        MEMORY_OWNER_WIFI, HOTSPOTTER_WIFI_SCAN_MAX_RESULTS, sizeof( *scan_record_scratch ) );
    if( NULL == scan_results || NULL == scan_record_scratch )
    {
        (void)memory_release_owner( MEMORY_OWNER_WIFI );
        scan_results = NULL;
        scan_record_scratch = NULL;
        return ESP_ERR_NO_MEM;
    }

    esp_err_t result = esp_netif_init();
    if( ESP_OK != result && ESP_ERR_INVALID_STATE != result )
    {
        return result;
    }
    result = esp_event_loop_create_default();
    if( ESP_OK != result && ESP_ERR_INVALID_STATE != result )
    {
        return result;
    }
    station_netif = esp_netif_create_default_wifi_sta();
    if( NULL == station_netif )
    {
        return ESP_FAIL;
    }

    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    if( ESP_OK != ( result = esp_wifi_init( &config ) ) )
    {
        return result;
    }
    if( ESP_OK != ( result = esp_wifi_set_storage( WIFI_STORAGE_RAM ) ) )
    {
        return result;
    }
    if( ESP_OK !=
        ( result = esp_event_handler_register( WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL ) ) )
    {
        return result;
    }
    if( ESP_OK !=
        ( result = esp_event_handler_register( IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL ) ) )
    {
        return result;
    }
    if( ESP_OK != ( result = esp_wifi_set_mode( WIFI_MODE_STA ) ) )
    {
        return result;
    }
    if( ESP_OK != ( result = esp_wifi_start() ) )
    {
        return result;
    }

    const wifi_promiscuous_filter_t promiscuous_filter = {
        .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA |
                       WIFI_PROMIS_FILTER_MASK_CTRL,
    };
    if( ESP_OK != ( result = esp_wifi_set_promiscuous_filter( &promiscuous_filter ) ) )
        return result;
    const wifi_promiscuous_filter_t control_filter = {
        .filter_mask = WIFI_PROMIS_CTRL_FILTER_MASK_ALL,
    };
    if( ESP_OK != ( result = esp_wifi_set_promiscuous_ctrl_filter( &control_filter ) ) )
        return result;
    if( ESP_OK != ( result = esp_wifi_set_promiscuous_rx_cb( promiscuous_rx ) ) )
        return result;

    factory_mac_valid = ESP_OK == esp_wifi_get_mac( WIFI_IF_STA, factory_mac );
    memcpy( current_mac, factory_mac, sizeof( current_mac ) );
    hidden_identity_count = 0U;
    sniffer_enabled = false;
    memset( &status, 0, sizeof( status ) );
    status.state = HOTSPOTTER_WIFI_IDLE;
    initialized = true;
    return ESP_OK;
}

esp_err_t wifi_service_passive_scan_start( void )
{
    if( !initialized )
    {
        return ESP_ERR_INVALID_STATE;
    }

    hotspotter_wifi_status_t snapshot;
    wifi_service_status( &snapshot );
    if( HOTSPOTTER_WIFI_SCANNING == snapshot.state ||
        HOTSPOTTER_WIFI_CONNECTING == snapshot.state ||
        HOTSPOTTER_WIFI_CONNECTED == snapshot.state )
    {
        return ESP_ERR_INVALID_STATE;
    }

    wifi_scan_config_t scan = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0U,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_PASSIVE,
        .scan_time = { .passive = PASSIVE_SCAN_DWELL_MS },
    };

    reset_hidden_identities();
    esp_err_t result = set_sniffer( true );
    if( ESP_OK != result )
        return result;

    set_state( HOTSPOTTER_WIFI_SCANNING, 0 );
    result = esp_wifi_scan_start( &scan, false );
    if( ESP_OK != result )
    {
        (void)set_sniffer( false );
        set_state( HOTSPOTTER_WIFI_FAILED, result );
    }
    return result;
}

size_t wifi_service_scan_count( void )
{
    portENTER_CRITICAL( &state_lock );
    const size_t count = scan_result_count;
    portEXIT_CRITICAL( &state_lock );
    return count;
}

const hotspotter_wifi_ap_t *wifi_service_scan_at( size_t a_index )
{
    portENTER_CRITICAL( &state_lock );
    const hotspotter_wifi_ap_t *result =
        a_index < scan_result_count ? &scan_results[ a_index ] : NULL;
    portEXIT_CRITICAL( &state_lock );
    return result;
}

/*
 * The MAC can only change while the station driver is stopped. Stopping also ends promiscuous
 * mode, which the next scan turns on again.
 */
static esp_err_t apply_station_mac( bool a_randomize )
{
    if( !factory_mac_valid )
        return a_randomize ? ESP_ERR_INVALID_STATE : ESP_OK;
    uint8_t mac[ 6 ];
    if( a_randomize )
    {
        esp_fill_random( mac, sizeof( mac ) );
        mac[ 0 ] = (uint8_t)( ( mac[ 0 ] & 0xFCU ) | 0x02U );
    }
    else
    {
        if( 0 == memcmp( current_mac, factory_mac, sizeof( current_mac ) ) )
            return ESP_OK;
        memcpy( mac, factory_mac, sizeof( mac ) );
    }
    esp_err_t result = esp_wifi_stop();
    if( ESP_OK != result )
        return result;
    sniffer_enabled = false;
    result = esp_wifi_set_mac( WIFI_IF_STA, mac );
    const esp_err_t start = esp_wifi_start();
    if( ESP_OK == result )
        memcpy( current_mac, mac, sizeof( current_mac ) );
    return ESP_OK != result ? result : start;
}

void wifi_service_station_mac( uint8_t a_mac[ 6 ] )
{
    if( NULL != a_mac )
        memcpy( a_mac, current_mac, sizeof( current_mac ) );
}

esp_err_t wifi_service_connect( const char *a_ssid,
                                const uint8_t a_bssid[ 6 ],
                                const char *a_password,
                                wifi_auth_mode_t a_auth_mode,
                                bool a_randomize_mac )
{
    if( !initialized || NULL == a_ssid || '\0' == a_ssid[ 0 ] )
    {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_config_t config = { 0 };
    const size_t ssid_length = strnlen( a_ssid, sizeof( config.sta.ssid ) + 1U );
    const char *password = NULL != a_password ? a_password : "";
    const size_t password_length = strnlen( password, sizeof( config.sta.password ) + 1U );
    if( ssid_length > sizeof( config.sta.ssid ) || password_length > sizeof( config.sta.password ) )
    {
        return ESP_ERR_INVALID_ARG;
    }

    memcpy( config.sta.ssid, a_ssid, ssid_length );
    memcpy( config.sta.password, password, password_length );
    config.sta.threshold.authmode = minimum_auth_mode( a_auth_mode );
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    if( NULL != a_bssid )
    {
        config.sta.bssid_set = true;
        memcpy( config.sta.bssid, a_bssid, sizeof( config.sta.bssid ) );
    }

    esp_err_t result = set_sniffer( false );
    if( ESP_OK != result )
    {
        return result;
    }

    /* A fresh random MAC for each third-party join; never fall back silently. */
    result = apply_station_mac( a_randomize_mac );
    if( ESP_OK != result )
    {
        return result;
    }

    result = esp_wifi_set_config( WIFI_IF_STA, &config );
    if( ESP_OK != result )
    {
        return result;
    }

    portENTER_CRITICAL( &state_lock );
    memset( status.ssid, 0, sizeof( status.ssid ) );
    memcpy( status.ssid, a_ssid, ssid_length );
    if( NULL != a_bssid )
    {
        memcpy( status.bssid, a_bssid, sizeof( status.bssid ) );
    }
    status.state = HOTSPOTTER_WIFI_CONNECTING;
    status.disconnect_reason = 0;
    portEXIT_CRITICAL( &state_lock );

    result = esp_wifi_connect();
    if( ESP_OK != result )
    {
        set_state( HOTSPOTTER_WIFI_FAILED, result );
    }
    return result;
}

esp_err_t wifi_service_disconnect( void )
{
    if( !initialized )
    {
        return ESP_ERR_INVALID_STATE;
    }
    disconnect_requested = true;
    const esp_err_t result = esp_wifi_disconnect();
    if( ESP_OK != result )
    {
        disconnect_requested = false;
    }
    return result;
}

typedef struct
{
    struct netif *netif;
    ip4_addr_t gateway;
    uint8_t mac[ 6 ];
} gateway_mac_lookup_t;

/* Runs in the TCP/IP task, where the lwIP ARP table may be read safely. */
static esp_err_t lookup_gateway_mac( void *a_context )
{
    gateway_mac_lookup_t *lookup = a_context;
    struct eth_addr *hardware = NULL;
    const ip4_addr_t *address = NULL;
    if( NULL == lookup || NULL == lookup->netif ||
        etharp_find_addr( lookup->netif, &lookup->gateway, &hardware, &address ) < 0 ||
        NULL == hardware )
        return ESP_ERR_NOT_FOUND;

    memcpy( lookup->mac, hardware->addr, sizeof( lookup->mac ) );
    return ESP_OK;
}

esp_err_t wifi_service_get_gateway_mac( uint8_t a_mac[ 6 ] )
{
    if( NULL == a_mac )
        return ESP_ERR_INVALID_ARG;

    hotspotter_wifi_status_t snapshot;
    wifi_service_status( &snapshot );
    if( !initialized || NULL == station_netif || HOTSPOTTER_WIFI_CONNECTED != snapshot.state ||
        0U == snapshot.ipv4_gateway )
        return ESP_ERR_INVALID_STATE;

    gateway_mac_lookup_t lookup;
    memset( &lookup, 0, sizeof( lookup ) );
    lookup.netif = esp_netif_get_netif_impl( station_netif );
    lookup.gateway.addr = snapshot.ipv4_gateway;
    const esp_err_t result = esp_netif_tcpip_exec( lookup_gateway_mac, &lookup );
    if( ESP_OK == result )
        memcpy( a_mac, lookup.mac, sizeof( lookup.mac ) );
    return result;
}

void wifi_service_status( hotspotter_wifi_status_t *a_status )
{
    if( NULL == a_status )
    {
        return;
    }
    portENTER_CRITICAL( &state_lock );
    *a_status = status;
    portEXIT_CRITICAL( &state_lock );
}

bool wifi_service_scan_active( void )
{
    hotspotter_wifi_status_t snapshot;
    wifi_service_status( &snapshot );
    return HOTSPOTTER_WIFI_SCANNING == snapshot.state;
}

void wifi_service_set_frame_sink( wifi_service_frame_sink_t a_sink )
{
    frame_sink = a_sink;
}
