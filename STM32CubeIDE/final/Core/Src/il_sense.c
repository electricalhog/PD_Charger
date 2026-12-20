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

#if IL_REF_DRIVE
extern DAC_HandleTypeDef hdac3;

/* PB1 = OPAMP3_VOUT; not a final.ioc label (the OPAMP is configured here). */
#define IL_REF_GPIO_Port GPIOB
#define IL_REF_Pin       GPIO_PIN_1

/* OPAMP3_CSR (RM0440 25.5.3): VM_SEL = 11 follower (feedback inside the
 * OPAMP, PB2 unused), VP_SEL = 11 DAC3_CH2, OPAINTOEN = 0 (output on PB1).
 * The AD8410A's REF pins are a 30 kohm load with no capacitor on the node,
 * inside OPAMP3's CLOAD / ILOAD limits. */
#define OPAMP3_CSR_INT_FOLLOW_DAC3_CH2 ((3u << OPAMP_CSR_VMSEL_Pos) | (3u << OPAMP_CSR_VPSEL_Pos))
#endif

void il_sense_ref_init(void)
{
#if IL_REF_DRIVE
    __HAL_RCC_SYSCFG_CLK_ENABLE();   /* SYSCFG + COMP + VREFBUF + OPAMP clock */
    __HAL_RCC_GPIOB_CLK_ENABLE();
    GPIO_InitTypeDef g = {0};
    g.Pin  = IL_REF_Pin;
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(IL_REF_GPIO_Port, &g);
    /* DAC3 CH2: MX_DAC3_Init configured it (internal, unbuffered, no trigger)
     * and nothing started it.  Value first, then enable. */
    (void)HAL_DAC_SetValue(&hdac3, DAC_CHANNEL_2, DAC_ALIGN_12B_R, IL_REF_DAC_COUNTS);
    (void)HAL_DAC_Start(&hdac3, DAC_CHANNEL_2);
    OPAMP3->CSR = OPAMP3_CSR_INT_FOLLOW_DAC3_CH2;
    OPAMP3->CSR = OPAMP3_CSR_INT_FOLLOW_DAC3_CH2 | OPAMP_CSR_OPAMPxEN;
    /* OPAMP wake-up (t_WAKEUP, datasheet) and DAC settling: a few us. */
    for (volatile uint32_t d = 0u; d < 2000u; d++) { }
#endif
}

void il_sense_set_ref_mv(uint32_t mv)
{
#if IL_REF_DRIVE
    if (mv > 3000u) { mv = 3000u; }   /* keep IL_MON inside the ADC / COMP1 range */
    DAC3->DHR12R2 = (mv * DAC_FULL_SCALE_COUNTS + 1650u) / 3300u;   /* no trigger on CH2 */
#else
    (void)mv;
#endif
}
