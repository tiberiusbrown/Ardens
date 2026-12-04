#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/pgmspace.h>
#include <stdint.h>
#include <util/delay.h>

enum { LATENCY = 1, ENABLE, PHASE, PRIORITY };
enum { ROWS = 8, COLUMNS = 21, MISSING = -1, INVALID = -2 };

typedef struct
{
    uint8_t id, time, marker, pc_hi, pc_lo;
} trace_t;

volatile trace_t irq_trace[12];
volatile uint8_t irq_origin;

/* The same text that goes to the OLED is available to an emulator test.
   The magic is published only after the SSD1306 upload has finished. */
volatile struct
{
    char magic[4];
    char rows[ROWS][COLUMNS + 1];
} irq_report;

extern volatile trace_t* probe_latency(volatile uint8_t* control);
extern uint16_t probe_flag(volatile uint8_t* control, volatile uint8_t* flags, uint8_t phase);
extern volatile trace_t* probe_enable(uint8_t variant);
extern volatile trace_t* probe_phase_call(volatile uint8_t* control);
extern volatile trace_t* probe_phase_cli(volatile uint8_t* control);
extern volatile trace_t* probe_priority(uint8_t nest);
extern void probe_enable_cases(void);
extern void probe_call_site(void);

_Static_assert(sizeof(trace_t) == 5, "The assembly trace layout changed");

static volatile char* line(uint8_t row, const char* prefix)
{
    volatile char* p = irq_report.rows[row];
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

static int cycles(volatile const trace_t* t)
{
    return (uint8_t)(t->time - irq_origin);
}

static int pc_offset(volatile const trace_t* t, void (*base)(void))
{
    uint16_t pc = (uint16_t)t->pc_hi << 8 | t->pc_lo;
    return (uint8_t)(pc - (uintptr_t)base);
}

static int single_trace(volatile const trace_t* end, char id)
{
    if(end == irq_trace) return MISSING;
    if(end != irq_trace + 1 || irq_trace[0].id != id) return INVALID;
    return cycles(irq_trace);
}

static void stop_timers(void)
{
    TIMSK0 = TIMSK1 = TIMSK3 = TIMSK4 = 0;
    TCCR0B = TCCR1B = TCCR3B = TCCR4B = 0;
    TIFR0 = TIFR1 = TIFR3 = TIFR4 = 0xff;
    GTCCR = 0;
}

static void init(void)
{
    EIMSK = PCICR = 0;
    UDIEN = USBCON = 0;
    ADCSRA = SPCR = TWCR = UCSR1B = EECR = 0;
    ACSR = _BV(ACD);
    PLLCSR = PLLFRQ = 0;
    PRR0 = PRR1 = 0;
    stop_timers();
    TCCR0A = TCCR1A = TCCR1C = TCCR3A = TCCR3C = 0;
    TCCR4A = TCCR4C = TCCR4D = TCCR4E = 0;
    GPIOR0 = 1;
}

typedef struct
{
    volatile uint8_t* control;
    volatile uint8_t* flags;
    uint8_t compare_bit, overflow_bit;
    char compare_id, overflow_id;
} source_t;

static const source_t sources[] = {
    { &TCCR0B, &TIFR0, _BV(OCF0A), _BV(TOV0), '0', 'W' },
    { &TCCR1B, &TIFR1, _BV(OCF1A), _BV(TOV1), 'A', 'V' },
    { &TCCR3B, &TIFR3, _BV(OCF3A), _BV(TOV3), '3', 'Y' },
    { &TCCR4B, &TIFR4, _BV(OCF4A), _BV(TOV4), '4', 'Z' },
};

static void prepare_source(const source_t* s, uint8_t compare, uint8_t overflow)
{
    stop_timers();
    TCNT1 = 0;
    uint8_t mask = overflow ? s->overflow_bit : s->compare_bit;
    if(s->control == &TCCR0B)
    {
        TCNT0 = overflow ? 0xe8 : 0;
        OCR0A = compare;
        TIMSK0 = mask;
    }
    else if(s->control == &TCCR1B)
    {
        TCNT1 = overflow ? 0xffe8 : 0;
        OCR1A = compare;
        TIMSK1 = mask;
    }
    else if(s->control == &TCCR3B)
    {
        TCNT3 = overflow ? 0xffe8 : 0;
        OCR3A = compare;
        TIMSK3 = mask;
    }
    else
    {
        TC4H = 3;
        OCR4C = 0xff;
        TC4H = 0;
        OCR4A = compare;
        TC4H = overflow ? 3 : 0;
        TCNT4L = overflow ? 0xe8 : 0;
        TIMSK4 = mask;
    }
    if(s->control != &TCCR1B) TCCR1B = 1;
}

static int measure_flag(const source_t* s, uint8_t compare, uint8_t overflow)
{
    uint8_t mask = overflow ? s->overflow_bit : s->compare_bit;
    for(uint8_t phase = 0; phase <= 64; ++phase)
    {
        prepare_source(s, compare, overflow);
        uint16_t sample = probe_flag(s->control, s->flags, phase);
        if(sample & mask) return sample >> 8;
    }
    return MISSING;
}

static void latency_report(void)
{
    line(0, "IRQ LATENCY V1 HEX");
    line(1, "    COMP A   OVERFLOW");
    line(2, "T  F  I  D   F  I  D");
    for(uint8_t i = 0; i < sizeof(sources) / sizeof(sources[0]); ++i)
    {
        const source_t* s = &sources[i];
        volatile char* p = line(i + 3, "   ");
        irq_report.rows[i + 3][0] = "0134"[i];
        for(uint8_t overflow = 0; overflow <= 1; ++overflow)
        {
            int flag = measure_flag(s, 24, overflow);
            prepare_source(s, 24, overflow);
            int irq = single_trace(probe_latency(s->control), overflow ? s->overflow_id : s->compare_id);
            p = hex_byte(p, flag);
            *p++ = ' ';
            p = hex_byte(p, irq);
            *p++ = ' ';
            p = hex_byte(p, flag < 0 ? flag : irq < 0 ? irq : (uint8_t)(irq - flag));
            if(!overflow)
            {
                *p++ = ' ';
                *p++ = ' ';
            }
        }
    }
}

static void enable_report(void)
{
    static const char* const labels[] = {
        "SEI LDI  ", "SEI LDS  ", "SEI LPM  ", "SEI CALL ",
        "SEI CLI  ", "OUT LDI  ", "OUT CLI  ",
    };
    line(0, "EN V1    AT MK PC");
    for(uint8_t i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i)
    {
        prepare_source(&sources[0], 24, 0);
        TCCR0B = 1;
        __builtin_avr_delay_cycles(48);
        TCCR0B = 0;
        int time = INVALID;
        if(TIFR0 & _BV(OCF0A)) time = single_trace(probe_enable(i), '0');
        volatile char* p = hex_byte(line(i + 1, labels[i]), time);
        *p++ = ' ';
        p = hex_byte(p, time < 0 ? time : irq_trace[0].marker);
        *p++ = ' ';
        hex_byte(p, time < 0 ? time : pc_offset(irq_trace, probe_enable_cases));
    }
}

static void phase_report(void)
{
    line(0, "P1 OC F  I  PC J  MK");
    for(uint8_t i = 0; i < 7; ++i)
    {
        const source_t* s = &sources[0];
        uint8_t compare = 12 + i;
        int flag = measure_flag(s, compare, 0);
        prepare_source(s, compare, 0);
        int call_time = single_trace(probe_phase_call(s->control), '0');
        int pc = call_time < 0 ? call_time : pc_offset(irq_trace, probe_call_site);
        prepare_source(s, compare, 0);
        int cli_time = single_trace(probe_phase_cli(s->control), '0');

        volatile char* p = hex_byte(line(i + 1, "   "), compare);
        *p++ = ' ';
        p = hex_byte(p, flag);
        *p++ = ' ';
        p = hex_byte(p, call_time);
        *p++ = ' ';
        p = hex_byte(p, pc);
        *p++ = ' ';
        p = hex_byte(p, cli_time);
        *p++ = ' ';
        hex_byte(p, cli_time < 0 ? cli_time : irq_trace[0].marker);
    }
}

static uint8_t prepare_priority(uint8_t nest)
{
    stop_timers();
    TCNT0 = TCNT1 = TCNT3 = 0;
    TC4H = 3;
    OCR4C = 0xff;
    TC4H = 0;
    OCR4A = 24;
    TC4H = 0;
    TCNT4L = 0;
    OCR0A = OCR1A = OCR1B = OCR3A = 24;
    TIMSK0 = _BV(OCIE0A);
    if(!nest)
    {
        TIMSK1 = _BV(OCIE1A) | _BV(OCIE1B);
        TIMSK3 = _BV(OCIE3A);
        TIMSK4 = _BV(OCIE4A);
    }
    TCCR1B = TCCR0B = TCCR3B = TCCR4B = 1;
    __builtin_avr_delay_cycles(64);
    TCCR0B = TCCR3B = TCCR4B = 0;
    return (TIFR1 & (_BV(OCF1A) | _BV(OCF1B))) == (_BV(OCF1A) | _BV(OCF1B)) &&
        (TIFR0 & _BV(OCF0A)) && (TIFR3 & _BV(OCF3A)) && (TIFR4 & _BV(OCF4A));
}

static void priority_report(void)
{
    line(0, "IRQ PRIORITY V1 HEX");
    for(uint8_t nest = 0; nest <= 1; ++nest)
    {
        uint8_t row = nest ? 4 : 1;
        volatile char* ids = line(row, nest ? "NEST " : "ALL  ");
        volatile char* times = line(row + 1, "AT   ");
        volatile char* marks = line(row + 2, "MK   ");
        if(!prepare_priority(nest))
        {
            line(row + 1, "FLAGS MISSING");
            continue;
        }
        volatile const trace_t* end = probe_priority(nest);
        for(volatile const trace_t* t = irq_trace; t != end && t != irq_trace + 5; ++t)
        {
            *ids++ = ' ';
            *ids++ = t->id;
            *ids++ = ' ';
            times = hex_byte(times, cycles(t));
            *times++ = ' ';
            marks = hex_byte(marks, t->marker);
            *marks++ = ' ';
        }
        if(end - irq_trace != (nest ? 3 : 5)) *ids = '!';
    }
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
    while(!(SPSR & _BV(SPIF))) {}
    (void)SPDR;
}

static void display_report(void)
{
    enum { DC = PD4, CS = PD6, RESET = PD7 };
    static const uint8_t commands[] PROGMEM = {
        0xae, 0xd5, 0xf0, 0xa8, 63, 0xd3, 0, 0x40, 0x8d, 0x14,
        0xa1, 0xc8, 0xda, 0x12, 0x81, 0x7f, 0xd9, 0xf1, 0xa4, 0xa6,
        0x20, 0, 0x21, 0, 127, 0x22, 0, 7,
    };
    /* Deselect the FX flash on the TX and RX flash-select variants. */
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
            char c = irq_report.rows[row][col];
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
    irq_report.magic[0] = 'I';
    irq_report.magic[1] = 'R';
    irq_report.magic[2] = 'Q';
    irq_report.magic[3] = '1';
}

int main(void)
{
    init();
    if(PROBE == LATENCY) latency_report();
    if(PROBE == ENABLE) enable_report();
    if(PROBE == PHASE) phase_report();
    if(PROBE == PRIORITY) priority_report();
    stop_timers();
    display_report();
    for(;;) {}
}
