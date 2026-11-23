/**
    sx1262.h : Minimal Semtech SX1262 LoRa receive driver for the T-Deck
    Description: Brings the T-Deck's SX1262 (TCXO on DIO3, RF switch on DIO2) up on the shared
                 SPI bus and drives it as a LoRa receiver: configure a frequency, modulation and
                 sync word, receive continuously, and fetch packets with their RSSI and SNR.
                 Every command takes the shared SPI bus lock for its own transfer only, so the
                 display and SD card never wait long. Nothing here transmits.
    Copyright 2026 Daniel Wilson
    SPDX-License-Identifier: MIT
*/

#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Largest LoRa payload the radio buffer holds. */
#define SX1262_MAX_PAYLOAD 255U

/* IRQ flags (GetIrqStatus). */
#define SX1262_IRQ_RX_DONE 0x0002U
#define SX1262_IRQ_PREAMBLE 0x0004U
#define SX1262_IRQ_HEADER_VALID 0x0010U
#define SX1262_IRQ_HEADER_ERROR 0x0020U
#define SX1262_IRQ_CRC_ERROR 0x0040U
#define SX1262_IRQ_TIMEOUT 0x0200U

typedef struct
{
    uint32_t frequency_hz;
    uint8_t spreading_factor; /**< 5..12 */
    uint16_t bandwidth_khz;   /**< 125, 250 or 500 (62 for 62.5). */
    uint8_t coding_rate;      /**< Denominator: 5..8 for 4/5..4/8. */
    uint16_t sync_word;       /**< Register value, e.g. 0x24B4 for Meshtastic 0x2B. */
    uint16_t preamble;        /**< Preamble symbols. */
} sx1262_config_t;

typedef struct
{
    uint8_t length;
    int16_t rssi_dbm;   /**< Packet RSSI. */
    float snr_db;       /**< Packet SNR. */
    int16_t signal_dbm; /**< Estimated signal RSSI after despreading. */
    bool crc_error;
    uint8_t data[ SX1262_MAX_PAYLOAD ];
} sx1262_packet_t;

/**
 * @brief Reset the radio, add it to the shared SPI bus and configure the TCXO, RF switch,
 *        regulator, calibration and LoRa packet type.
 * @details Requires bsp_spi_init(). Installs the GPIO ISR service if none is installed.
 * @param a_dio1 Called from the DIO1 interrupt (ISR context); may be NULL.
 */
esp_err_t sx1262_init( void ( *a_dio1 )( void *a_context ), void *a_context );

/** @brief True once sx1262_init() found and configured the chip. */
bool sx1262_ready( void );

/** @brief Apply a receive configuration; leaves the radio in standby. */
esp_err_t sx1262_configure( const sx1262_config_t *a_config );

/** @brief Receive continuously until standby or a new configuration. */
esp_err_t sx1262_receive( void );

/** @brief Put the radio in standby (RC oscillator). */
esp_err_t sx1262_standby( void );

/** @brief Put the radio to sleep (warm start); sx1262_configure() wakes it. */
esp_err_t sx1262_sleep( void );

/** @brief Read and clear the pending IRQ flags. */
esp_err_t sx1262_take_irq( uint16_t *a_flags );

/** @brief Clear the given IRQ flags. */
esp_err_t sx1262_clear_irq( uint16_t a_flags );

/** @brief Read the pending IRQ flags without clearing them. */
esp_err_t sx1262_peek_irq( uint16_t *a_flags );

/** @brief Read the packet the last RX_DONE delivered. */
esp_err_t sx1262_read_packet( sx1262_packet_t *a_packet );

/** @brief Instantaneous RSSI on the configured channel while receiving. */
esp_err_t sx1262_instant_rssi( int16_t *a_dbm );

/** @brief True while DIO1 is high (an enabled IRQ is pending). */
bool sx1262_dio1_high( void );

/** @brief Device error flags (GetDeviceErrors), for diagnostics. */
esp_err_t sx1262_device_errors( uint16_t *a_errors );
