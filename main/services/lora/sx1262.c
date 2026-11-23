/**
    sx1262.c : Minimal Semtech SX1262 LoRa receive driver for the T-Deck
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#include "sx1262.h"

#include "bsp/spi.h"
#include "bsp/tdeck.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <string.h>

#define SX1262_SPI_HZ ( 8U * 1000U * 1000U )
#define SX1262_BUSY_TIMEOUT_US 100000LL
#define SX1262_BUS_TIMEOUT_MS 500U
#define SX1262_FRAME_MAX ( SX1262_MAX_PAYLOAD + 8U )

/* Opcodes. */
#define CMD_SET_SLEEP 0x84U
#define CMD_SET_STANDBY 0x80U
#define CMD_SET_RX 0x82U
#define CMD_STOP_TIMER_ON_PREAMBLE 0x9FU
#define CMD_SET_REGULATOR_MODE 0x96U
#define CMD_CALIBRATE 0x89U
#define CMD_CALIBRATE_IMAGE 0x98U
#define CMD_SET_DIO_IRQ_PARAMS 0x08U
#define CMD_GET_IRQ_STATUS 0x12U
#define CMD_CLEAR_IRQ_STATUS 0x02U
#define CMD_SET_DIO2_AS_RF_SWITCH 0x9DU
#define CMD_SET_DIO3_AS_TCXO 0x97U
#define CMD_SET_RF_FREQUENCY 0x86U
#define CMD_SET_PACKET_TYPE 0x8AU
#define CMD_SET_MODULATION_PARAMS 0x8BU
#define CMD_SET_PACKET_PARAMS 0x8CU
#define CMD_SET_BUFFER_BASE 0x8FU
#define CMD_GET_STATUS 0xC0U
#define CMD_GET_RSSI_INST 0x15U
#define CMD_GET_RX_BUFFER_STATUS 0x13U
#define CMD_GET_PACKET_STATUS 0x14U
#define CMD_GET_DEVICE_ERRORS 0x17U
#define CMD_CLEAR_DEVICE_ERRORS 0x07U
#define CMD_WRITE_REGISTER 0x0DU
#define CMD_READ_REGISTER 0x1DU
#define CMD_READ_BUFFER 0x1EU

/* Registers. */
#define REG_SYNC_WORD 0x0740U
#define REG_IQ_POLARITY 0x0736U
#define REG_RX_GAIN 0x08ACU

static const char *TAG = "sx1262";
static spi_device_handle_t device;
static SemaphoreHandle_t driver_mutex;
static StaticSemaphore_t driver_mutex_buffer;
static bool ready;
/** Asleep, BUSY stays high until an NSS falling edge wakes the chip. */
static bool sleeping;
static void ( *dio1_callback )( void *a_context );
static void *dio1_context;
WORD_ALIGNED_ATTR static uint8_t tx_frame[ SX1262_FRAME_MAX ];
WORD_ALIGNED_ATTR static uint8_t rx_frame[ SX1262_FRAME_MAX ];

static void IRAM_ATTR dio1_isr( void *a_argument )
{
    (void)a_argument;
    if( NULL != dio1_callback )
        dio1_callback( dio1_context );
}

static esp_err_t wait_busy( void )
{
    const int64_t start = esp_timer_get_time();
    while( 0 != gpio_get_level( TDECK_SX1262_BUSY_PIN ) )
    {
        const int64_t elapsed = esp_timer_get_time() - start;
        if( elapsed > SX1262_BUSY_TIMEOUT_US )
            return ESP_ERR_TIMEOUT;
        if( elapsed < 2000LL )
            esp_rom_delay_us( 20U );
        else
            vTaskDelay( 1 );
    }
    return ESP_OK;
}

/**
 * Exchange a_length bytes from tx_frame into rx_frame. The caller holds driver_mutex.
 * The shared bus lock is held for this one transfer only.
 */
static esp_err_t exchange( size_t a_length )
{
    if( sleeping )
    {
        /* Wake with a lone GetStatus: its NSS edge starts the chip, which then reports BUSY
           until its oscillator and regulator are up. */
        WORD_ALIGNED_ATTR static uint8_t wake_tx[ 2 ] = { CMD_GET_STATUS, 0U };
        WORD_ALIGNED_ATTR static uint8_t wake_rx[ 2 ];
        if( !bsp_spi_bus_lock( SX1262_BUS_TIMEOUT_MS ) )
            return ESP_ERR_TIMEOUT;
        spi_transaction_t wake = {
            .length = sizeof( wake_tx ) * 8U,
            .tx_buffer = wake_tx,
            .rx_buffer = wake_rx,
        };
        const esp_err_t woke = spi_device_polling_transmit( device, &wake );
        bsp_spi_bus_unlock();
        if( ESP_OK != woke )
            return woke;
        sleeping = false;
    }
    esp_err_t result = wait_busy();
    if( ESP_OK != result )
        return result;
    if( !bsp_spi_bus_lock( SX1262_BUS_TIMEOUT_MS ) )
        return ESP_ERR_TIMEOUT;
    spi_transaction_t transaction = {
        .length = a_length * 8U,
        .tx_buffer = tx_frame,
        .rx_buffer = rx_frame,
    };
    result = spi_device_polling_transmit( device, &transaction );
    bsp_spi_bus_unlock();
    return result;
}

/** Send a command with parameters and optionally read back a_reply bytes after them. */
static esp_err_t command( uint8_t a_opcode,
                          const uint8_t *a_params,
                          size_t a_param_count,
                          uint8_t *a_reply,
                          size_t a_reply_count )
{
    if( NULL == device || 1U + a_param_count + a_reply_count > SX1262_FRAME_MAX )
        return ESP_ERR_INVALID_STATE;
    xSemaphoreTake( driver_mutex, portMAX_DELAY );
    memset( tx_frame, 0, 1U + a_param_count + a_reply_count );
    tx_frame[ 0 ] = a_opcode;
    if( a_param_count > 0U )
        memcpy( &tx_frame[ 1 ], a_params, a_param_count );
    esp_err_t result = exchange( 1U + a_param_count + a_reply_count );
    if( ESP_OK == result && NULL != a_reply )
        memcpy( a_reply, &rx_frame[ 1U + a_param_count ], a_reply_count );
    xSemaphoreGive( driver_mutex );
    return result;
}

static esp_err_t write_register( uint16_t a_address, const uint8_t *a_data, size_t a_count )
{
    uint8_t params[ 2 + 4 ];
    if( a_count > 4U )
        return ESP_ERR_INVALID_ARG;
    params[ 0 ] = (uint8_t)( a_address >> 8 );
    params[ 1 ] = (uint8_t)a_address;
    memcpy( &params[ 2 ], a_data, a_count );
    return command( CMD_WRITE_REGISTER, params, 2U + a_count, NULL, 0U );
}

static esp_err_t read_register( uint16_t a_address, uint8_t *a_data, size_t a_count )
{
    /* Address, then one status byte before the data. */
    uint8_t params[ 3 ] = { (uint8_t)( a_address >> 8 ), (uint8_t)a_address, 0U };
    return command( CMD_READ_REGISTER, params, sizeof( params ), a_data, a_count );
}

static esp_err_t simple( uint8_t a_opcode, uint8_t a_value )
{
    return command( a_opcode, &a_value, 1U, NULL, 0U );
}

static void hardware_reset( void )
{
    gpio_set_level( TDECK_SX1262_RESET_PIN, 0 );
    vTaskDelay( pdMS_TO_TICKS( 2 ) );
    gpio_set_level( TDECK_SX1262_RESET_PIN, 1 );
    vTaskDelay( pdMS_TO_TICKS( 10 ) );
}

#define CHECK( expression )                                                                        \
    do                                                                                             \
    {                                                                                              \
        const esp_err_t check_result = ( expression );                                             \
        if( ESP_OK != check_result )                                                               \
        {                                                                                          \
            ESP_LOGW( TAG, "%s failed: %s", #expression, esp_err_to_name( check_result ) );        \
            return check_result;                                                                   \
        }                                                                                          \
    } while( 0 )

esp_err_t sx1262_init( void ( *a_dio1 )( void *a_context ), void *a_context )
{
    if( ready )
        return ESP_OK;
    if( NULL == driver_mutex )
        driver_mutex = xSemaphoreCreateMutexStatic( &driver_mutex_buffer );
    dio1_callback = a_dio1;
    dio1_context = a_context;

    const gpio_config_t reset_pin = {
        .pin_bit_mask = 1ULL << TDECK_SX1262_RESET_PIN,
        .mode = GPIO_MODE_OUTPUT,
    };
    CHECK( gpio_config( &reset_pin ) );
    const gpio_config_t busy_pin = {
        .pin_bit_mask = 1ULL << TDECK_SX1262_BUSY_PIN,
        .mode = GPIO_MODE_INPUT,
    };
    CHECK( gpio_config( &busy_pin ) );
    const gpio_config_t dio1_pin = {
        .pin_bit_mask = 1ULL << TDECK_SX1262_DIO1_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    CHECK( gpio_config( &dio1_pin ) );

    if( NULL == device )
    {
        const spi_device_interface_config_t config = {
            .mode = 0,
            .clock_speed_hz = SX1262_SPI_HZ,
            .spics_io_num = TDECK_SX1262_CS_PIN,
            .queue_size = 1,
        };
        CHECK( spi_bus_add_device( bsp_spi_host(), &config, &device ) );
    }

    hardware_reset();
    CHECK( simple( CMD_SET_STANDBY, 0x00U ) );

    /* Presence: the sync word register resets to the private network value 0x1424. */
    uint8_t sync[ 2 ] = { 0 };
    CHECK( read_register( REG_SYNC_WORD, sync, sizeof( sync ) ) );
    if( 0x14U != sync[ 0 ] || 0x24U != sync[ 1 ] )
    {
        ESP_LOGW( TAG, "no SX1262: sync word reads %02X%02X", sync[ 0 ], sync[ 1 ] );
        return ESP_ERR_NOT_FOUND;
    }

    /* TCXO on DIO3 at 1.8 V with a 5 ms start-up (320 steps of 15.625 us). */
    const uint8_t tcxo[] = { 0x02U, 0x00U, 0x01U, 0x40U };
    CHECK( command( CMD_SET_DIO3_AS_TCXO, tcxo, sizeof( tcxo ), NULL, 0U ) );
    CHECK( simple( CMD_CALIBRATE, 0x7FU ) );
    CHECK( wait_busy() );
    const uint8_t no_errors[] = { 0x00U, 0x00U };
    CHECK( command( CMD_CLEAR_DEVICE_ERRORS, no_errors, sizeof( no_errors ), NULL, 0U ) );
    CHECK( simple( CMD_SET_REGULATOR_MODE, 0x01U ) );
    CHECK( simple( CMD_SET_DIO2_AS_RF_SWITCH, 0x01U ) );
    CHECK( simple( CMD_SET_PACKET_TYPE, 0x01U ) );
    /* Image calibration for the 902-928 MHz band. */
    const uint8_t image[] = { 0xE1U, 0xE9U };
    CHECK( command( CMD_CALIBRATE_IMAGE, image, sizeof( image ), NULL, 0U ) );
    const uint8_t base[] = { 0x00U, 0x00U };
    CHECK( command( CMD_SET_BUFFER_BASE, base, sizeof( base ), NULL, 0U ) );

    const uint16_t irq_mask = SX1262_IRQ_RX_DONE | SX1262_IRQ_PREAMBLE | SX1262_IRQ_HEADER_VALID |
                              SX1262_IRQ_HEADER_ERROR | SX1262_IRQ_CRC_ERROR | SX1262_IRQ_TIMEOUT;
    const uint16_t dio1_mask =
        SX1262_IRQ_RX_DONE | SX1262_IRQ_HEADER_ERROR | SX1262_IRQ_CRC_ERROR | SX1262_IRQ_TIMEOUT;
    const uint8_t irq[] = {
        (uint8_t)( irq_mask >> 8 ),
        (uint8_t)irq_mask,
        (uint8_t)( dio1_mask >> 8 ),
        (uint8_t)dio1_mask,
        0U,
        0U,
        0U,
        0U,
    };
    CHECK( command( CMD_SET_DIO_IRQ_PARAMS, irq, sizeof( irq ), NULL, 0U ) );

    esp_err_t service = gpio_install_isr_service( 0 );
    if( ESP_OK != service && ESP_ERR_INVALID_STATE != service )
        return service;
    CHECK( gpio_isr_handler_add( TDECK_SX1262_DIO1_PIN, dio1_isr, NULL ) );

    ready = true;
    ESP_LOGI( TAG, "SX1262 ready" );
    return ESP_OK;
}

bool sx1262_ready( void )
{
    return ready;
}

static uint8_t bandwidth_code( uint16_t a_khz )
{
    switch( a_khz )
    {
        case 62:
            return 0x03U;
        case 125:
            return 0x04U;
        case 500:
            return 0x06U;
        case 250:
        default:
            return 0x05U;
    }
}

esp_err_t sx1262_configure( const sx1262_config_t *a_config )
{
    if( !ready || NULL == a_config || a_config->spreading_factor < 5U ||
        a_config->spreading_factor > 12U || a_config->coding_rate < 5U ||
        a_config->coding_rate > 8U )
        return ESP_ERR_INVALID_ARG;
    CHECK( simple( CMD_SET_STANDBY, 0x00U ) );

    const uint32_t step = (uint32_t)( ( (uint64_t)a_config->frequency_hz << 25 ) / 32000000ULL );
    const uint8_t frequency[] = {
        (uint8_t)( step >> 24 ), (uint8_t)( step >> 16 ), (uint8_t)( step >> 8 ), (uint8_t)step };
    CHECK( command( CMD_SET_RF_FREQUENCY, frequency, sizeof( frequency ), NULL, 0U ) );

    /* Low data rate optimization when a symbol lasts 16 ms or more. */
    const uint16_t khz = 0U == a_config->bandwidth_khz ? 250U : a_config->bandwidth_khz;
    const bool low_rate = ( ( 1UL << a_config->spreading_factor ) / khz ) >= 16UL;
    const uint8_t modulation[] = {
        a_config->spreading_factor,
        bandwidth_code( khz ),
        (uint8_t)( a_config->coding_rate - 4U ),
        low_rate ? 0x01U : 0x00U,
    };
    CHECK( command( CMD_SET_MODULATION_PARAMS, modulation, sizeof( modulation ), NULL, 0U ) );

    const uint8_t packet[] = {
        (uint8_t)( a_config->preamble >> 8 ),
        (uint8_t)a_config->preamble,
        0x00U, /* explicit header */
        0xFFU, /* largest payload */
        0x01U, /* CRC on */
        0x00U, /* standard IQ */
    };
    CHECK( command( CMD_SET_PACKET_PARAMS, packet, sizeof( packet ), NULL, 0U ) );

    /* Datasheet 15.4: with standard IQ, bit 2 of the IQ polarity register must be set. */
    uint8_t iq = 0U;
    CHECK( read_register( REG_IQ_POLARITY, &iq, 1U ) );
    iq |= 0x04U;
    CHECK( write_register( REG_IQ_POLARITY, &iq, 1U ) );

    const uint8_t sync[] = { (uint8_t)( a_config->sync_word >> 8 ), (uint8_t)a_config->sync_word };
    CHECK( write_register( REG_SYNC_WORD, sync, sizeof( sync ) ) );
    const uint8_t boosted = 0x96U;
    CHECK( write_register( REG_RX_GAIN, &boosted, 1U ) );
    uint16_t ignored = 0U;
    return sx1262_take_irq( &ignored );
}

esp_err_t sx1262_receive( void )
{
    if( !ready )
        return ESP_ERR_INVALID_STATE;
    CHECK( simple( CMD_STOP_TIMER_ON_PREAMBLE, 0x00U ) );
    const uint8_t continuous[] = { 0xFFU, 0xFFU, 0xFFU };
    return command( CMD_SET_RX, continuous, sizeof( continuous ), NULL, 0U );
}

esp_err_t sx1262_standby( void )
{
    return ready ? simple( CMD_SET_STANDBY, 0x00U ) : ESP_ERR_INVALID_STATE;
}

esp_err_t sx1262_sleep( void )
{
    /* Warm start keeps the configuration registers. */
    if( !ready )
        return ESP_ERR_INVALID_STATE;
    if( sleeping )
        return ESP_OK;
    const esp_err_t result = simple( CMD_SET_SLEEP, 0x04U );
    if( ESP_OK == result )
    {
        sleeping = true;
        /* The chip ignores NSS for 500 us after entering sleep. */
        esp_rom_delay_us( 600U );
    }
    return result;
}

esp_err_t sx1262_peek_irq( uint16_t *a_flags )
{
    if( !ready || NULL == a_flags )
        return ESP_ERR_INVALID_STATE;
    uint8_t reply[ 2 ] = { 0 };
    const uint8_t nop = 0U;
    CHECK( command( CMD_GET_IRQ_STATUS, &nop, 1U, reply, sizeof( reply ) ) );
    *a_flags = (uint16_t)( ( reply[ 0 ] << 8 ) | reply[ 1 ] );
    return ESP_OK;
}

esp_err_t sx1262_clear_irq( uint16_t a_flags )
{
    if( !ready )
        return ESP_ERR_INVALID_STATE;
    const uint8_t clear[] = { (uint8_t)( a_flags >> 8 ), (uint8_t)a_flags };
    return command( CMD_CLEAR_IRQ_STATUS, clear, sizeof( clear ), NULL, 0U );
}

esp_err_t sx1262_take_irq( uint16_t *a_flags )
{
    CHECK( sx1262_peek_irq( a_flags ) );
    if( 0U == *a_flags )
        return ESP_OK;
    const uint8_t clear[] = { (uint8_t)( *a_flags >> 8 ), (uint8_t)*a_flags };
    return command( CMD_CLEAR_IRQ_STATUS, clear, sizeof( clear ), NULL, 0U );
}

esp_err_t sx1262_read_packet( sx1262_packet_t *a_packet )
{
    if( !ready || NULL == a_packet )
        return ESP_ERR_INVALID_STATE;
    const uint8_t nop = 0U;
    uint8_t buffer[ 2 ] = { 0 };
    CHECK( command( CMD_GET_RX_BUFFER_STATUS, &nop, 1U, buffer, sizeof( buffer ) ) );
    uint8_t status[ 3 ] = { 0 };
    CHECK( command( CMD_GET_PACKET_STATUS, &nop, 1U, status, sizeof( status ) ) );
    a_packet->length = buffer[ 0 ];
    a_packet->rssi_dbm = (int16_t)( -(int16_t)status[ 0 ] / 2 );
    a_packet->snr_db = (float)(int8_t)status[ 1 ] / 4.0f;
    a_packet->signal_dbm = (int16_t)( -(int16_t)status[ 2 ] / 2 );
    if( 0U == a_packet->length )
        return ESP_OK;
    const uint8_t read[] = { buffer[ 1 ], 0U };
    return command( CMD_READ_BUFFER, read, sizeof( read ), a_packet->data, a_packet->length );
}

esp_err_t sx1262_instant_rssi( int16_t *a_dbm )
{
    if( !ready || NULL == a_dbm )
        return ESP_ERR_INVALID_STATE;
    const uint8_t nop = 0U;
    uint8_t value = 0U;
    CHECK( command( CMD_GET_RSSI_INST, &nop, 1U, &value, 1U ) );
    *a_dbm = (int16_t)( -(int16_t)value / 2 );
    return ESP_OK;
}

bool sx1262_dio1_high( void )
{
    return ready && 0 != gpio_get_level( TDECK_SX1262_DIO1_PIN );
}

esp_err_t sx1262_device_errors( uint16_t *a_errors )
{
    if( !ready || NULL == a_errors )
        return ESP_ERR_INVALID_STATE;
    const uint8_t nop = 0U;
    uint8_t value[ 2 ] = { 0 };
    CHECK( command( CMD_GET_DEVICE_ERRORS, &nop, 1U, value, sizeof( value ) ) );
    *a_errors = (uint16_t)( ( value[ 0 ] << 8 ) | value[ 1 ] );
    return ESP_OK;
}
