/**
    characterization_history.c : Hotspotter characterization history persistence
    Description: SQLite adapter for durable green/yellow BSSID history on SD.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "characterization_history.h"

#include "services/gps/gps.h"
#include "services/storage/storage.h"
#include "services/storage/storage_internal.h"
#include "services/time/time_service.h"
#include "esp_log.h"
#include "sqlite3.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define HISTORY_DIRECTORY STORAGE_MOUNT_POINT "/history"
#define HISTORY_DATABASE_PATH HISTORY_DIRECTORY "/hotspotter.db"
#define HISTORY_SCHEMA_VERSION 1
#define HISTORY_SQL_BUSY_TIMEOUT_MS 1000

static const char *TAG = "characterization_history";
static sqlite3 *database;
static bool sqlite_initialized;
static bool available;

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

static esp_err_t read_schema_version( int *a_version )
{
    if( NULL == a_version )
        return ESP_ERR_INVALID_ARG;

    sqlite3_stmt *statement = NULL;
    int result = sqlite3_prepare_v2( database, "PRAGMA user_version;", -1, &statement, NULL );
    if( SQLITE_OK != result )
        return ESP_FAIL;

    result = sqlite3_step( statement );
    if( SQLITE_ROW == result )
        *a_version = sqlite3_column_int( statement, 0 );
    sqlite3_finalize( statement );
    return SQLITE_ROW == result ? ESP_OK : ESP_FAIL;
}

static esp_err_t establish_schema( void )
{
    int version = 0;
    esp_err_t result = read_schema_version( &version );
    if( ESP_OK != result )
        return result;
    if( version > HISTORY_SCHEMA_VERSION )
    {
        ESP_LOGE( TAG, "history schema %d is newer than supported %d", version, HISTORY_SCHEMA_VERSION );
        return ESP_ERR_NOT_SUPPORTED;
    }
    if( HISTORY_SCHEMA_VERSION == version )
        return ESP_OK;

    static const char *schema =
        "BEGIN IMMEDIATE;"
        "CREATE TABLE IF NOT EXISTS access_points("
        "bssid BLOB PRIMARY KEY NOT NULL CHECK(length(bssid)=6),"
        "first_seen INTEGER NOT NULL,"
        "last_seen INTEGER NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS config_epochs("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "bssid BLOB NOT NULL,"
        "started_at INTEGER NOT NULL,"
        "ended_at INTEGER,"
        "ssid TEXT NOT NULL,"
        "auth_mode INTEGER NOT NULL,"
        "change_reason TEXT,"
        "last_status INTEGER,"
        "validated_at INTEGER,"
        "success_count INTEGER NOT NULL DEFAULT 0,"
        "rssi_last INTEGER,"
        "lat_min REAL,"
        "lat_max REAL,"
        "lon_min REAL,"
        "lon_max REAL,"
        "lat_sum REAL NOT NULL DEFAULT 0,"
        "lon_sum REAL NOT NULL DEFAULT 0,"
        "geo_count INTEGER NOT NULL DEFAULT 0,"
        "FOREIGN KEY(bssid) REFERENCES access_points(bssid)"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_config_epochs_bssid ON config_epochs(bssid);"
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_config_epochs_active "
        "ON config_epochs(bssid) WHERE ended_at IS NULL;"
        "CREATE INDEX IF NOT EXISTS idx_access_points_last_seen ON access_points(last_seen);"
        "PRAGMA user_version=1;"
        "COMMIT;";

    result = execute_sql( schema );
    if( ESP_OK != result )
        (void)execute_sql( "ROLLBACK;" );
    return result;
}

static int64_t current_epoch( void )
{
    time_t epoch = 0;
    return time_service_get( &epoch ) ? (int64_t)epoch : 0LL;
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

    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    esp_err_t result = ESP_OK;
    if( 0 != mkdir( HISTORY_DIRECTORY, 0755 ) && EEXIST != errno )
        result = ESP_FAIL;

    if( ESP_OK == result && !sqlite_initialized )
    {
        if( SQLITE_OK != sqlite3_initialize() )
            result = ESP_FAIL;
        else
            sqlite_initialized = true;
    }

    if( ESP_OK == result )
    {
        const int open_result = sqlite3_open_v2( HISTORY_DATABASE_PATH,
                                                 &database,
                                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                                 NULL );
        if( SQLITE_OK != open_result )
        {
            ESP_LOGE( TAG,
                      "failed to open %s: %s",
                      HISTORY_DATABASE_PATH,
                      NULL != database ? sqlite3_errmsg( database ) : "unknown" );
            if( NULL != database )
                sqlite3_close( database );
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
        ESP_LOGI( TAG, "history database available at %s", HISTORY_DATABASE_PATH );
    return result;
}

static esp_err_t bind_bssid( sqlite3_stmt *a_statement, int a_index, const uint8_t a_bssid[ 6 ] )
{
    if( NULL == a_statement || NULL == a_bssid )
        return ESP_ERR_INVALID_ARG;
    return sqlite_result(
        sqlite3_bind_blob( a_statement, a_index, a_bssid, 6, SQLITE_TRANSIENT ) );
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

static esp_err_t upsert_access_point( const uint8_t a_bssid[ 6 ], int64_t a_epoch )
{
    static const char *sql =
        "INSERT INTO access_points(bssid,first_seen,last_seen) VALUES(?1,?2,?2) "
        "ON CONFLICT(bssid) DO UPDATE SET last_seen=excluded.last_seen;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = bind_bssid( statement, 1, a_bssid );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 2, a_epoch ) );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );
    return result;
}

static esp_err_t find_active_epoch( const uint8_t a_bssid[ 6 ],
                                    int64_t *a_id,
                                    char *a_ssid,
                                    size_t a_ssid_capacity,
                                    int *a_auth_mode )
{
    static const char *sql =
        "SELECT id,ssid,auth_mode FROM config_epochs "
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

    if( NULL != a_id )
        *a_id = sqlite3_column_int64( statement, 0 );
    if( NULL != a_auth_mode )
        *a_auth_mode = sqlite3_column_int( statement, 2 );
    if( NULL != a_ssid && 0U < a_ssid_capacity )
    {
        const unsigned char *text = sqlite3_column_text( statement, 1 );
        snprintf( a_ssid,
                  a_ssid_capacity,
                  "%s",
                  NULL != text ? (const char *)text : "" );
    }
    sqlite3_finalize( statement );
    return ESP_OK;
}

static esp_err_t insert_epoch( const uint8_t a_bssid[ 6 ],
                               const char *a_ssid,
                               wifi_auth_mode_t a_auth_mode,
                               int64_t a_epoch,
                               int64_t *a_id )
{
    static const char *sql =
        "INSERT INTO config_epochs(bssid,started_at,ssid,auth_mode) VALUES(?1,?2,?3,?4);";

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

static esp_err_t update_characterization( int64_t a_id,
                                          uint8_t a_status,
                                          int8_t a_rssi_dbm,
                                          int64_t a_epoch )
{
    static const char *sql =
        "UPDATE config_epochs SET last_status=?1,validated_at=?2,"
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

static esp_err_t update_geography( int64_t a_id, double a_latitude, double a_longitude )
{
    static const char *sql =
        "UPDATE config_epochs SET "
        "lat_min=CASE WHEN lat_min IS NULL OR lat_min>?1 THEN ?1 ELSE lat_min END,"
        "lat_max=CASE WHEN lat_max IS NULL OR lat_max<?1 THEN ?1 ELSE lat_max END,"
        "lon_min=CASE WHEN lon_min IS NULL OR lon_min>?2 THEN ?2 ELSE lon_min END,"
        "lon_max=CASE WHEN lon_max IS NULL OR lon_max<?2 THEN ?2 ELSE lon_max END,"
        "lat_sum=lat_sum+?1,lon_sum=lon_sum+?2,geo_count=geo_count+1 WHERE id=?3;";

    sqlite3_stmt *statement = NULL;
    esp_err_t result = prepare( sql, &statement );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_double( statement, 1, a_latitude ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_double( statement, 2, a_longitude ) );
    if( ESP_OK == result )
        result = sqlite_result( sqlite3_bind_int64( statement, 3, a_id ) );
    if( ESP_OK == result )
        result = execute_statement( statement );
    sqlite3_finalize( statement );
    return result;
}

esp_err_t characterization_history_init( void )
{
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

    static const char *sql =
        "SELECT last_status,validated_at FROM config_epochs "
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
                                           int8_t a_rssi_dbm )
{
    if( NULL == a_bssid || NULL == a_ssid || '\0' == a_ssid[ 0 ] )
        return ESP_ERR_INVALID_ARG;
    if( 1U != a_status && 2U != a_status )
        return ESP_ERR_INVALID_ARG;

    esp_err_t result = ensure_database_open();
    if( ESP_OK != result )
        return result;
    if( !storage_io_acquire( STORAGE_WAIT_FOREVER ) )
        return ESP_ERR_NO_MEM;

    const int64_t epoch = current_epoch();
    result = execute_sql( "BEGIN IMMEDIATE;" );
    if( ESP_OK == result )
        result = upsert_access_point( a_bssid, epoch );

    int64_t epoch_id = 0;
    char existing_ssid[ 33 ] = { 0 };
    int existing_auth_mode = 0;
    if( ESP_OK == result )
    {
        const esp_err_t find_result =
            find_active_epoch( a_bssid, &epoch_id, existing_ssid, sizeof( existing_ssid ), &existing_auth_mode );
        if( ESP_ERR_NOT_FOUND == find_result )
            result = insert_epoch( a_bssid, a_ssid, a_auth_mode, epoch, &epoch_id );
        else if( ESP_OK != find_result )
            result = find_result;
        else if( 0 != strcmp( existing_ssid, a_ssid ) || existing_auth_mode != (int)a_auth_mode )
        {
            const bool ssid_changed = 0 != strcmp( existing_ssid, a_ssid );
            const bool auth_changed = existing_auth_mode != (int)a_auth_mode;
            const char *reason = ssid_changed && auth_changed
                                     ? "ssid,security"
                                     : ( ssid_changed ? "ssid" : "security" );
            result = close_epoch( epoch_id, epoch, reason );
            if( ESP_OK == result )
                result = insert_epoch( a_bssid, a_ssid, a_auth_mode, epoch, &epoch_id );
        }
    }

    if( ESP_OK == result )
        result = update_characterization( epoch_id, a_status, a_rssi_dbm, epoch );

    gps_snapshot_t gps;
    if( ESP_OK == result && gps_snapshot_get( &gps ) && gps.location_valid )
        result = update_geography( epoch_id, gps.latitude_deg, gps.longitude_deg );

    if( ESP_OK == result )
        result = execute_sql( "COMMIT;" );
    else
        (void)execute_sql( "ROLLBACK;" );

    storage_io_release();
    return result;
}
