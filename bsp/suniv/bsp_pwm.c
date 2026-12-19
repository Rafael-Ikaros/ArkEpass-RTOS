#include "bsp_pwm.h"
#include "suniv_regs.h"

/* Port E (index 4): base = PIO + 4 * 0x24 = PIO + 0x90 */
#define PIO_PE_CFG1         (SUNIV_PIO_BASE + 0x90 + 0x04)

#define PWM_CTRL_REG        (SUNIV_PWM_BASE + 0x00)
#define PWM_CH0_PRD_REG     (SUNIV_PWM_BASE + 0x04)

#define PWM_PRESCAL_BYPASS  0x0FUL
#define PWM_EN              BIT(4)
#define PWM_ACT_STATE       BIT(5)
#define PWM_CLK_GATING      BIT(6)

/* 24 MHz / 240 = 100 kHz (matches epass.dtsi pwms = <&pwm 0 10000 0>) */
#define PWM0_PERIOD_CYCLES  240U

static uint8_t s_cur_duty = 0;

void bsp_pwm0_init(void)
{
    uint32_t val;

    /* Enable PIO clock gate */
    REG32(SUNIV_CCU_BASE + 0x068) |= BIT(19);

    /* Configure PE12 (bits [18:16] in PE_CFG1) to function 4 (PWM0) */
    val = REG32(PIO_PE_CFG1);
    val &= ~(0x7UL << 16);
    val |= (0x4UL << 16);
    REG32(PIO_PE_CFG1) = val;

    /* Setup prescaler bypass (/1), active high, gated clock, enabled */
    REG32(PWM_CH0_PRD_REG) = ((PWM0_PERIOD_CYCLES - 1U) << 16) | 0U;
    REG32(PWM_CTRL_REG) = PWM_PRESCAL_BYPASS | PWM_ACT_STATE | PWM_CLK_GATING | PWM_EN;
    s_cur_duty = 0;
}

void bsp_pwm0_set_backlight(uint8_t duty_0_to_255)
{
    uint32_t dty = ((uint32_t)duty_0_to_255 * PWM0_PERIOD_CYCLES + 127U) / 255U;
    if (dty > PWM0_PERIOD_CYCLES) {
        dty = PWM0_PERIOD_CYCLES;
    }
    s_cur_duty = duty_0_to_255;
    REG32(PWM_CH0_PRD_REG) = ((PWM0_PERIOD_CYCLES - 1U) << 16) | (dty & 0xFFFFU);
    if (duty_0_to_255 == 0U) {
        REG32(PWM_CTRL_REG) = PWM_PRESCAL_BYPASS | PWM_ACT_STATE | PWM_CLK_GATING;
    } else {
        REG32(PWM_CTRL_REG) = PWM_PRESCAL_BYPASS | PWM_ACT_STATE | PWM_CLK_GATING | PWM_EN;
    }
}

uint8_t bsp_pwm0_get_backlight(void)
{
    return s_cur_duty;
}

void bsp_pwm0_set_brightness_level(int level_1_to_9)
{
    /* Matches epass.dtsi brightness-levels = <0 4 8 16 32 64 128 196 220 255> */
    static const uint8_t curve[10] = { 0, 4, 8, 16, 32, 64, 128, 196, 220, 255 };
    if (level_1_to_9 < 0) {
        level_1_to_9 = 0;
    } else if (level_1_to_9 > 9) {
        level_1_to_9 = 9;
    }
    bsp_pwm0_set_backlight(curve[level_1_to_9]);
}
