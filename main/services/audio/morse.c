#include "morse.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <ctype.h>
#include <stddef.h>

typedef struct
{
    char character;
    const char *pattern;
} morse_entry_t;

static const morse_entry_t entries[] = {
    { 'A', ".-" },      { 'B', "-..." },   { 'C', "-.-." },   { 'D', "-.." },    { 'E', "." },
    { 'F', "..-." },    { 'G', "--." },    { 'H', "...." },   { 'I', ".." },     { 'J', ".---" },
    { 'K', "-.-" },     { 'L', ".-.." },   { 'M', "--" },     { 'N', "-." },     { 'O', "---" },
    { 'P', ".--." },    { 'Q', "--.-" },   { 'R', ".-." },    { 'S', "..." },    { 'T', "-" },
    { 'U', "..-" },     { 'V', "...-" },   { 'W', ".--" },    { 'X', "-..-" },   { 'Y', "-.--" },
    { 'Z', "--.." },    { '0', "-----" },  { '1', ".----" },  { '2', "..---" },  { '3', "...--" },
    { '4', "....-" },   { '5', "....." },  { '6', "-...." },  { '7', "--..." },  { '8', "---.." },
    { '9', "----." },   { '.', ".-.-.-" }, { ',', "--..--" }, { ':', "---..." }, { '?', "..--.." },
    { '\'', ".----." }, { '-', "-....-" }, { '/', "-..-." },  { '(', "-.--." },  { ')', "-.--.-" },
    { '"', ".-..-." },  { '=', "-...-" },  { '+', ".-.-." },  { '@', ".--.-." }, { ' ', "" },
};

static const char supported_characters[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,:?'-/()\"=+@";

const char *morse_pattern( char character )
{
    int upper = toupper( (unsigned char)character );
    for( size_t i = 0U; i < sizeof( entries ) / sizeof( entries[ 0 ] ); ++i )
        if( upper == (unsigned char)entries[ i ].character )
            return entries[ i ].pattern;
    return NULL;
}

const char *morse_supported_characters( void )
{
    return supported_characters;
}

void morse_play_letter(
    char letter, uint32_t unit_ms, uint16_t tone_hz, morse_tone_fn tone, void *context )
{
    const char *pattern = morse_pattern( letter );
    if( !pattern || !pattern[ 0 ] || !tone || !unit_ms )
        return;

    for( const char *symbol = pattern; *symbol; ++symbol )
    {
        uint32_t on_units = *symbol == '-' ? 3U : 1U;
        tone( true, tone_hz, context );
        vTaskDelay( pdMS_TO_TICKS( on_units * unit_ms ) );
        tone( false, tone_hz, context );
        if( symbol[ 1 ] )
            vTaskDelay( pdMS_TO_TICKS( unit_ms ) );
    }
    vTaskDelay( pdMS_TO_TICKS( 3U * unit_ms ) );
}
