#ifndef LUFIA2_TEXT_PRINT_STEPS_H
#define LUFIA2_TEXT_PRINT_STEPS_H
#include "lufia2/execution.h"

#define LUFIA2_TEXT_PRINT_STEPS_API 1
#define LUFIA2_TEXT_PRINT_MAX_OPCODES 20u

#ifdef __cplusplus
extern "C" {
#endif
/* Entries $80:BCE4, $BCF5, $BD02, $BD3C and $BD08; returns the next guest PC. */
Lufia2ExecutionResult Lufia2TextPrintStep(const Lufia2Memory *memory,
                                          Lufia2CpuState *cpu, uint32_t entry);
#ifdef __cplusplus
}
#endif
#endif
