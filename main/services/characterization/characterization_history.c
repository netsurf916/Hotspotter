/**
    characterization_history.c : Hotspotter characterization history persistence
    Description: SQLite adapter for durable green/yellow BSSID history on SD.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_history.h"

#include "services/storage/storage.h"
#include "services/storage/storage_internal.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sqlite3.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define HISTORY_DIRECTORY STORAGE_MOUNT_POINT "/history"
#define HISTORY_DATABASE_PATH HISTORY_DIRECTORY "/hotspotter.db"
#define HISTORY_SCHEMA_VERSION 2
#define HISTORY_SQL_BUSY_TIMEOUT_MS 1000
#define HISTORY_OPEN_RETRY_INTERVAL_US 5000000LL

typedef struct
{
    int64_t id;
    char ssid[ 33 ];
    int auth_mode;
    bool network_config_valid;
    characterization_network_config_t network;
} active_epoch_t;

static const char *TAG = "characterization_history";
static sqlite3 *database;
static bool sqlite_initialized;
static bool available;
static int64_t last_open_attempt_us;
static esp_err_t last_open_error = ESP_OK;

static esp_err_t sqlite_result( int a_result )
{
    return SQLITE_OK == a_result || SQLITE_DONE == a_result || SQLITE_ROW == a_result ? ESP_OK
                                                                                      : ESP_FAIL;
}

static esp_err_t execute_sql( const char *a_sql )
{
    char *error = NULL;
    const int result = sqlite3_exec( database, a_sql, NULL, NULL, &error );
    if( SQLITE_OK != result )
    {
        ESP_LOGE( TAG,
                  "SQLite statement failed (%d): %s",
                  result,
                  NULL != error ? error : sqlite3_errmsg( database ) );
        sqlite3_free( error );
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t table_exists( const char *a_table, bool *a_exists )
{
    if( NULL == a_table || NULL == a_exists )
        return ESP_ERR_INVALID_ARG;

    *a_exists = false;
    sqlite3_stmt *statement = NULL;
    int result =
        sqlite3_prepare_v2( database,
                            "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?1 LIMIT 1;",
                            -1,
                            &statement,
                            NULL );
    if( SQLITE_OK != result )
    {
        ESP_LOGE(
            TAG, "failed to prepare table lookup (%d): %s", result, sqlite3_errmsg( database ) );
        return ESP_FAIL;
    }

    result = sqlite3_bind_text( statement, 1, a_table, -1, SQLITE_TRANSIENT );
    if( SQLITE_OK == result )
        result = sqlite3_step( statement );

    if( SQLITE_ROW == result )
    {
        *a_exists = true;
        result = SQLITE_OK;
    }
    else if( SQLITE_DONE == result )
        result = SQLITE_OK;

    if( SQLITE_OK != result )
        ESP_LOGE( TAG, "failed to inspect table (%d): %s", result, sqlite3_errmsg( database ) );

    sqlite3_finalize( statement );
    return SQLITE_OK == result ? ESP_OK : ESP_FAIL;
}

static esp_err_t config_epochs_is_v2( bool *a_is_v2 )
{
    if( NULL == a_is_v2 )
        return ESP_ERR_INVALID_ARG;

    *a_is_v2 = false;
    sqlite3_stmt *statement = NULL;
    int result = sqlite3_prepare_v2( database,
                                     "SELECT sql LIKE '%network_config_valid%' FROM sqlite_master "
                                     "WHERE type='table' AND name='config_epochs' LIMIT 1;",
                                     -1,
                                     &statement,
                                     NULL );
    if( SQLITE_OK != result )
    {
        ESP_LOGE( TAG,
                  "failed to prepare config schema lookup (%d): %s",
                  result,
                  sqlite3_errmsg( database ) );
        return ESP_FAIL;
    }

    result = sqlite3_step( statement );
    if( SQLITE_ROW == result )
    {
        *a_is_v2 = 0 != sqlite3_column_int( statement, 0 );
        result = SQLITE_OK;
    }
    else if( SQLITE_DONE == result )
        result = SQLITE_OK;

    if( SQLITE_OK != result )
        ESP_LOGE(
            TAG, "failed to inspect config schema (%d): %s", result, sqlite3_errmsg( database ) );

    sqlite3_finalize( statement );
    return SQLITE_OK == result ? ESP_OK : ESP_FAIL;
}

static esp_err_t read_schema_version( int *a_version, bool *a_metadata_present )
{
    if( NULL == a_version || NULL == a_metadata_present )
        return ESP_ERR_INVALID_ARG;

    *a_version = 0;
    *a_metadata_present = false;

    bool found = false;
    esp_err_t result = table_exists( "history_metadata", &found );
    if( ESP_OK != result )
        return result;

    if( found )
    {
        *a_metadata_present = true;
        sqlite3_stmt *statement = NULL;
        int sqlite_result_code =
            sqlite3_prepare_v2( database,
                                "SELECT schema_version FROM history_metadata LIMIT 1;",
                                -1,
                                &statement,
                                NULL );
        if( SQLITE_OK != sqlite_result_code )
        {
            ESP_LOGE( TAG,
                      "failed to prepare history metadata query (%d): %s",
                      sqlite_result_code,
                      sqlite3_errmsg( database ) );
            return ESP_FAIL;
        }

        sqlite_result_code = sqlite3_step( statement );
        if( SQLITE_ROW == sqlite_result_code )
            *a_version = sqlite3_column_int( statement, 0 );
        else
            ESP_LOGE( TAG,
                      "history metadata has no schema version (%d): %s",
                      sqlite_result_code,
                      sqlite3_errmsg( database ) );

        sqlite3_finalize( statement );
        return SQLITE_ROW == sqlite_result_code ? ESP_OK : ESP_FAIL;
    }

    result = table_exists( "config_epochs", &found );
    if( ESP_OK != result || !found )
        return result;

    bool is_v2 = false;
    result = config_epochs_is_v2( &is_v2 );
    if( ESP_OK != result )
        return result;

    *a_version = is_v2 ? 2 : 1;
    ESP_LOGW( TAG, "history schema metadata absent; inferred schema version %d", *a_version );
    return ESP_OK;
}

static esp_err_t write_schema_version( int a_version )
{
    char sql[ 192 ];
    snprintf( sql,
              sizeof( sql ),
              "CREATE TABLE IF NOT EXISTS history_metadata(schema_version INTEGER NOT NULL);"
              "DELETE FROM history_metadata;"
              "INSERT INTO history_metadata(schema_version) VALUES(%d);",
              a_version );
    return execute_sql( sql );
}

static esp_err_t create_schema_v2( void )
{
    static const char *schema =
        "BEGIN IMMEDIATE;"
        "CREATE TABLE IF NOT EXISTS access_points("
        "bssid BLOB PRIMARY KEY NOT NULL CHECK(length(bssid)=6),"
        "first_seen INTEGER NOT NULL,"
        "last_seen INTEGER NOT NULL,"
        "observation_count INTEGER NOT NULL DEFAULT 0,"
        "rssi_min INTEGER,"
        "rssi_max INTEGER,"
        "rssi_sum INTEGER NOT NULL DEFAULT 0,"
        "rssi_count INTEGER NOT NULL DEFAULT 0,"
        "lat_min REAL,"
        "lat_max REAL,"
        "lon_min REAL,"
        "lon_max REAL,"
        "lat_sum REAL NOT NULL DEFAULT 0,"
        "lon_sum REAL NOT NULL DEFAULT 0,"
        "geo_count INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE TABLE IF NOT EXISTS config_epochs("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "bssid BLOB NOT NULL,"
        "started_at INTEGER NOT NULL,"
        "ended_at INTEGER,"
        "ssid TEXT NOT NULL,"
        "auth_mode INTEGER NOT NULL,"
        "change_reason TEXT,"
        "network_config_valid INTEGER NOT NULL DEFAULT 0,"
        "client_ip INTEGER NOT NULL DEFAULT 0,"
        "netmask INTEGER NOT NULL DEFAULT 0,"
        "gateway INTEGER NOT NULL DEFAULT 0,"
        "dns_main INTEGER NOT NULL DEFAULT 0,"
        "dns_backup INTEGER NOT NULL DEFAULT 0,"
        "dns_fallback INTEGER NOT NULL DEFAULT 0,"
        "last_status INTEGER,"
        "validated_at INTEGER,"
        "success_count INTEGER NOT NULL DEFAULT 0,"
        "rssi_last INTEGER,"
        "FOREIGN KEY(bssid) REFERENCES access_points(bssid)"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_config_epochs_bssid ON config_epochs(bssid);"
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_config_epochs_active "
        "ON config_epochs(bssid) WHERE ended_at IS NULL;"
        "CREATE INDEX IF NOT EXISTS idx_access_points_last_seen ON access_points(last_seen);"
        "CREATE TABLE history_metadata(schema_version INTEGER NOT NULL);"
        "INSERT INTO history_metadata(schema_version) VALUES(2);"
        "COMMIT;";

    esp_err_t result = execute_sql( schema );
    if( ESP_OK != result )
        (void)execute_sql( "ROLLBACK;" );
    return result;
}

static esp_err_t migrate_v1_to_v2( void )
{
    static const char *migration =
        "BEGIN IMMEDIATE;"
        "ALTER TABLE access_points ADD COLUMN observation_count INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE access_points ADD COLUMN rssi_min INTEGER;"
        "ALTER TABLE access_points ADD COLUMN rssi_max INTEGER;"
        "ALTER TABLE access_points ADD COLUMN rssi_sum INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE access_points ADD COLUMN rssi_count INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE access_points ADD COLUMN lat_min REAL;"
        "ALTER TABLE access_points ADD COLUMN lat_max REAL;"
        "ALTER TABLE access_points ADD COLUMN lon_min REAL;"
        "ALTER TABLE access_points ADD COLUMN lon_max REAL;"
        "ALTER TABLE access_points ADD COLUMN lat_sum REAL NOT NULL DEFAULT 0;"
        "ALTER TABLE access_points ADD COLUMN lon_sum REAL NOT NULL DEFAULT 0;"
        "ALTER TABLE access_points ADD COLUMN geo_count INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE config_epochs ADD COLUMN network_config_valid INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE config_epochs ADD COLUMN client_ip INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE config_epochs ADD COLUMN netmask INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE config_epochs ADD COLUMN gateway INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE config_epochs ADD COLUMN dns_main INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE config_epochs ADD COLUMN dns_backup INTEGER NOT NULL DEFAULT 0;"
        "ALTER TABLE config_epochs ADD COLUMN dns_fallback INTEGER NOT NULL DEFAULT 0;"
        "CREATE TABLE history_metadata(schema_version INTEGER NOT NULL);"
        "INSERT INTO history_metadata(schema_version) VALUES(2);"
        "COMMIT;";

    esp_err_t result = execute_sql( migration );
    if( ESP_OK != result )
        (void)execute_sql( "ROLLBACK;" );
    return result;
}

static esp_err_t establish_schema( void )
{
    int version = 0;
    bool metadata_present = false;
    esp_err_t result = read_schema_version( &version, &metadata_present );
    if( ESP_OK != result )
        return result;
    if( version > HISTORY_SCHEMA_VERSION )
    {
        ESP_LOGE(
            TAG, "history schema %d is newer than supported %d", version, HISTORY_SCHEMA_VERSION );
        return ESP_ERR_NOT_SUPPORTED;
    }

    if( 0 == version )
        return create_schema_v2();
    if( 1 == version )
        return migrate_v1_to_v2();
    if( !metadata_present )
        return write_schema_version( version );
    return ESP_OK;
}

static esp_err_t ensure_database_open( void )
{
    if( available && NULL != database && storage_is_available() )
        return ESP_OK;
    if( !storage_is_available() )
    {
        available = false;
        return ESP_ERR_INVALID_STATE;
    }
    if( NULL != database )
    {
        available = true;
        return ESP_OK;
    }

    const int64_t now = esp_timer_get_time();
    if( ESP_OK != last_open_error && 0LL < last_open_attempt_us &&
        now - last_open_attempt_us < HISTORY_OPEN_RETRY_INTERVAL_US )
        return last_open_error;

    last_open_attempt_us = now;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    esp_err_t result = ESP_OK;
    if( 0 != mkdir( HISTORY_DIRECTORY, 0755 ) && EEXIST != errno )
    {
        ESP_LOGE( TAG, "failed to create %s: errno=%d", HISTORY_DIRECTORY, errno );
        result = ESP_FAIL;
    }

    if( ESP_OK == result && !sqlite_initialized )
    {
        const int sqlite_result_code = sqlite3_initialize();
        if( SQLITE_OK != sqlite_result_code )
        {
            ESP_LOGE( TAG, "sqlite3_initialize failed: %d", sqlite_result_code );
            result = ESP_FAIL;
        }
        else
            sqlite_initialized = true;
    }

    if( ESP_OK == result )
    {
        const int open_result = sqlite3_open_v2(
            HISTORY_DATABASE_PATH, &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL );
        if( SQLITE_OK != open_result )
        {
            ESP_LOGE( TAG,
                      "failed to open %s: %s",
                      HISTORY_DATABASE_PATH,
                      NULL != database ? sqlite3_errmsg( database ) : "unknown" );
            if( NULL != database )
                (void)sqlite3_close( database );
            database = NULL;
            result = ESP_FAIL;
        }
    }

    if( ESP_OK == result )
    {
        (void)sqlite3_busy_timeout( database, HISTORY_SQL_BUSY_TIMEOUT_MS );
        if( ESP_OK != execute_sql( "PRAGMA foreign_keys=ON;PRAGMA journal_mode=DELETE;"
                                   "PRAGMA synchronous=NORMAL;PRAGMA temp_store=MEMORY;" ) )
            result = ESP_FAIL;
    }

    if( ESP_OK == result )
        result = establish_schema();

    if( ESP_OK != result && NULL != database )
    {
        (void)sqlite3_close( database );
        database = NULL;
    }

    available = ESP_OK == result;
    storage_io_release();

    if( available )
    {
        if( ESP_OK != last_open_error )
            ESP_LOGI( TAG, "history database recovered at %s", HISTORY_DATABASE_PATH );
        else
            ESP_LOGI( TAG, "history database available at %s", HISTORY_DATABASE_PATH );
        last_open_error = ESP_OK;
    }
    else
    {
        if( result != last_open_error )
            ESP_LOGE( TAG,
                      "history database initialization failed: %s; retrying in %u ms",
                      esp_err_to_name( result ),
                      (unsigned)( HISTORY_OPEN_RETRY_INTERVAL_US / 1000LL ) );
        last_open_error = result;
    }

    return result;
}

static esp_err_t bind_bssid( sqlite3_stmt *a_statement, int a_index, const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_statement || NULL == a_bssid )
        return ESP_ERR_INVALID_ARG;
    return sqlite_result( sqlite3_bind_blob( a_statement, a_index, a_bssid, 6, SQLITE_TRANSIENT ) );
}

static esp_err_t bind_u32( sqlite3_stmt *a_statement, int a_index, uint32_t a_value )
{
    if( NULL == a_statement )
        return ESP_ERR_INVALID_ARG;
    return sqlite_result(
        sqlite3_bind_int64( a_statement, a_index, (sqlite3_int64)(uint64_t)a_value ) );
}

static esp_err_t prepare( const char *a_sql, sqlite3_stmt **a_statement )
{
    if( NULL == a_sql || NULL == a_statement )
        return ESP_ERR_INVALID_ARG;
    *a_statement = NULL;
    const int result = sqlite3_prepare_v2( database, a_sql, -1, a_statement, NULL );
    if( SQLITE_OK != result )
    {
        ESP_LOGE( TAG, "SQLite prepare failed (%d): %s", result, sqlite3_errmsg( database ) );
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t execute_statement( sqlite3_stmt *a_statement )
{
    if( NULL == a_statement )
        return ESP_ERR_INVALID_ARG;
    const int result = sqlite3_step( a_statement );
    if( SQLITE_DONE != result )
    {
        ESP_LOGE( TAG, "SQLite step failed (%d): %s", result, sqlite3_errmsg( database ) );
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t
upsert_access_point( const uint8_t a_bssid[ 6 ], int64_t a_epoch, int8_t a_rssi_dbm )
{
    static const char *sql =
        "INSERT INTO access_points("
        "bssid,first_seen,last_seen,observation_count,rssi_min,rssi_max,rssi_sum,rssi_count"
        ") VALUES(?1,?2,?2,1,?3,?3,?3,1) "
        "ON CONFLICT(bssid) DO UPDATE SET "
        "last_seen=excluded.last_seen,"
        "observation_count=observation_count+1,"
        "rssi_min=CASE WHEN rssi_min IS NULL OR rssi_min>?3 THEN ?3 ELSE rssi_min END,"
        "rssi_max=CASE WHEN rssi_max IS NULL OR rssi_max<?3 THEN ?3 ELSE rssi_max END,"
        "rssi_sum=rssi_sum+?3,rssi_count=rssi_count+1;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = bind_bssid( statement, 1, a_bssid );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 2, a_epoch ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int( statement, 3, (int)a_rssi_dbm ) );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );
    return result;
}

static esp_err_t find_active_epoch( const uint8_t a_bssid[ 6 ], active_epoch_t *a_epoch )
{
    if( NULL == a_epoch )
        return ESP_ERR_INVALID_ARG;

    static const char *sql =
        "SELECT id,ssid,auth_mode,network_config_valid,client_ip,netmask,gateway,"
        "dns_main,dns_backup,dns_fallback FROM config_epochs "
        "WHERE bssid=?1 AND ended_at IS NULL LIMIT 1;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = bind_bssid( statement, 1, a_bssid );
    if( ESP_OK != result )
    {
        sqlite3_finalize( statement );
        return result;
    }

    const int step = sqlite3_step( statement );
    if( SQLITE_DONE == step )
    {
        sqlite3_finalize( statement );
        return ESP_ERR_NOT_FOUND;
    }
    if( SQLITE_ROW != step )
    {
        sqlite3_finalize( statement );
        return ESP_FAIL;
    }

    memset( a_epoch, 0, sizeof( *a_epoch ) );
    a_epoch->id = sqlite3_column_int64( statement, 0 );
    const unsigned char *ssid = sqlite3_column_text( statement, 1 );
    snprintf(
        a_epoch->ssid, sizeof( a_epoch->ssid ), "%s", NULL != ssid ? (const char *)ssid : "" );
    a_epoch->auth_mode = sqlite3_column_int( statement, 2 );
    a_epoch->network_config_valid = 0 != sqlite3_column_int( statement, 3 );
    a_epoch->network.client_ip = (uint32_t)sqlite3_column_int64( statement, 4 );
    a_epoch->network.netmask = (uint32_t)sqlite3_column_int64( statement, 5 );
    a_epoch->network.gateway = (uint32_t)sqlite3_column_int64( statement, 6 );
    a_epoch->network.dns_main = (uint32_t)sqlite3_column_int64( statement, 7 );
    a_epoch->network.dns_backup = (uint32_t)sqlite3_column_int64( statement, 8 );
    a_epoch->network.dns_fallback = (uint32_t)sqlite3_column_int64( statement, 9 );
    sqlite3_finalize( statement );
    return ESP_OK;
}

static esp_err_t insert_epoch( const uint8_t a_bssid[ 6 ],
                               const char *a_ssid,
                               wifi_auth_mode_t a_auth_mode,
                               const characterization_network_config_t *a_network,
                               int64_t a_epoch,
                               int64_t *a_id )
{
    static const char *sql =
        "INSERT INTO config_epochs("
        "bssid,started_at,ssid,auth_mode,network_config_valid,client_ip,netmask,gateway,"
        "dns_main,dns_backup,dns_fallback"
        ") VALUES(?1,?2,?3,?4,1,?5,?6,?7,?8,?9,?10);";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = bind_bssid( statement, 1, a_bssid );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 2, a_epoch ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_text( statement, 3, a_ssid, -1, SQLITE_TRANSIENT ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int( statement, 4, (int)a_auth_mode ) );
    if( ESP_OK == result )
        result = bind_u32( statement, 5, a_network->client_ip );
    if( ESP_OK == result )
        result = bind_u32( statement, 6, a_network->netmask );
    if( ESP_OK == result )
        result = bind_u32( statement, 7, a_network->gateway );
    if( ESP_OK == result )
        result = bind_u32( statement, 8, a_network->dns_main );
    if( ESP_OK == result )
        result = bind_u32( statement, 9, a_network->dns_backup );
    if( ESP_OK == result )
        result = bind_u32( statement, 10, a_network->dns_fallback );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );

    if( ESP_OK == result && NULL != a_id )
        *a_id = sqlite3_last_insert_rowid( database );
    return result;
}

static esp_err_t close_epoch( int64_t a_id, int64_t a_epoch, const char *a_reason )
{
    static const char *sql =
        "UPDATE config_epochs SET ended_at=?1,change_reason=?2 WHERE id=?3 AND ended_at IS NULL;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 1, a_epoch ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_text( statement, 2, a_reason, -1, SQLITE_TRANSIENT ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 3, a_id ) );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );
    return result;
}

static esp_err_t update_network_config( int64_t a_id,
                                        const characterization_network_config_t *a_network )
{
    static const char *sql =
        "UPDATE config_epochs SET network_config_valid=1,client_ip=?1,netmask=?2,gateway=?3,"
        "dns_main=?4,dns_backup=?5,dns_fallback=?6 WHERE id=?7;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = bind_u32( statement, 1, a_network->client_ip );
    if( ESP_OK == result )
        result = bind_u32( statement, 2, a_network->netmask );
    if( ESP_OK == result )
        result = bind_u32( statement, 3, a_network->gateway );
    if( ESP_OK == result )
        result = bind_u32( statement, 4, a_network->dns_main );
    if( ESP_OK == result )
        result = bind_u32( statement, 5, a_network->dns_backup );
    if( ESP_OK == result )
        result = bind_u32( statement, 6, a_network->dns_fallback );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 7, a_id ) );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );
    return result;
}

static esp_err_t
update_characterization( int64_t a_id, uint8_t a_status, int8_t a_rssi_dbm, int64_t a_epoch )
{
    static const char *sql = "UPDATE config_epochs SET last_status=?1,validated_at=?2,"
                             "success_count=success_count+1,rssi_last=?3 WHERE id=?4;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int( statement, 1, (int)a_status ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 2, a_epoch ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int( statement, 3, (int)a_rssi_dbm ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 4, a_id ) );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );
    return result;
}

static esp_err_t
update_geography( const uint8_t a_bssid[ 6 ], double a_latitude, double a_longitude )
{
    static const char *sql =
        "UPDATE access_points SET "
        "lat_min=CASE WHEN lat_min IS NULL OR lat_min>?1 THEN ?1 ELSE lat_min END,"
        "lat_max=CASE WHEN lat_max IS NULL OR lat_max<?1 THEN ?1 ELSE lat_max END,"
        "lon_min=CASE WHEN lon_min IS NULL OR lon_min>?2 THEN ?2 ELSE lon_min END,"
        "lon_max=CASE WHEN lon_max IS NULL OR lon_max<?2 THEN ?2 ELSE lon_max END,"
        "lat_sum=lat_sum+?1,lon_sum=lon_sum+?2,geo_count=geo_count+1 WHERE bssid=?3;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_double( statement, 1, a_latitude ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_double( statement, 2, a_longitude ) );
    if( ESP_OK == result )
        result = bind_bssid( statement, 3, a_bssid );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );
    return result;
}

static void append_reason( char *a_buffer, size_t a_capacity, const char *a_reason )
{
    if( NULL == a_buffer || 0U == a_capacity || NULL == a_reason )
        return;

    const size_t length = strnlen( a_buffer, a_capacity );
    if( length >= a_capacity - 1U )
        return;

    (void)snprintf(
        &a_buffer[ length ], a_capacity - length, "%s%s", 0U < length ? "," : "", a_reason );
}

static bool network_materially_changed( const characterization_network_config_t *a_left,
                                        const characterization_network_config_t *a_right )
{
    return a_left->netmask != a_right->netmask || a_left->gateway != a_right->gateway ||
           a_left->dns_main != a_right->dns_main || a_left->dns_backup != a_right->dns_backup ||
           a_left->dns_fallback != a_right->dns_fallback;
}

static void build_change_reason( const active_epoch_t *a_existing,
                                 const char *a_ssid,
                                 wifi_auth_mode_t a_auth_mode,
                                 const characterization_network_config_t *a_network,
                                 char *a_reason,
                                 size_t a_capacity )
{
    if( NULL == a_existing || NULL == a_reason || 0U == a_capacity )
        return;

    a_reason[ 0 ] = '\0';
    if( 0 != strcmp( a_existing->ssid, a_ssid ) )
        append_reason( a_reason, a_capacity, "ssid" );
    if( a_existing->auth_mode != (int)a_auth_mode )
        append_reason( a_reason, a_capacity, "security" );

    if( a_existing->network_config_valid )
    {
        if( a_existing->network.netmask != a_network->netmask )
            append_reason( a_reason, a_capacity, "netmask" );
        if( a_existing->network.gateway != a_network->gateway )
            append_reason( a_reason, a_capacity, "gateway" );
        if( a_existing->network.dns_main != a_network->dns_main ||
            a_existing->network.dns_backup != a_network->dns_backup ||
            a_existing->network.dns_fallback != a_network->dns_fallback )
            append_reason( a_reason, a_capacity, "dns" );
    }
}

esp_err_t characterization_history_init( void )
{
    last_open_attempt_us = 0LL;
    last_open_error = ESP_OK;
    if( !storage_is_available() )
        return ESP_OK;
    return ensure_database_open();
}

void characterization_history_poll( void )
{
    if( !storage_is_available() )
    {
        available = false;
        return;
    }
    if( !available )
        (void)ensure_database_open();
}

bool characterization_history_is_available( void )
{
    return available && storage_is_available() && NULL != database;
}

esp_err_t characterization_history_load( const uint8_t a_bssid[ 6 ],
                                         const char *a_ssid,
                                         wifi_auth_mode_t a_auth_mode,
                                         characterization_history_snapshot_t *a_snapshot )
{
    if( NULL == a_bssid || NULL == a_ssid || NULL == a_snapshot )
        return ESP_ERR_INVALID_ARG;
    memset( a_snapshot, 0, sizeof( *a_snapshot ) );

    esp_err_t result = ensure_database_open();
    if( ESP_OK != result )
        return result;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    static const char *sql = "SELECT last_status,validated_at FROM config_epochs "
                             "WHERE bssid=?1 AND ended_at IS NULL AND ssid=?2 AND auth_mode=?3 "
                             "AND last_status IN (1,2) LIMIT 1;";

    sqlite3_stmt *statement = NULL;
    result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = bind_bssid( statement, 1, a_bssid );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_text( statement, 2, a_ssid, -1, SQLITE_TRANSIENT ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int( statement, 3, (int)a_auth_mode ) );

    if( ESP_OK == result )
    {
        const int step = sqlite3_step( statement );
        if( SQLITE_ROW == step )
        {
            a_snapshot->found = true;
            a_snapshot->status = (uint8_t)sqlite3_column_int( statement, 0 );
            a_snapshot->validated_at = sqlite3_column_int64( statement, 1 );
        }
        else
            result = SQLITE_DONE == step ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    sqlite3_finalize( statement );
    storage_io_release();
    return result;
}

esp_err_t characterization_history_record( const uint8_t a_bssid[ 6 ],
                                           const char *a_ssid,
                                           wifi_auth_mode_t a_auth_mode,
                                           uint8_t a_status,
                                           int8_t a_rssi_dbm,
                                           const characterization_network_config_t *a_network,
                                           int64_t a_validated_at,
                                           bool a_location_valid,
                                           double a_latitude_deg,
                                           double a_longitude_deg )
{
    if( NULL == a_bssid || NULL == a_ssid || '\0' == a_ssid[ 0 ] || NULL == a_network )
        return ESP_ERR_INVALID_ARG;
    if( 1U != a_status && 2U != a_status )
        return ESP_ERR_INVALID_ARG;

    esp_err_t result = ensure_database_open();
    if( ESP_OK != result )
        return result;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    const int64_t epoch = a_validated_at;
    result = execute_sql( "BEGIN IMMEDIATE;" );
    if( ESP_OK == result )
        result = upsert_access_point( a_bssid, epoch, a_rssi_dbm );

    active_epoch_t existing;
    int64_t epoch_id = 0;
    if( ESP_OK == result )
    {
        const esp_err_t find_result = find_active_epoch( a_bssid, &existing );
        if( ESP_ERR_NOT_FOUND == find_result )
            result = insert_epoch( a_bssid, a_ssid, a_auth_mode, a_network, epoch, &epoch_id );
        else if( ESP_OK != find_result )
            result = find_result;
        else
        {
            epoch_id = existing.id;
            const bool identity_changed =
                0 != strcmp( existing.ssid, a_ssid ) || existing.auth_mode != (int)a_auth_mode;
            const bool network_changed = existing.network_config_valid &&
                                         network_materially_changed( &existing.network, a_network );

            if( identity_changed || network_changed )
            {
                char reason[ 64 ];
                build_change_reason(
                    &existing, a_ssid, a_auth_mode, a_network, reason, sizeof( reason ) );
                result = close_epoch( existing.id, epoch, reason );
                if( ESP_OK == result )
                    result =
                        insert_epoch( a_bssid, a_ssid, a_auth_mode, a_network, epoch, &epoch_id );
            }
            else
                result = update_network_config( epoch_id, a_network );
        }
    }

    if( ESP_OK == result )
        result = update_characterization( epoch_id, a_status, a_rssi_dbm, epoch );

    if( ESP_OK == result && a_location_valid )
        result = update_geography( a_bssid, a_latitude_deg, a_longitude_deg );

    if( ESP_OK == result )
        result = execute_sql( "COMMIT;" );
    if( ESP_OK != result )
        (void)execute_sql( "ROLLBACK;" );

    storage_io_release();
    return result;
}

esp_err_t characterization_history_list( characterization_history_entry_t *a_entries,
                                         size_t a_capacity,
                                         size_t *a_count )
{
    if( NULL == a_entries || 0U == a_capacity || NULL == a_count )
        return ESP_ERR_INVALID_ARG;

    *a_count = 0U;
    esp_err_t result = ensure_database_open();
    if( ESP_OK != result )
        return result;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    static const char *sql =
        "SELECT e.ssid,e.bssid,e.auth_mode,e.last_status,e.validated_at,"
        "a.last_seen,e.success_count,e.rssi_last,a.geo_count,a.lat_sum,a.lon_sum "
        "FROM config_epochs e JOIN access_points a ON a.bssid=e.bssid "
        "WHERE e.ended_at IS NULL AND e.last_status IN (1,2) "
        "ORDER BY e.last_status DESC,e.validated_at DESC LIMIT ?1;";

    sqlite3_stmt *statement = NULL;
    result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 1, (sqlite3_int64)a_capacity ) );

    while( ESP_OK == result && *a_count < a_capacity )
    {
        const int step = sqlite3_step( statement );
        if( SQLITE_DONE == step )
            break;
        if( SQLITE_ROW != step )
        {
            result = ESP_FAIL;
            break;
        }

        characterization_history_entry_t *entry = &a_entries[ *a_count ];
        memset( entry, 0, sizeof( *entry ) );

        const unsigned char *ssid = sqlite3_column_text( statement, 0 );
        snprintf(
            entry->ssid, sizeof( entry->ssid ), "%s", NULL != ssid ? (const char *)ssid : "" );

        const void *bssid = sqlite3_column_blob( statement, 1 );
        const int bssid_length = sqlite3_column_bytes( statement, 1 );
        if( NULL == bssid || 6 != bssid_length )
        {
            result = ESP_FAIL;
            break;
        }
        memcpy( entry->bssid, bssid, sizeof( entry->bssid ) );

        entry->auth_mode = (wifi_auth_mode_t)sqlite3_column_int( statement, 2 );
        entry->status = (uint8_t)sqlite3_column_int( statement, 3 );
        entry->validated_at = sqlite3_column_int64( statement, 4 );
        entry->last_seen = sqlite3_column_int64( statement, 5 );
        entry->success_count = (uint32_t)sqlite3_column_int64( statement, 6 );
        entry->rssi_last = (int8_t)sqlite3_column_int( statement, 7 );

        const int geo_count = sqlite3_column_int( statement, 8 );
        if( 0 < geo_count )
        {
            entry->location_valid = true;
            entry->centroid_latitude_deg = sqlite3_column_double( statement, 9 ) / geo_count;
            entry->centroid_longitude_deg = sqlite3_column_double( statement, 10 ) / geo_count;
        }

        ++( *a_count );
    }

    sqlite3_finalize( statement );
    storage_io_release();
    return result;
}
