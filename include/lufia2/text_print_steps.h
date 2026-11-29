#ifndef LUFIA2_TEXT_PRINT_STEPS_H
#define LUFIA2_TEXT_PRINT_STEPS_H
#include "lufia2/execution.h"

#define LUFIA2_TEXT_PRINT_STEPS_API 1
#define LUFIA2_TEXT_PRINT_MAX_OPCODES 20u
#define LUFIA2_TEXT_LOOP_STEPS_API 1
#define LUFIA2_TEXT_LOOP_MAX_OPCODES 22u
#define LUFIA2_TEXT_RECOVERY_FADE_API 1

#ifdef __cplusplus
extern "C" {
#endif
/* Entries $80:BCE4, $BCF5, $BD02, $BD3C and $BD08; returns the next guest PC. */
Lufia2ExecutionResult Lufia2TextPrintStep(const Lufia2Memory *memory,
                                          Lufia2CpuState *cpu, uint32_t entry);
/* Entries $80:9CB8, $9CD9, $9D00 and $9D35 of the script loop. */
Lufia2ExecutionResult Lufia2TextEngineLoopStep(const Lufia2Memory *memory,
                                               Lufia2CpuState *cpu, uint32_t entry);
/* One instruction of the fade waits at $80:A2F0 and $80:A30A: LDA $0581 at the
 * wait PC, BNE back at wait PC + 3. A BNE entry resumes between the two. */
Lufia2ExecutionResult Lufia2TextRecoveryFadePollStep(const Lufia2Memory *memory,
                                                     Lufia2CpuState *cpu, uint32_t pc);
#ifdef __cplusplus
}
#endif
#endif
