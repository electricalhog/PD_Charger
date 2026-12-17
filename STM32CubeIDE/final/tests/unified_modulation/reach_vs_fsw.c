/* ZVS reach of the unified law against switching frequency (host tool, not a test).
 *
 *   make -C STM32CubeIDE/final/tests/unified_modulation reach
 *   ./build/reach_vs_fsw [I_ZVS_A] [D4_MIN_NS] [L_UH]   (defaults 1.0 A, 50 ns, 4.7 uH)
 *
 * For each frequency and V_in / V_out pair: the largest I_out the law still plans
 * with all four edges soft (FORWARD or PEAK; past it, HEAVY hard-switches two edges).
 * -1 means no plan at all at that frequency (the intervals do not fit the period).
 * I_ZVS is the valley the edges swing on: a node of C_sw swings V in C_sw * V / I_ZVS
 * (2.5 nF, 20 V, 1 A: 50 ns, inside the firmware's 60 ns dead-time ceiling).
 */
#include <stdio.h>
#include <stdlib.h>

#include "unified_modulation.h"

int main(int argc, char **argv)
{
    const float i_zvs = argc > 1 ? strtof(argv[1], NULL) : 1.0f;
    const float d4_min = (argc > 2 ? strtof(argv[2], NULL) : 50.0f) * 1e-9f;
    const float l = (argc > 3 ? strtof(argv[3], NULL) : 4.7f) * 1e-6f;
    const float fsws[] = { 200e3f, 400e3f, 1e6f, 2e6f, 4e6f };
    const float pairs[][2] = { { 12, 5 }, { 12, 12 }, { 12, 20 }, { 24, 12 }, { 24, 20 }, { 20, 28 } };
    printf("L %.2f uH, I_zvs %.2f A, d4_min %.0f ns; max I_out [A] with all edges soft\n", l * 1e6f, i_zvs, d4_min * 1e9f);
    printf("  V_in->V_out ");
    for (unsigned f = 0; f < sizeof fsws / sizeof fsws[0]; f++) { printf(" %7.0f kHz", fsws[f] * 1e-3f); }
    printf("\n");
    for (unsigned k = 0; k < sizeof pairs / sizeof pairs[0]; k++)
    {
        printf("  %4.0f -> %4.0f ", pairs[k][0], pairs[k][1]);
        for (unsigned f = 0; f < sizeof fsws / sizeof fsws[0]; f++)
        {
            float last = -1.0f;
            for (float io = 0.0f; io < 10.0f; io += 0.01f)
            {
                const UmInput in = { .v_in = pairs[k][0], .v_out = pairs[k][1], .i_out = io, .l = l,
                                     .t = 1.0f / fsws[f], .i_zvs = i_zvs, .d4_min = d4_min };
                UmPlan p;
                if (!um_plan(&in, &p) || p.branch == UM_BRANCH_HEAVY) { break; }
                last = io;
            }
            printf(" %11.2f", last);
        }
        printf("\n");
    }
    return 0;
}
