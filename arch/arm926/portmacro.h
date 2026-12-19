#ifndef PORTMACRO_H
#define PORTMACRO_H

#ifdef __cplusplus
extern "C" {
#endif

#define portCHAR          char
#define portFLOAT         float
#define portDOUBLE        double
#define portLONG          long
#define portSHORT         short
#define portSTACK_TYPE    uint32_t
#define portBASE_TYPE     portLONG

typedef portSTACK_TYPE   StackType_t;
typedef long             BaseType_t;
typedef unsigned long    UBaseType_t;

#if ( configTICK_TYPE_WIDTH_IN_BITS == TICK_TYPE_WIDTH_16_BITS )
    typedef uint16_t     TickType_t;
    #define portMAX_DELAY    ( TickType_t ) 0xffff
#elif ( configTICK_TYPE_WIDTH_IN_BITS == TICK_TYPE_WIDTH_32_BITS )
    typedef uint32_t     TickType_t;
    #define portMAX_DELAY    ( TickType_t ) ( 0xFFFFFFFFUL )
#else
    #error configTICK_TYPE_WIDTH_IN_BITS set to unsupported tick type width.
#endif

#define portSTACK_GROWTH      ( -1 )
#define portTICK_PERIOD_MS    ( ( TickType_t ) 1000 / configTICK_RATE_HZ )
#define portBYTE_ALIGNMENT    8
#define portNOP()             __asm volatile ( "NOP" )
#define portMEMORY_BARRIER()  __asm volatile ( "" ::: "memory" )

#define portRESTORE_CONTEXT()                                                 \
    {                                                                         \
        extern volatile void * volatile pxCurrentTCB;                         \
        extern volatile uint32_t ulCriticalNesting;                           \
                                                                              \
        __asm volatile (                                                      \
            "LDR    R0, =pxCurrentTCB                                   \n\t" \
            "LDR    R0, [R0]                                            \n\t" \
            "LDR    LR, [R0]                                            \n\t" \
                                                                              \
            "LDR    R0, =ulCriticalNesting                              \n\t" \
            "LDMFD  LR!, {R1}                                           \n\t" \
            "STR    R1, [R0]                                            \n\t" \
                                                                              \
            "LDMFD  LR!, {R0}                                           \n\t" \
            "MSR    SPSR_cxsf, R0                                       \n\t" \
                                                                              \
            "LDMFD  LR, {R0-R14}^                                       \n\t" \
            "NOP                                                        \n\t" \
                                                                              \
            "LDR    LR, [LR, #+60]                                      \n\t" \
            "SUBS   PC, LR, #4                                          \n\t" \
            );                                                                \
        ( void ) ulCriticalNesting;                                           \
        ( void ) pxCurrentTCB;                                                \
    }

#define portSAVE_CONTEXT()                                                    \
    {                                                                         \
        extern volatile void * volatile pxCurrentTCB;                         \
        extern volatile uint32_t ulCriticalNesting;                           \
                                                                              \
        __asm volatile (                                                      \
            "STMDB  SP!, {R0}                                           \n\t" \
                                                                              \
            "STMDB  SP, {SP}^                                           \n\t" \
            "NOP                                                        \n\t" \
            "SUB    SP, SP, #4                                          \n\t" \
            "LDMIA  SP!, {R0}                                           \n\t" \
                                                                              \
            "STMDB  R0!, {LR}                                           \n\t" \
            "MOV    LR, R0                                              \n\t" \
            "LDMIA  SP!, {R0}                                           \n\t" \
                                                                              \
            "STMDB  LR, {R0-LR}^                                        \n\t" \
            "NOP                                                        \n\t" \
            "SUB    LR, LR, #60                                         \n\t" \
                                                                              \
            "MRS    R0, SPSR                                            \n\t" \
            "STMDB  LR!, {R0}                                           \n\t" \
                                                                              \
            "LDR    R0, =ulCriticalNesting                              \n\t" \
            "LDR    R0, [R0]                                            \n\t" \
            "STMDB  LR!, {R0}                                           \n\t" \
                                                                              \
            "LDR    R0, =pxCurrentTCB                                   \n\t" \
            "LDR    R0, [R0]                                            \n\t" \
            "STR    LR, [R0]                                            \n\t" \
            );                                                                \
        ( void ) ulCriticalNesting;                                           \
        ( void ) pxCurrentTCB;                                                \
    }

extern volatile uint32_t ulPortYieldRequired;
#define portYIELD_FROM_ISR( x ) do { if ( ( x ) != pdFALSE ) ulPortYieldRequired = 1; } while ( 0 )
#define portEND_SWITCHING_ISR( x ) portYIELD_FROM_ISR( x )
#define portYIELD()             __asm volatile ( "SWI 0" ::: "memory" )

#define portDISABLE_INTERRUPTS()                                       \
    __asm volatile (                                                   \
        "STMDB  SP!, {R0}       \n\t"                                  \
        "MRS    R0, CPSR        \n\t"                                  \
        "ORR    R0, R0, #0xC0   \n\t"                                  \
        "MSR    CPSR_c, R0      \n\t"                                  \
        "LDMIA  SP!, {R0}           " ::: "memory" )

#define portENABLE_INTERRUPTS()                                        \
    __asm volatile (                                                   \
        "STMDB  SP!, {R0}       \n\t"                                  \
        "MRS    R0, CPSR        \n\t"                                  \
        "BIC    R0, R0, #0xC0   \n\t"                                  \
        "MSR    CPSR_c, R0      \n\t"                                  \
        "LDMIA  SP!, {R0}           " ::: "memory" )

extern void vPortEnterCritical( void );
extern void vPortExitCritical( void );

#define portENTER_CRITICAL()    vPortEnterCritical()
#define portEXIT_CRITICAL()     vPortExitCritical()

static inline BaseType_t xPortIsInsideInterrupt( void )
{
    uint32_t cpsr;
    __asm volatile ( "MRS %0, CPSR" : "=r" ( cpsr ) );
    uint32_t mode = cpsr & 0x1FUL;
    return ( mode == 0x12UL || mode == 0x11UL ) ? 1L : 0L;
}

static inline UBaseType_t ulPortSetInterruptMaskFromISR( void )
{
    uint32_t old_cpsr, tmp;
    __asm volatile (
        "MRS %0, CPSR       \n\t"
        "ORR %1, %0, #0xC0  \n\t"
        "MSR CPSR_c, %1     \n\t"
        : "=r" ( old_cpsr ), "=r" ( tmp )
        :
        : "memory" );
    return ( UBaseType_t ) old_cpsr;
}

static inline void vPortClearInterruptMaskFromISR( UBaseType_t uxSavedStatus )
{
    __asm volatile (
        "MSR CPSR_c, %0"
        :
        : "r" ( ( uint32_t ) uxSavedStatus )
        : "memory" );
}

#define portSET_INTERRUPT_MASK_FROM_ISR()        ulPortSetInterruptMaskFromISR()
#define portCLEAR_INTERRUPT_MASK_FROM_ISR( x )   vPortClearInterruptMaskFromISR( x )

#define portTASK_FUNCTION_PROTO( vFunction, pvParameters )    void vFunction( void * pvParameters )
#define portTASK_FUNCTION( vFunction, pvParameters )          void vFunction( void * pvParameters )

#ifdef __cplusplus
}
#endif

#endif /* PORTMACRO_H */
