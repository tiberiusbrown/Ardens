#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/pgmspace.h>
#include <stdint.h>
#include <util/delay.h>

enum { ROWS = 8, COLUMNS = 21, MISSING = -1 };

/* The same text that goes to the OLED is available to an emulator test.
   The magic is published only after the SSD1306 upload has finished. */
volatile struct
{
    char magic[4];
    char rows[ROWS][COLUMNS + 1];
} report;

static volatile char* line(uint8_t row, const char* prefix)
{
    volatile char* p = report.rows[row];
    while(*prefix) *p++ = *prefix++;
    return p;
}

static char digit(uint8_t n)
{
    return n < 10 ? '0' + n : 'A' + n - 10;
}

static volatile char* hex_byte(volatile char* p, int value)
{
    if(value < 0)
    {
        char c = value == MISSING ? '-' : '!';
        *p++ = c;
        *p++ = c;
    }
    else
    {
        *p++ = digit((uint8_t)value >> 4);
        *p++ = digit((uint8_t)value & 15);
    }
    return p;
}

/* 5-by-7 glyph columns in SSD1306 page order. */
static const uint8_t digits[10][5] PROGMEM = {
    {0x3e,0x51,0x49,0x45,0x3e}, {0,0x42,0x7f,0x40,0}, {0x42,0x61,0x51,0x49,0x46},
    {0x21,0x41,0x45,0x4b,0x31}, {0x18,0x14,0x12,0x7f,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3c,0x4a,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03}, {0x36,0x49,0x49,0x49,0x36},
    {0x06,0x49,0x49,0x29,0x1e},
};

static const uint8_t letters[26][5] PROGMEM = {
    {0x7e,0x11,0x11,0x11,0x7e}, {0x7f,0x49,0x49,0x49,0x36}, {0x3e,0x41,0x41,0x41,0x22},
    {0x7f,0x41,0x41,0x22,0x1c}, {0x7f,0x49,0x49,0x49,0x41}, {0x7f,0x09,0x09,0x09,0x01},
    {0x3e,0x41,0x49,0x49,0x7a}, {0x7f,0x08,0x08,0x08,0x7f}, {0,0x41,0x7f,0x41,0},
    {0x20,0x40,0x41,0x3f,0x01}, {0x7f,0x08,0x14,0x22,0x41}, {0x7f,0x40,0x40,0x40,0x40},
    {0x7f,0x02,0x0c,0x02,0x7f}, {0x7f,0x04,0x08,0x10,0x7f}, {0x3e,0x41,0x41,0x41,0x3e},
    {0x7f,0x09,0x09,0x09,0x06}, {0x3e,0x41,0x51,0x21,0x5e}, {0x7f,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7f,0x01,0x01}, {0x3f,0x40,0x40,0x40,0x3f},
    {0x1f,0x20,0x40,0x20,0x1f}, {0x3f,0x40,0x38,0x40,0x3f}, {0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
};

static void spi(uint8_t value)
{
    SPDR = value;
    for(uint8_t i = 255; i && !(SPSR & _BV(SPIF)); --i) {}
    (void)SPDR;
}

static void display_report(uint8_t done)
{
    enum { DC = PD4, CS = PD6, RESET = PD7 };
    static const uint8_t commands[] PROGMEM = {
        0xae, 0xd5, 0xf0, 0xa8, 63, 0xd3, 0, 0x40, 0x8d, 0x14,
        0xa1, 0xc8, 0xda, 0x12, 0x81, 0x7f, 0xd9, 0xf1, 0xa4, 0xa6,
        0x20, 0, 0x21, 0, 127, 0x22, 0, 7,
    };
    /* Keep FX and FX-C flash deselected while driving the OLED. */
    PORTE |= _BV(PE2); DDRE |= _BV(PE2);
    PORTD = _BV(CS) | _BV(PD1) | _BV(PD2);
    DDRD = _BV(DC) | _BV(CS) | _BV(RESET) | _BV(PD1) | _BV(PD2);
    PORTB |= _BV(PB0);
    DDRB |= _BV(PB0) | _BV(PB1) | _BV(PB2);
    SPCR = _BV(SPE) | _BV(MSTR);
    _delay_ms(5);
    PORTD |= _BV(RESET);
    _delay_ms(5);
    PORTD &= ~_BV(CS);
    for(uint8_t i = 0; i < sizeof(commands); ++i) spi(pgm_read_byte(commands + i));

    PORTD |= _BV(DC);
    for(uint8_t row = 0; row < ROWS; ++row)
    {
        spi(0);
        for(uint8_t col = 0; col < COLUMNS; ++col)
        {
            char c = report.rows[row][col];
            const uint8_t* glyph = 0;
            if(c >= '0' && c <= '9') glyph = digits[c - '0'];
            if(c >= 'A' && c <= 'Z') glyph = letters[c - 'A'];
            for(uint8_t x = 0; x < 5; ++x)
            {
                uint8_t bits = 0;
                if(glyph) bits = pgm_read_byte(glyph + x);
                if(c == '-' && x > 0 && x < 4) bits = 0x08;
                if(c == '!' && x == 2) bits = 0x5f;
                spi(bits);
            }
            spi(0);
        }
        spi(0);
    }
    PORTD &= ~_BV(DC);
    spi(0xaf);
    PORTD |= _BV(CS);
    if(!done) return;
    report.magic[0] = 'I'; report.magic[1] = 'R';
    report.magic[2] = 'Q'; report.magic[3] = '1';
}

static uint8_t check(uint8_t row, const char* label, uint8_t ea, uint8_t ec)
{
    uint8_t a = TCCR4A, c = TCCR4C;
    volatile char *p = hex_byte(line(row, label), a);
    *p++ = ' ';
    hex_byte(p, c);
    return a == ea && c == ec;
}

int main(void)
{
    cli();
    UDIEN = USBCON = 0;
    PRR0 = PRR1 = 0;
    PORTB |= _BV(PB6) | _BV(PB7);
    DDRB |= _BV(PB6) | _BV(PB7);
    PORTB &= ~_BV(PB6);
    line(0, "TIMER 4 DIRECT");
    line(1, "DISPLAY TEST");
    display_report(0);
    _delay_ms(1500);
    PORTB |= _BV(PB6);
    TCCR4B = TCCR4D = TCCR4E = 0;
    TCCR4A = 0x42;
    TCCR4C = 0;
    uint8_t ok = check(2, "A THEN C   ", 2, 0);
    TCCR4C = 0;
    TCCR4A = 0x42;
    ok &= check(3, "C THEN A   ", 0x42, 0x40);
    TCCR4C = 0xb9;
    ok &= check(4, "WRITE C    ", 0xb2, 0xb9);
    TCCR4A = 0x53;
    ok &= check(5, "WRITE A    ", 0x53, 0x59);
    TCCR4A = 0x0c;
    TCCR4C = 2;
    ok &= check(6, "FOC BITS   ", 0, 0);
    TCCR4A = TCCR4C = 0;
    line(1, "           A  C");
    line(7, ok ? "MATCH" : "MISMATCH");
    display_report(1);
    for(;;) {
        PORTB ^= ok ? _BV(PB7) : _BV(PB6);
        _delay_ms(450);
    }
}
