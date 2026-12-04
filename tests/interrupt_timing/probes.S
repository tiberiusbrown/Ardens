#include <avr/io.h>

/* avr-libc has set the stack and cleared r1 before .init3. Fall through. */
.section .init3,"ax",@progbits
    cli
    wdr
    out _SFR_IO_ADDR(MCUSR), r1
    ldi r24, (1 << WDCE) | (1 << WDE)
    sts WDTCSR, r24
    sts WDTCSR, r1
    ldi r24, (1 << CLKPCE)
    sts CLKPR, r24
    sts CLKPR, r1
    ldi r24, (1 << IVCE)
    out _SFR_IO_ADDR(MCUCR), r24
    out _SFR_IO_ADDR(MCUCR), r1

/* The probes own the caller-saved registers. ISRs must preserve Z and SREG. */
.section .text.irq_capture,"ax",@progbits
.macro vector name, id
    .global \name
\name:
    lds r18, TCNT1L
    ldi r19, \id
    rjmp irq_record
.endm

vector TIMER0_COMPA_vect, ('0')
vector TIMER0_OVF_vect, ('W')
vector TIMER1_COMPA_vect, ('A')
vector TIMER1_COMPB_vect, ('B')
vector TIMER1_OVF_vect, ('V')
vector TIMER3_COMPA_vect, ('3')
vector TIMER3_OVF_vect, ('Y')
vector TIMER4_COMPA_vect, ('4')
vector TIMER4_OVF_vect, ('Z')

irq_record:
    st X+, r19
    st X+, r18
    st X+, r20
    movw r24, r30
    in r30, _SFR_IO_ADDR(SPL)
    in r31, _SFR_IO_ADDR(SPH)
    ldd r19, Z+1                  /* stacked word PC, high byte first */
    st X+, r19
    ldd r19, Z+2
    st X+, r19
    movw r30, r24
    sbrs r23, 0
    reti

    /* The priority probe arms this path for the first (Timer0) ISR only. */
    ldi r23, 0
    ldi r22, (1 << OCIE1A)
    sts TIMSK1, r22
    sei
    ldi r20, 0x80
    cli
    lds r18, TCNT1L
    ldi r19, 'X'                  /* a second stamp in the outer ISR */
    rjmp irq_record

.macro trace_init
    ldi r26, lo8(irq_trace)
    ldi r27, hi8(irq_trace)
    clr r20                       /* foreground progress marker */
    clr r23                       /* nesting disabled by default */
.endm

.macro trace_finish
    cli
    sts irq_origin, r21
    movw r24, r26                 /* return the end of the trace */
    ret
.endm

.macro launch
    trace_init
    movw r30, r24                 /* timer control register */
    ldi r22, 1                    /* CPU clock / 1 */
    lds r21, TCNT1L
    sei
    nop
    st Z, r22
.endm

.section .text.probe_latency,"ax",@progbits
.global probe_latency
probe_latency:
    launch
    .rept 72
    nop
    .endr
    trace_finish

/* Same origin and start sequence as launch, with I masked. Enter a NOP
   runway at a different offset on each trial to sample TIFR one cycle later. */
.section .text.probe_flag,"ax",@progbits
.global probe_flag
probe_flag:
    push r28
    push r29
    movw r28, r24                 /* timer control register */
    movw r26, r22                 /* TIFR data-space address */
    ldi r30, lo8(pm(.Lflag_read))
    ldi r31, hi8(pm(.Lflag_read))
    sub r30, r20
    sbc r31, r1
    ldi r22, 1
    lds r21, TCNT1L
    nop
    nop
    st Y, r22
    ijmp
    .rept 64
    nop
    .endr
.Lflag_read:
    ld r24, X
    lds r25, TCNT1L
    sub r25, r21
    subi r25, 2                   /* refer the stamp back to the TIFR load */
    pop r29
    pop r28
    ret

.section .text.probe_enable,"ax",@progbits
.global probe_enable
probe_enable:
    trace_init
    ldi r30, lo8(pm(.Lenable_table))
    ldi r31, hi8(pm(.Lenable_table))
    add r30, r24
    adc r31, r1
    ldi r22, (1 << SREG_I)
    ijmp
.Lenable_table:
    rjmp probe_enable_cases
    rjmp .Lenable_lds
    rjmp .Lenable_lpm
    rjmp .Lenable_call
    rjmp .Lenable_cli
    rjmp .Lout_ldi
    rjmp .Lout_cli

.global probe_enable_cases
probe_enable_cases:
    lds r21, TCNT1L
    sei
    ldi r20, 1
    rjmp .Lenable_done
.Lenable_lds:
    lds r21, TCNT1L
    sei
    lds r20, GPIOR0
    rjmp .Lenable_done
.Lenable_lpm:
    ldi r30, lo8(.Lenable_value)
    ldi r31, hi8(.Lenable_value)
    lds r21, TCNT1L
    sei
    lpm r20, Z
    rjmp .Lenable_done
.Lenable_call:
    lds r21, TCNT1L
    sei
    call .Lenable_target
    rjmp .Lenable_done
.Lenable_cli:
    lds r21, TCNT1L
    sei
    cli
    rjmp .Lenable_reopen
.Lout_ldi:
    lds r21, TCNT1L
    out _SFR_IO_ADDR(SREG), r22
    ldi r20, 1
    rjmp .Lenable_done
.Lout_cli:
    lds r21, TCNT1L
    out _SFR_IO_ADDR(SREG), r22
    cli
.Lenable_reopen:
    ldi r20, 1
    sei
    ldi r20, 2
.Lenable_done:
    .rept 12
    nop
    .endr
    trace_finish
.Lenable_target:
    ldi r20, 3
    ret
.Lenable_value:
    .byte 1, 0

.section .text.probe_phase_call,"ax",@progbits
.global probe_phase_call
probe_phase_call:
    launch
    .rept 12
    nop
    .endr
.global probe_call_site
probe_call_site:
    call .Lphase_target
    .rept 32
    nop
    .endr
    trace_finish
.Lphase_target:
    ret

.section .text.probe_phase_cli,"ax",@progbits
.global probe_phase_cli
probe_phase_cli:
    launch
    .rept 12
    nop
    .endr
    cli
    ldi r20, 1
    .rept 12
    nop
    .endr
    sei
    ldi r20, 2
    .rept 16
    nop
    .endr
    trace_finish

.section .text.probe_priority,"ax",@progbits
.global probe_priority
probe_priority:
    trace_init
    mov r23, r24
    lds r21, TCNT1L
    sei
    .rept 32
    inc r20
    .endr
    trace_finish
