/**
 * @file    il_sense.c
 * @brief   MCU-driven REF for the IL_MON amplifier: DAC3 CH2 -> OPAMP3
 *          follower -> PB1 (il_sense.h).  Registers written directly: the HAL
 *          OPAMP module is not enabled in this project, and keeping it out of
 *          final.ioc keeps the CubeMX-generated files untouched.
 */

#include "il_sense.h"
#include "main.h"
#include "stm32g4xx_hal.h"

extern DAC_HandleTypeDef hdac3;

volatile int16_t il_sense_zero_counts = (int16_t)(IL_DIFF_ZERO_COUNTS + IL_DIFF_TRIM_COUNTS);
_Static_assert(IL_DIFF_TRIM_COUNTS == -10 || IL_ZERO_TRIM_MV != -16, "trim conversion");

/* OPAMP3_CSR (RM0440 25.5.3): VM_SEL = 00, inverting input on the VINM0 pin
 * (PB2, RM0440 Table 204), VP_SEL = 11 DAC3_CH2, OPAINTOEN = 0 (output on
 * the PB1 pin), normal speed, factory trim.
 * External follower: PB1 -> R_iso -> REF node (bypass cap to GND) -> PB2,
 * plus a small cap PB1 -> PB2.  The loop holds the REF node itself at the
 * DAC level, so R_iso's DC drop (and the gain error it would add in the
 * MCP6C02's gain network) is inside the loop; R_iso keeps the bypass cap
 * off the OPAMP output (CLOAD <= 50 pF, DS12288 Table 80). */
#define OPAMP3_CSR_FOLLOW_DAC3_CH2 ((0u << OPAMP_CSR_VMSEL_Pos) | (3u << OPAMP_CSR_VPSEL_Pos))
/* IL_REF_DRIVE: VM_SEL = 11 follower (feedback inside the OPAMP, PB2 unused),
 * VP_SEL = 11 DAC3_CH2, output on PB1.  The AD8410A's REF pins are a 30 kohm
 * load with no capacitor on the node, inside OPAMP3's CLOAD / ILOAD limits. */
#define OPAMP3_CSR_INT_FOLLOW_DAC3_CH2 ((3u << OPAMP_CSR_VMSEL_Pos) | (3u << OPAMP_CSR_VPSEL_Pos))

void il_sense_ref_init(void)
{
#if IL_SENSE_DIFF
    __HAL_RCC_SYSCFG_CLK_ENABLE();   /* SYSCFG + COMP + VREFBUF + OPAMP clock */
    __HAL_RCC_GPIOB_CLK_ENABLE();

    /* PB1 (OPAMP3_VOUT, ADC1_INN11), PB2 (OPAMP3_VINM0, feedback) and PB12
     * (ADC1_IN11): analog, the reset state, set here so a later GPIO init
     * cannot leave them digital. */
    GPIO_InitTypeDef g = {0};
    g.Pin  = PIN_IL_REF_PIN | PIN_IL_FB_PIN | PIN_IL_ADC_PIN;
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOB, &g);

    /* DAC3 CH2: MX_DAC3_Init configured it (internal, unbuffered, no trigger)
     * and nothing started it.  Value first, then enable. */
    (void)HAL_DAC_SetValue(&hdac3, DAC_CHANNEL_2, DAC_ALIGN_12B_R, IL_REF_DAC_COUNTS);
    (void)HAL_DAC_Start(&hdac3, DAC_CHANNEL_2);

    OPAMP3->CSR = OPAMP3_CSR_FOLLOW_DAC3_CH2;
    OPAMP3->CSR = OPAMP3_CSR_FOLLOW_DAC3_CH2 | OPAMP_CSR_OPAMPxEN;

    /* OPAMP wake-up (t_WAKEUP, datasheet) and DAC settling: a few us. */
    for (volatile uint32_t d = 0u; d < 2000u; d++) { }
#elif IL_REF_DRIVE
    __HAL_RCC_SYSCFG_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    GPIO_InitTypeDef g = {0};
    g.Pin  = PIN_IL_REF_PIN;
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOB, &g);
    (void)HAL_DAC_SetValue(&hdac3, DAC_CHANNEL_2, DAC_ALIGN_12B_R, IL_REF_DAC_COUNTS);
    (void)HAL_DAC_Start(&hdac3, DAC_CHANNEL_2);
    OPAMP3->CSR = OPAMP3_CSR_INT_FOLLOW_DAC3_CH2;
    OPAMP3->CSR = OPAMP3_CSR_INT_FOLLOW_DAC3_CH2 | OPAMP_CSR_OPAMPxEN;
    for (volatile uint32_t d = 0u; d < 2000u; d++) { }
#endif
}

void il_sense_set_ref_mv(uint32_t mv)
{
#if IL_SENSE_DIFF || IL_REF_DRIVE
#if IL_SENSE_DIFF
    if (mv > IL_REF_MAX_MV) { mv = IL_REF_MAX_MV; }   /* the MCP6C02's REF range */
#else
    if (mv > 3000u) { mv = 3000u; }                   /* keep IL_MON inside the ADC / COMP1 range */
#endif
    const uint32_t c = (mv * DAC_FULL_SCALE_COUNTS + 1650u) / 3300u;
    DAC3->DHR12R2 = c;   /* no trigger on CH2: DOR2 follows on the next APB clock */
#else
    (void)mv;
#endif
}
