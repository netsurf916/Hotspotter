#include "notification.h"

#include "event.h"
#include "services/audio/audio_output.h"
#include "services/audio/morse.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdint.h>

#define NOTIFICATION_QUEUE_LENGTH 8U
#define NOTIFICATION_TASK_STACK 4096U
#define NOTIFICATION_TASK_PRIORITY 3U
#define NOTIFICATION_SAMPLE_RATE 16000U
#define NOTIFICATION_TONE_HZ 900U
#define NOTIFICATION_MORSE_UNIT_MS 60U
#define NOTIFICATION_AMPLITUDE 5000
#define NOTIFICATION_CHUNK_SAMPLES 128U

static QueueHandle_t queue;
static TaskHandle_t worker;

static const notification_descriptor_t descriptors[ NOTIFICATION_TYPE_COUNT ] = {
    [NOTIFICATION_INFO] = { NOTIFICATION_INFO, "Information", 'I' },
    [NOTIFICATION_WARNING] = { NOTIFICATION_WARNING, "Warning", 'W' },
    [NOTIFICATION_ERROR] = { NOTIFICATION_ERROR, "Error", 'E' },
    [NOTIFICATION_NETWORK_LOST] = { NOTIFICATION_NETWORK_LOST, "Network lost", 'N' },
    [NOTIFICATION_STORAGE_LOST] = { NOTIFICATION_STORAGE_LOST, "Storage lost", 'S' },
    [NOTIFICATION_CAMERA] = { NOTIFICATION_CAMERA, "Camera event", 'C' },
    [NOTIFICATION_MOTION] = { NOTIFICATION_MOTION, "Motion", 'M' },
    [NOTIFICATION_DOORBELL] = { NOTIFICATION_DOORBELL, "Doorbell", 'D' },
    [NOTIFICATION_STREAM_FAILURE] = { NOTIFICATION_STREAM_FAILURE, "Stream failure", 'F' },
};

const notification_descriptor_t *notification_descriptor( notification_type_t type )
{
    return type >= 0 && type < NOTIFICATION_TYPE_COUNT ? &descriptors[ type ] : NULL;
}

static bool queue_notification( notification_type_t type )
{
    if( !queue || !notification_descriptor( type ) )
        return false;
    return xQueueSend( queue, &type, 0U ) == pdTRUE;
}

bool notification_emit( notification_type_t type )
{
    if( !notification_descriptor( type ) )
        return false;
    event_emit( EVENT_NOTIFICATION, EVENT_SOURCE_NOTIFICATION, (int32_t)type );
    return true;
}

static bool write_segment( bool tone, uint32_t duration_ms )
{
    uint32_t remaining = ( NOTIFICATION_SAMPLE_RATE * duration_ms + 999U ) / 1000U;
    uint32_t phase = 0U;
    int16_t samples[ NOTIFICATION_CHUNK_SAMPLES ];

    while( remaining )
    {
        uint32_t count =
            remaining < NOTIFICATION_CHUNK_SAMPLES ? remaining : NOTIFICATION_CHUNK_SAMPLES;
        for( uint32_t i = 0U; i < count; ++i )
        {
            int16_t sample = 0;
            if( tone )
            {
                phase += NOTIFICATION_TONE_HZ;
                if( phase >= NOTIFICATION_SAMPLE_RATE )
                    phase -= NOTIFICATION_SAMPLE_RATE;
                sample = phase < ( NOTIFICATION_SAMPLE_RATE / 2U ) ? NOTIFICATION_AMPLITUDE
                                                                   : -NOTIFICATION_AMPLITUDE;
            }
            samples[ i ] = sample;
        }
        if( audio_output_write( samples, count, portMAX_DELAY ) != ESP_OK )
            return false;
        remaining -= count;
    }
    return true;
}

static void play_character( char character )
{
    const char *pattern = morse_pattern( character );
    if( !pattern || !pattern[ 0 ] || !audio_output_available() )
        return;

    const audio_format_t format = {
        .sample_rate_hz = NOTIFICATION_SAMPLE_RATE,
        .channels = 1U,
        .bits_per_sample = 16U,
    };

    /* Speaker acquisition is atomic and non-preemptive. If stream/content audio already owns the
       channel, this disposable notification is dropped without touching that owner's I2S state. */
    if( audio_output_open( &format ) != ESP_OK )
        return;

    bool ok = true;
    for( const char *symbol = pattern; *symbol && ok; ++symbol )
    {
        uint32_t units = *symbol == '-' ? 3U : 1U;
        ok = write_segment( true, units * NOTIFICATION_MORSE_UNIT_MS );
        if( ok && symbol[ 1 ] )
            ok = write_segment( false, NOTIFICATION_MORSE_UNIT_MS );
    }
    if( ok )
        (void)write_segment( false, 3U * NOTIFICATION_MORSE_UNIT_MS );
    audio_output_close();
}

static void notification_worker( void *context )
{
    (void)context;
    notification_type_t type;
    for( ;; )
    {
        if( xQueueReceive( queue, &type, portMAX_DELAY ) != pdTRUE )
            continue;
        const notification_descriptor_t *descriptor = notification_descriptor( type );
        if( descriptor )
            play_character( descriptor->morse_character );
    }
}

static void event_observer( const event_t *event, void *context )
{
    (void)context;
    if( !event )
        return;

    notification_type_t type;
    switch( event->type )
    {
        case EVENT_NOTIFICATION:
            if( event->source != EVENT_SOURCE_NOTIFICATION || event->value < 0 ||
                event->value >= NOTIFICATION_TYPE_COUNT )
                return;
            type = (notification_type_t)event->value;
            break;
        case EVENT_WARNING:
            type = NOTIFICATION_WARNING;
            break;
        case EVENT_ERROR:
            type = NOTIFICATION_ERROR;
            break;
        case EVENT_NETWORK_DISCONNECTED:
            type = NOTIFICATION_NETWORK_LOST;
            break;
        case EVENT_STORAGE_LOST:
            type = NOTIFICATION_STORAGE_LOST;
            break;
        default:
            return;
    }

    /* The synchronous event path does no I/O and never waits. A full queue means a disposable alert
       is dropped rather than slowing the producer. */
    (void)queue_notification( type );
}

esp_err_t notification_init( void )
{
    if( queue )
        return ESP_OK;

    queue = xQueueCreate( NOTIFICATION_QUEUE_LENGTH, sizeof( notification_type_t ) );
    if( !queue )
        return ESP_ERR_NO_MEM;
    if( !event_subscribe( event_observer, NULL ) )
    {
        vQueueDelete( queue );
        queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    if( xTaskCreate( notification_worker,
                     "notification",
                     NOTIFICATION_TASK_STACK,
                     NULL,
                     NOTIFICATION_TASK_PRIORITY,
                     &worker ) != pdPASS )
    {
        event_unsubscribe( event_observer, NULL );
        vQueueDelete( queue );
        queue = NULL;
        worker = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
