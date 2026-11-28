/* Text and cutscene script engine ($80:9CB8). */

#include <stdbool.h>
#include <stddef.h>

#include "actor/actor_internal.h"
#include "core/child_call.h"
#include "core/cpu_internal.h"
#include "core/cpu_ops.h"
#include "core/joypad.h"
#include "core/wram_view.h"
#include "field/event_script_internal.h"
#include "field/field_internal.h"
#include "lufia2/system.h"
#include "lufia2/text.h"
#include "lufia2/text_print_steps.h"
#include "system/dp_scratch.h"
#include "system/gold_internal.h"
#include "system/system_internal.h"
#include "system/wram.h"
#include "text/text_child_service.h"
#include "text/text_internal.h"

/* Text engine state beyond text_internal.h. */
enum {
    TEXT_VARIABLES = 0x079eu,    /* one byte per script variable */
    TEXT_OBJECT_FLAGS = 0x081eu, /* per object id less $10; bit 7: hidden */
    TEXT_UNK_085D = 0x085du,
    TEXT_UNK_089D = 0x089du,
    TEXT_UNK_0563 = 0x0563u,
    TEXT_UNK_0B62 = 0x0b62u,
    TEXT_NAME_BUFFER = 0x0badu,
    TEXT_MUSIC_TRACK = 0x099du, /* last track a script asked for */
    TEXT_SCRIPT_BASE = 0x099eu, /* word: goto targets are offsets from it */
    TEXT_SCRIPT_BASE_BANK = 0x09a0u,
    TEXT_SPEAKER_ACTOR = 0x09abu,
    TEXT_SPEAKER_REQUEST = 0x09acu, /* $FF: none */
    TEXT_PROMPT_ELAPSED = 0x1266u,  /* counts up to TEXT_PROMPT_TIMER */
    TEXT_UNK_125D = 0x125du,        /* word, cleared with the window */
    TEXT_UNK_125E = 0x125eu,
    TEXT_WAIT_SECONDS_COUNT = 0x125fu,
    TEXT_FADE_COLOR_FIRST = 0x1286u,
    TEXT_FADE_COLOR_SECOND = 0x1287u,
    TEXT_FADE_STEP = 0x1288u, /* word: the division result of the fade setup */
    TEXT_BG3_HOFS_SHADOW = 0x059cu, /* BG3 scroll pair at $059C/$059E */
    TEXT_FONT = 0x9af970u,          /* 16 bytes per glyph from glyph $20 */
    TEXT_ATTRIBUTE_TABLE = 0x80c815u,
    TEXT_SUBSCRIPT_TABLE = 0x8eea00u, /* offsets of the sub-scripts */
    TEXT_SUBSCRIPT_BASE = 0xea00u,
    TEXT_SUBSCRIPT_BANK = 0x8eu,
    TEXT_GLYPH_VRAM = 0x0079u, /* VRAM word address of the glyph upload */
    TEXT_GLYPH_VRAM_BASE = 0x1800u,
    TEXT_GLYPH_FIRST = 0x0020u, /* tile data starts at this glyph number */
    TEXT_GLYPH_BLANK = 0x0010u, /* drawn as the first glyph */
    TEXT_LINE_BYTES = 0x0400u,
    TEXT_MUSIC_COPY = 0x7fd0fdu,
    TEXT_WAIT_FRAMES = 0x7fd0fcu,
    TEXT_UNK_7FD4F7 = 0x7fd4f7u,
};

/* X16; helper callers keep frames clear of script state. */
void Lufia2TextNextByte(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                        uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    (void)Lufia2SceneScriptReadOperand(memory, cpu);
    SimulateRtsFrame(memory, cpu);
}

/* $80:C7C2: glyph $09AF into $7E:[$09B1], attribute from $09AD. */
static void TextDrawGlyph(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    Push8(memory, cpu, PackStatus(cpu));                       /* C7C2 */
    PushDataBank(memory, cpu);
    TransferDirectToA(cpu);
    LoadAAbsolute8(memory, cpu, TEXT_GLYPH_ATTRIBUTE, 0);
    TransferAToX(cpu);
    LoadA8(cpu, Read8(memory, LongIndexedAddress(TEXT_ATTRIBUTE_TABLE, cpu->x)));
    StoreADirect8(memory, cpu, DP_SCRATCH_D);
    SetAccumulatorWidth(cpu, 0);
    SetIndexWidth(cpu, 0);
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_GLYPH, 0));
    Compare16(cpu, cpu->accumulator, TEXT_GLYPH_BLANK);
    if (cpu->zero)
        LoadA16(cpu, TEXT_GLYPH_FIRST);
    Subtract16(cpu, TEXT_GLYPH_FIRST); /* C7DC */
    if (cpu->carry) {
        unsigned row;

        AslA16(cpu);
        AslA16(cpu);
        AslA16(cpu);
        AslA16(cpu);
        cpu->carry = 0;
        TransferAToX(cpu);
        LoadY16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_GLYPH_DESTINATION, 0));
        Write16Absolute(memory, cpu, TEXT_GLYPH_UPLOAD, cpu->y);
        SetAccumulatorWidth(cpu, 1);
        LoadA8(cpu, 0x7eu);
        PushAccumulator8(memory, cpu);
        PullDataBank(memory, cpu);
        LoadA8(cpu, 0x10u);
        StoreADirect8(memory, cpu, DP_SCRATCH_E);
        for (row = 0; row < 16u; ++row) {
            LoadA8(cpu, Read8(memory, LongIndexedAddress(TEXT_FONT, cpu->x)));
            StoreAAbsolute8(memory, cpu, 0x0000u, cpu->y);     /* C7FC */
            LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_D));
            StoreAAbsolute8(memory, cpu, 0x0001u, cpu->y);
            IncrementX16(cpu);
            IncrementY16(cpu);
            IncrementY16(cpu);
            DecrementDirect8(memory, cpu, DP_SCRATCH_E);
        }
        SetAccumulatorWidth(cpu, 0);                           /* C80B */
        LoadA16(cpu, cpu->y);
        Write16Long(memory, TEXT_GLYPH_DESTINATION, cpu->accumulator);
    }
    PullDataBank(memory, cpu);                                 /* C812 */
    UnpackStatus(cpu, Pull8(memory, cpu));
}

/* $80:BD3C: DMA channel 0 copies the glyph tiles to VRAM. */
static void TextSetupGlyphDma(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    StoreAImmediate8(memory, cpu, 0x01u, SNES_DMAP(0));
    SetAccumulatorWidth(cpu, 0);
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_GLYPH_UPLOAD, 0));
    Write16Absolute(memory, cpu, SNES_A1TL(0), cpu->accumulator);
    Subtract16(cpu, TEXT_GLYPH_BUFFER);
    LsrA16(cpu);
    cpu->carry = 0;
    Add16Value(cpu, TEXT_GLYPH_VRAM_BASE);
    Write16Absolute(memory, cpu, TEXT_GLYPH_VRAM, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1);
    StoreAImmediate8(memory, cpu, 0x7eu, SNES_A1B(0));
    LoadX16(cpu, 0x0020u);
    Write16Absolute(memory, cpu, SNES_DASL(0), cpu->x);
    StoreAImmediate8(memory, cpu, 0x18u, SNES_BBAD(0));
    LoadA8(cpu, 0x41u);
    StoreADirect8(memory, cpu, 0x75u);
}

/* $80:BD38: draw the glyph and queue its 32-byte VRAM upload. */
static void TextGlyphUpload(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                            uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    SimulateJslFrame(memory, cpu, 0x80u, 0xbd3bu);
    TextDrawGlyph(memory, cpu); /* BD38 */
    SimulateRtlFrame(memory, cpu);
    TextSetupGlyphDma(memory, cpu);
    SimulateRtsFrame(memory, cpu);
}

/* $80:9DB0: PLP, PLB, RTL. */
static Lufia2ExecutionResult TextEngineExit(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    Lufia2ExecutionResult result) {
    UnpackStatus(cpu, Pull8(memory, cpu));                     /* 9DB0 */
    PullDataBank(memory, cpu);
    result.pc = 0x809db2u;
    return result;
}

/* $80:C0EC: previous text byte; Y below $8000 moves the bank back. */
void Lufia2TextPrevByte(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    cpu->y = (uint16_t)(cpu->y - 1u);                          /* C0EC */
    SetNz16(cpu, cpu->y);
    if (!cpu->negative) {
        PushAccumulator8(memory, cpu);                         /* C0EF */
        Push8(memory, cpu, PackStatus(cpu));
        SetAccumulatorWidth(cpu, 1);
        LoadAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
        DecrementA8(cpu);
        StoreAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
        PushAccumulator8(memory, cpu);
        PullDataBank(memory, cpu);
        UnpackStatus(cpu, Pull8(memory, cpu));
        LoadA8(cpu, Pull8(memory, cpu));
        LoadY16(cpu, 0xffffu);
    }
    SimulateRtsFrame(memory, cpu);
}

static void TextClearWindowBuffer(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    Push8(memory, cpu, PackStatus(cpu));
    PushDataBank(memory, cpu);
    OpLoadA(cpu, 0x7eu);
    PushAccumulator8(memory, cpu);
    PullDataBank(memory, cpu);
    SetAccumulatorWidth(cpu, 0u);
    SetIndexWidth(cpu, 0u);
    OpLoadA(cpu, 0x07f8u);
    cpu->carry = 1u;
    do {
        OpTax(cpu);
        for (unsigned byte = 0u; byte < 8u; byte += 2u)
            OpStz(memory, cpu, OpAbsX(cpu, (uint16_t)(TEXT_WINDOW_TILEMAP + byte)));
        OpSbcValue(cpu, 8u);
    } while (!cpu->negative);
    SetAccumulatorWidth(cpu, 1u);
    OpLda(memory, cpu, OpAbs(cpu, TEXT_WINDOW_STATE));
    OpAndValue(cpu, 0xfeu);
    OpSta(memory, cpu, OpAbs(cpu, TEXT_WINDOW_STATE));
    OpStz(memory, cpu, OpAbs(cpu, TEXT_BG3_HOFS_SHADOW));
    OpStz(memory, cpu, OpAbs(cpu, TEXT_BG3_HOFS_SHADOW + 1u));
    OpLoadA(cpu, 0xfcu);
    OpSta(memory, cpu, OpAbs(cpu, TEXT_BG3_VOFS_SHADOW));
    OpLoadA(cpu, 0xffu);
    OpSta(memory, cpu, OpAbs(cpu, TEXT_BG3_VOFS_SHADOW + 1u));
    PullDataBank(memory, cpu);
    UnpackStatus(cpu, Pull8(memory, cpu));
}

Lufia2ExecutionResult Lufia2TextClearWindowBuffer(
    const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    if (cpu->program_bank != 0x84u || !cpu->accumulator_is_8_bit || cpu->decimal)
        return ExecutionHandoff(cpu, 0x848328u);
    TextClearWindowBuffer(memory, cpu);
    return ExecutionReturned(0x848362u);
}

/* $84:8328: clear window buffer and its update flag. */
void Lufia2TextWindowClear(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJslFrame(memory, cpu, 0x80u, return_address);
    TextClearWindowBuffer(memory, cpu);
    SimulateRtlFrame(memory, cpu);
}

static Lufia2ExecutionResult CloseTextWindow(const Lufia2Memory *memory,
                                             Lufia2CpuState *cpu,
                                             Lufia2PushedChildCall child,
                                             void *context) {
    TextChildService service = {memory, cpu, child, context, ExecutionReturned(0u)};
    LoadAAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 0); /* C1FD */
    BitImmediate8(cpu, 0x01u);
    if (!cpu->zero) {
        LoadAAbsolute8(memory, cpu, WRAM_WINDOW_MODE, 0);
        BitImmediate8(cpu, 0x02u);
        if (cpu->zero) {
            StoreZeroAbsolute8(memory, cpu, TEXT_UNK_125D, 0);
            StoreZeroAbsolute8(memory, cpu, TEXT_UNK_125E, 0);
            if (child) {
                if (!TextCallChild(&service, 0x80c211u, 0x848328u, 3u))
                    return service.result;
            } else {
                Lufia2TextWindowClear(memory, cpu, 0xc214u);
            }
            LoadA8(cpu, 0x08u); /* C215 */
            StoreADirect8(memory, cpu, 0x74u);
        }
    }
    return ExecutionReturned(0x80c219u);
}

static void TextCloseWindow(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                            uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    (void)CloseTextWindow(memory, cpu, NULL, NULL);
    SimulateRtsFrame(memory, cpu);
}

Lufia2ExecutionResult Lufia2TextCloseWindowWithServices(const Lufia2Memory *memory,
                                                        Lufia2CpuState *cpu,
                                                        Lufia2PushedChildCall child,
                                                        void *context) {
    if (!child || cpu->program_bank != 0x80u || cpu->direct_page || cpu->decimal ||
        !cpu->accumulator_is_8_bit || cpu->index_is_8_bit || cpu->stack < 0x1f10u ||
        cpu->stack > 0x1ffcu)
        return ExecutionHandoff(cpu, 0x80c1fdu);
    return CloseTextWindow(memory, cpu, child, context);
}

/* $80:9E54: call sub-script $09B0:$09AF from the $8E:EA00 table. */
static void TextSubScript(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    StoreAAbsolute8(memory, cpu, (TEXT_GLYPH + 1u), 0); /* 9E54 */
    ExchangeAccumulatorBytes(cpu);
    StoreAAbsolute8(memory, cpu, TEXT_GLYPH, 0);
    Write16Absolute(memory, cpu, TEXT_CALLER_POINTER, cpu->y);
    LoadAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
    StoreAAbsolute8(memory, cpu, TEXT_CALLER_BANK, 0);
    SetAccumulatorWidth(cpu, 0);
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_GLYPH, 0));
    AslA16(cpu);
    TransferAToX(cpu);
    LoadA16(cpu, Read16Long(memory, LongIndexedAddress(TEXT_SUBSCRIPT_TABLE, cpu->x)));
    cpu->carry = 0;
    Add16Value(cpu, TEXT_SUBSCRIPT_BASE);
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->accumulator);
    LoadY16(cpu, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1);
    LoadA8(cpu, TEXT_SUBSCRIPT_BANK);
    StoreAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
    PushAccumulator8(memory, cpu);
    PullDataBank(memory, cpu);
}

/* $80:9DDB: next text line, $1250 += $400. */
static void TextNewLine(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    SetAccumulatorWidth(cpu, 0);                               /* 9DDB */
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_LINE_START, 0));
    cpu->carry = 0;
    Add16Value(cpu, TEXT_LINE_BYTES);
    Write16Absolute(memory, cpu, TEXT_LINE_START, cpu->accumulator);
    Write16Absolute(memory, cpu, TEXT_GLYPH_DESTINATION, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1);
    LoadA8(cpu, 0x10u);
    TestBitsAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 1);
    TransferDirectToA(cpu);
    Write8(memory, TEXT_TYPING_SOUND_PHASE, A8(cpu));
    StoreZeroAbsolute8(memory, cpu, 0x09b3u, 0);
    SimulateRtsFrame(memory, cpu);
}

/* $80:BE30: flag A to byte $56 and mask $57; X 8-bit. */
static void TextFlagBit(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    Lufia2SystemEventFlagBitBody(memory, cpu);
    SimulateRtsFrame(memory, cpu);
}

void Lufia2TextNextWord(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                        uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    (void)Lufia2SceneScriptReadWordBody(memory, cpu);
    SimulateRtsFrame(memory, cpu);
}

void Lufia2TextSetScriptPointer(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    (void)Lufia2SceneScriptSeekRelativeBody(memory, cpu);
    SimulateRtsFrame(memory, cpu);
}

/* $80:A3C6: goto script base $099E/$09A0 + next word. */
void Lufia2TextGoto(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    Lufia2TextNextWord(memory, cpu, 0xa3c8u);                        /* A3C6 */
    SetAccumulatorWidth(cpu, 0);
    PushAccumulator16(memory, cpu);
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_SCRIPT_BASE_BANK, 0));
    Write16Absolute(memory, cpu, TEXT_SCRIPT_BANK, cpu->accumulator);
    PullAccumulator16(memory, cpu);
    cpu->carry = 0;
    Add16Value(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_SCRIPT_BASE, 0));
    Lufia2TextSetScriptPointer(memory, cpu, 0xa3d9u);
    SetAccumulatorWidth(cpu, 1);                               /* A3DA */
}

/* Opcodes that store their argument byte. */
static const struct {
    uint16_t handler;
    uint32_t address;
} kTextByteStores[11] = {{0xb7e6u, TEXT_WINDOW_TILE_BASE}, /* $47 */
                         {0xb837u, TEXT_PROMPT_TIMER},     /* $49 prompt timer */
                         {0xb840u, TEXT_GLYPH_ATTRIBUTE},  /* $4A glyph attribute */
                         {0xb900u, TEXT_TYPING_SOUND},     /* $52 typing sound */
                         {0xbd6cu, 0x09dfu},               /* $7C */
                         {0xbd75u, 0x09eeu},               /* $7D */
                         {0xbd7eu, 0x09e0u},               /* $7E */
                         {0xbd87u, 0x09e1u},               /* $7F */
                         {0xbd90u, 0x09e2u},               /* $80 */
                         {0xb696u, TEXT_PRINT_DELAY},      /* $CB print delay */
                         {0xb2a7u, 0x7ff8a0u}};            /* $74 */

static void TextGold(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                     uint8_t add, uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    Lufia2ChangeGold(memory, cpu, add != 0u);
    SimulateRtsFrame(memory, cpu);
}

/* $80:AF77: COLDATA fade setup, rate by $4204 division. */
static void TextColorFade(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    StoreAAbsolute8(memory, cpu, SNES_CGADSUB, 0);             /* AF77 */
    StoreAImmediate8(memory, cpu, 0xe0u, SNES_COLDATA);
    Lufia2TextNextByte(memory, cpu, 0xaf81u);
    StoreAAbsolute8(memory, cpu, TEXT_FADE_COLOR_FIRST, 0);
    StoreAAbsolute8(memory, cpu, SNES_COLDATA, 0);
    Lufia2TextNextByte(memory, cpu, 0xaf8au);
    StoreAAbsolute8(memory, cpu, TEXT_FADE_COLOR_SECOND, 0);
    LoadAAbsolute8(memory, cpu, TEXT_FADE_COLOR_FIRST, 0);
    And8(cpu, 0x1fu);
    Compare8(cpu, A8(cpu),
             Read8(memory, AbsoluteIndexedAddress(cpu, TEXT_FADE_COLOR_SECOND, 0)));
    if (!cpu->carry) {
        LoadAAbsolute8(memory, cpu, TEXT_FADE_COLOR_SECOND, 0);
        And8(cpu, 0x1fu);
    }
    AslA8(cpu);                                                /* AF9D */
    AslA8(cpu);
    AslA8(cpu);
    StoreZeroAbsolute8(memory, cpu, SNES_WRDIVL, 0);
    StoreAAbsolute8(memory, cpu, SNES_WRDIVH, 0);
    Lufia2TextNextByte(memory, cpu, 0xafa8u);
    StoreAAbsolute8(memory, cpu, SNES_WRDIVB, 0);
    StoreAImmediate8(memory, cpu, 0x00u, SNES_CGWSEL);
    LoadA8(cpu, 0x80u);
    TestBitsAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 1);
    StoreZeroAbsolute8(memory, cpu, TEXT_FADE_STEP, 0);
    LoadAAbsolute8(memory, cpu, SNES_RDDIVH, 0);
    StoreAAbsolute8(memory, cpu, (TEXT_FADE_STEP + 1u), 0);
    SimulateRtsFrame(memory, cpu);
}

/* What the engine does after an opcode. */
enum {
    TEXT_OPCODE_NEXT,
    TEXT_OPCODE_RELOAD,
    TEXT_OPCODE_EXIT,
    TEXT_OPCODE_PRINT,
    TEXT_OPCODE_HANDOFF,
    TEXT_OPCODE_CHILD_UNWOUND
};

enum {
    TEXT_MOTION_SCRIPT_ID = 0u,
    TEXT_MOTION_ACTOR_ID = 1u,
    TEXT_MOTION_SCRIPT_OFFSET = 2u,
    TEXT_MOTION_FLAGS = 0x22u,
    TEXT_MOTION_HEADER_FLAGS = 0x7ef003u,
    TEXT_MOTION_HEADER_SCRIPT = 0x7ef004u,
    TEXT_CAMERA_OFFSET_X = 0x58u,
    TEXT_CAMERA_OFFSET_Y = 0x5au,
    TEXT_CAMERA_DISTANCE = 0x63u,
    TEXT_CAMERA_DIRECTIONS = 0xb5bcu,
    TEXT_PARTY_UPDATE_ARGUMENT = 0x97u,
    TEXT_CAMERA_CELL_MODE = 0x60u,
    TEXT_CAMERA_ACTOR_MODE = 0x70u,
};

typedef struct TextCommandServices {
    Lufia2PushedChildCall child;
    void *context;
    Lufia2ExecutionResult result;
} TextCommandServices;

static bool TextCommandContext(const Lufia2CpuState *cpu,
                               const TextCommandServices *services) {
    return services->child && cpu->program_bank == 0x80u &&
           cpu->accumulator_is_8_bit == 1u && !cpu->index_is_8_bit &&
           !cpu->direct_page && !cpu->decimal && cpu->stack >= 0x1f23u &&
           cpu->stack <= 0x1ffcu;
}

static unsigned TextCallCommandChild(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                     TextCommandServices *services, uint32_t site,
                                     uint32_t target, uint32_t *handoff) {
    const uint8_t script_bank = cpu->data_bank;
    const uint16_t caller_stack = cpu->stack;
    if (!CallChildWithFrame(memory, cpu, services->child, services->context, site,
                            target, 3u, 0x80u)) {
        services->result =
            (Lufia2ExecutionResult){LUFIA2_EXECUTION_CHILD_UNWOUND, site, 0u};
        return TEXT_OPCODE_CHILD_UNWOUND;
    }
    if (cpu->program_bank != 0x80u || cpu->data_bank != script_bank ||
        cpu->accumulator_is_8_bit != 1u || cpu->index_is_8_bit || cpu->direct_page ||
        cpu->decimal || cpu->stack != caller_stack) {
        *handoff = ((uint32_t)cpu->program_bank << 16) | (uint16_t)(site + 4u);
        return TEXT_OPCODE_HANDOFF;
    }
    return TEXT_OPCODE_NEXT;
}

static bool TextFindMotionScript(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                 uint32_t *handoff) {
    SimulateJsrFrame(memory, cpu, 0xa864u);
    LoadX16(cpu, 0x12u);
    ExchangeAccumulatorBytes(cpu);
    LoadA8(cpu, 6u);
    ExchangeAccumulatorBytes(cpu);
    SimulateJslFrame(memory, cpu, 0x80u, 0xbfe3u);
    const Lufia2ExecutionResult result = Lufia2FieldFindHeaderRecord(memory, cpu);
    if (result.flow != LUFIA2_EXECUTION_RETURNED) {
        *handoff = result.pc;
        return false;
    }
    SimulateRtlFrame(memory, cpu);
    SimulateRtsFrame(memory, cpu);
    return true;
}

static unsigned TextStartActorMotion(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                     uint32_t *handoff) {
    SimulateJslFrame(memory, cpu, 0x80u, 0xa837u);
    (void)Lufia2FieldMarkObjectSlots(memory, cpu);
    SimulateRtlFrame(memory, cpu);
    Lufia2TextNextByte(memory, cpu, 0xa83au);
    StoreADirect8(memory, cpu, TEXT_MOTION_SCRIPT_ID);
    Lufia2TextNextByte(memory, cpu, 0xa83fu);
    StoreADirect8(memory, cpu, TEXT_MOTION_ACTOR_ID);
    SimulateJslFrame(memory, cpu, 0x80u, 0xa845u);
    Lufia2TextFindWindowActor(memory, cpu);
    SimulateRtlFrame(memory, cpu);
    if (cpu->carry)
        return TEXT_OPCODE_NEXT;
    LoadXDirect(memory, cpu, DP_ACTOR_SLOT);
    LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
    BitImmediate8(cpu, 0x80u);
    if (!cpu->zero) {
        for (unsigned byte = 0u; byte < 3u; ++byte)
            Lufia2TextPrevByte(memory, cpu, (uint16_t)(0xa856u + byte * 3u));
        return TEXT_OPCODE_EXIT;
    }
    LoadA8(cpu, DirectByte(memory, cpu, TEXT_MOTION_SCRIPT_ID));
    if (!TextFindMotionScript(memory, cpu, handoff))
        return TEXT_OPCODE_HANDOFF;
    if (cpu->carry)
        return TEXT_OPCODE_NEXT;
    SetAccumulatorWidth(cpu, 0u);
    LoadA16(cpu,
            Read16Long(memory, LongIndexedAddress(TEXT_MOTION_HEADER_SCRIPT, cpu->x)));
    cpu->carry = 0u;
    Add16Immediate(cpu, 0xf000u);
    Write16Direct(memory, cpu, TEXT_MOTION_SCRIPT_OFFSET, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1u);
    LoadA8(cpu, Read8(memory, LongIndexedAddress(TEXT_MOTION_HEADER_FLAGS, cpu->x)));
    StoreADirect8(memory, cpu, TEXT_MOTION_FLAGS);
    LoadA8(cpu, DirectByte(memory, cpu, TEXT_MOTION_ACTOR_ID));
    SimulateJslFrame(memory, cpu, 0x80u, 0xa883u);
    Lufia2TextFindWindowActor(memory, cpu);
    SimulateRtlFrame(memory, cpu);
    if (cpu->carry)
        return TEXT_OPCODE_NEXT;
    SetAccumulatorWidth(cpu, 0u);
    LoadXDirect(memory, cpu, DP_SLOT_RECORD_OFFSET);
    LoadA16(cpu, Read16Direct(memory, cpu, TEXT_MOTION_SCRIPT_OFFSET));
    Write16Long(memory, LongIndexedAddress(WRAM_ACTOR_PRIMARY_SCRIPT, cpu->x),
                cpu->accumulator);
    SetAccumulatorWidth(cpu, 1u);
    LoadA8(cpu, 0x7eu);
    Write8(memory, LongIndexedAddress(WRAM_ACTOR_PRIMARY_SCRIPT + 2u, cpu->x), A8(cpu));
    SimulateJslFrame(memory, cpu, 0x80u, 0xa89bu);
    cpu->program_bank = 0x83u;
    Lufia2ActorClearMapOccupancy(memory, cpu);
    cpu->program_bank = 0x80u;
    SimulateRtlFrame(memory, cpu);
    LoadXDirect(memory, cpu, DP_ACTOR_SLOT);
    LoadA8(cpu, 8u);
    Write8(memory, LongIndexedAddress(WRAM_UNK_7FE4DE, cpu->x), A8(cpu));
    LoadAAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0u);
    BitImmediate8(cpu, 8u);
    if (cpu->zero) {
        LoadA8(cpu, DirectByte(memory, cpu, TEXT_MOTION_FLAGS));
        BitImmediate8(cpu, 0x40u);
        if (cpu->zero) {
            TransferXToA(cpu);
            AslA8(cpu);
            StoreAAbsolute8(memory, cpu, WRAM_FIELD_CAMERA_ACTOR, 0u);
            LoadA8(cpu, 2u);
            StoreAAbsolute8(memory, cpu, WRAM_UNK_7E05A8, 0u);
        }
    }
    LoadA8(cpu, DirectByte(memory, cpu, TEXT_MOTION_FLAGS));
    BitImmediate8(cpu, 0x20u);
    bool update_motion = !cpu->zero;
    if (update_motion) {
        LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
        And8(cpu, 0xfeu);
        Or8(cpu, 0x30u);
    } else {
        LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
        BitImmediate8(cpu, 8u);
        update_motion = cpu->zero;
        if (update_motion) {
            And8(cpu, 0xfeu);
            Or8(cpu, 8u);
        }
    }
    if (update_motion) {
        StoreAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
        And8(cpu, 0x80u);
        if (cpu->zero) {
            TransferDirectToA(cpu);
            Write8(memory, LongIndexedAddress(WRAM_ACTOR_PRIMARY_TIMER, cpu->x),
                   A8(cpu));
        }
    }
    LoadA8(cpu, DirectByte(memory, cpu, TEXT_MOTION_FLAGS));
    And8(cpu, 0x10u);
    if (!cpu->zero)
        return TEXT_OPCODE_NEXT;
    LoadA8(cpu, DirectByte(memory, cpu, DP_ACTOR_SLOT));
    StoreAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0u);
    Lufia2TextPrevByte(memory, cpu, 0xa8eeu);
    Lufia2TextPrevByte(memory, cpu, 0xa8f1u);
    return TEXT_OPCODE_EXIT;
}

Lufia2ExecutionResult Lufia2TextOpenWindowWithServices(const Lufia2Memory *memory,
                                                       Lufia2CpuState *cpu,
                                                       Lufia2PushedChildCall child,
                                                       void *context) {
    if (!child || cpu->program_bank != 0x80u || cpu->direct_page || cpu->decimal ||
        !cpu->accumulator_is_8_bit || cpu->index_is_8_bit || cpu->stack < 0x1f10u ||
        cpu->stack > 0x1ffcu)
        return ExecutionHandoff(cpu, 0x809d3eu);
    TextChildService service = {memory, cpu, child, context, ExecutionReturned(0u)};
    OpLoadA(cpu, 0x81u);
    OpSta(memory, cpu, OpAbs(cpu, WRAM_TEXT_STATE));
    if (!TextCallChild(&service, 0x809d43u, 0x80c652u, 2u) ||
        !TextCallChild(&service, 0x809d46u, 0x80c23du, 2u))
        return service.result;
    return ExecutionHandoff(cpu, 0x809d00u);
}

/* $80:9D3E: measure upcoming text and prepare its window (opcode $08). */
static unsigned TextOpenWindow(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                               uint32_t *handoff, TextCommandServices *services) {
    if (services->child) {
        const uint32_t resume_pc = cpu->resume_pc;
        services->result = Lufia2TextOpenWindowWithServices(
            memory, cpu, services->child, services->context);
        if (services->result.flow == LUFIA2_EXECUTION_CHILD_UNWOUND)
            return TEXT_OPCODE_CHILD_UNWOUND;
        *handoff = services->result.pc;
        if (services->result.flow == LUFIA2_EXECUTION_BOUNDARY &&
            services->result.pc == 0x809d00u) {
            cpu->resume_pc = resume_pc;
            return TEXT_OPCODE_NEXT;
        }
        return TEXT_OPCODE_HANDOFF;
    }
    Lufia2ExecutionResult child;
    LoadA8(cpu, 0x81u);
    StoreAAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    SimulateJsrFrame(memory, cpu, 0x9d45u);
    Lufia2TextMeasure(memory, cpu);
    SimulateRtsFrame(memory, cpu);
    SimulateJsrFrame(memory, cpu, 0x9d48u);
    child = Lufia2TextPrepareWindow(memory, cpu);
    if (child.flow != LUFIA2_EXECUTION_RETURNED) {
        *handoff = child.pc;
        return TEXT_OPCODE_HANDOFF;
    }
    SimulateRtsFrame(memory, cpu);
    return TEXT_OPCODE_NEXT; /* 9D49 -> 9D00 */
}

/* Handlers in the $80:CA14 opcode table. */
enum TextOpcodeHandler {
    TEXT_OP_SET_SPEAKER = 0xa06e,
    TEXT_OP_REFRESH_SPEAKER = 0xb8f9,
    TEXT_OP_SPEAKER_0 = 0xbc19,
    TEXT_OP_SPEAKER_1 = 0xbc1d,
    TEXT_OP_SPEAKER_2 = 0xbc21,
    TEXT_OP_SPEAKER_3 = 0xbc25,
    TEXT_OP_SPEAKER_5 = 0xbc29,
    TEXT_OP_SPEAKER_4 = 0xbc2d,
    TEXT_OP_SPEAKER_6 = 0xbc31,
    TEXT_OP_OPEN_WINDOW = 0x9d3e,                             /* $08 */
    TEXT_OP_END = 0x9d4c,                                      /* $00, $42 */
    TEXT_OP_NEW_LINE = 0x9dd5,                                 /* $03 */
    TEXT_OP_SUB_SCRIPT_05 = 0x9e45,                            /* $05 */
    TEXT_OP_SUB_SCRIPT_06 = 0x9e4e,                            /* $06 */
    TEXT_OP_PRINT_NAME = 0x9ed6,                               /* $09 */
    TEXT_OP_QUESTION_NEW_LINE = 0x9ef0,                        /* $0C */
    TEXT_OP_EXCLAMATION_NEW_LINE = 0x9ef4,                     /* $0D */
    TEXT_OP_COMMA_NEW_LINE = 0x9ef8,                           /* $0E */
    TEXT_OP_PERIOD_NEW_LINE = 0x9efc,                          /* $0F */
    TEXT_OP_GOTO_IF_FLAG = 0xa288,                             /* $15 */
    TEXT_OP_CONDITION = 0xa074,                               /* $14 */
    TEXT_OP_SET_FLAG = 0xa392,                                 /* $1A */
    TEXT_OP_CLEAR_FLAG = 0xa3ac,                               /* $1B */
    TEXT_OP_GOTO = 0xa3c6,                                     /* $1C */
    TEXT_OP_SET_VARIABLE = 0xa3df,                             /* $1D */
    TEXT_OP_ADD_VARIABLE = 0xa3ed,                             /* $1E */
    TEXT_OP_ADD_GOLD = 0xa480,                                 /* $22 */
    TEXT_OP_SUBTRACT_GOLD = 0xa4cb,                            /* $26 */
    TEXT_OP_SKIP_2 = 0xa4d4,                                   /* $27 */
    TEXT_OP_SKIP_3 = 0xa5bc,                                   /* $2A */
    TEXT_OP_WAIT_FOR_ACTOR = 0xa80f,                           /* $33 */
    TEXT_OP_CLEAR_D100 = 0xac18,                               /* $AA */
    TEXT_OP_B5 = 0xadd1,                                       /* $B5 */
    TEXT_OP_COLOR_FADE_95 = 0xaf53,                            /* $95 */
    TEXT_OP_COLOR_FADE_94 = 0xaf5b,                            /* $94 */
    TEXT_OP_COLOR_FADE_96 = 0xaf63,                            /* $96 */
    TEXT_OP_STORE_D4F3 = 0xb117,                               /* $C1 */
    TEXT_OP_WAIT_FRAMES = 0xb2eb,                              /* $37 */
    TEXT_OP_WAIT_FOR_PARTY = 0xb397,                           /* $3C */
    TEXT_OP_FORCED_BLANK = 0xb484,                             /* $3E */
    TEXT_OP_FULL_BRIGHTNESS = 0xb48c,                          /* $3F */
    TEXT_OP_RAISE_0B62 = 0xb69f,                               /* $CC */
    TEXT_OP_WAIT_D0FC = 0xb89d,                                /* $71 */
    TEXT_OP_SKIP_1_4F = 0xb8ed,                                /* $4F */
    TEXT_OP_TYPING_SOUND_OFF = 0xb8f3,                         /* $50 */
    TEXT_OP_STOP_COLOR_FADES = 0xb955,                         /* $C5 */
    TEXT_OP_STOP_SHAKE = 0xb962,                               /* $8A */
    TEXT_OP_WAIT_FOR_EFFECTS = 0xb98f,                         /* $57 */
    TEXT_OP_WAIT_FOR_FADE = 0xb99d,                            /* $76 */
    TEXT_OP_START_SHAKE = 0xba1c,                              /* $5A */
    TEXT_OP_SKIP_1_5F = 0xbc05,                                /* $5F */
    TEXT_OP_WRITE_PPU = 0xbc0b,                                /* $60 */
    TEXT_OP_SKIP_BRANCH = 0xbc3d,                              /* $68 */
    TEXT_OP_HIDE_ACTOR = 0xa679,                               /* $2E */
    TEXT_OP_MUSIC = 0xb849,                                    /* $4B */
    TEXT_OP_WAIT_FOR_BUTTON = 0x9db3,                          /* $01 */
    TEXT_OP_CHOICE = 0x9f37,                                   /* $0B */
    TEXT_OP_WINDOW_MODE = 0xbcbc,                              /* $69 */
    TEXT_OP_WAIT_SECONDS = 0xb30c,                             /* $38 */
    TEXT_OP_SCROLL_VIEW = 0xb4c4                               /* $41 */
};

/* $33: wait until actor $1269 stops moving. */
static unsigned TextOpWaitForActor(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                   uint32_t *handoff, TextCommandServices *services) {
    LoadAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0);
    if (cpu->negative) {
        if (TextCommandContext(cpu, services))
            return TextStartActorMotion(memory, cpu, handoff);
        *handoff = 0x80a834u;
        return TEXT_OPCODE_HANDOFF;
    }
    TransferDirectToA(cpu);
    LoadAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0);
    TransferAToX(cpu);
    LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
    And8(cpu, 0x88u);
    if (!cpu->zero) {
        Lufia2TextPrevByte(memory, cpu, 0xa822u);
        return TEXT_OPCODE_EXIT;
    }
    LoadA8(cpu, 0xffu);                                    /* A826 */
    StoreAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0);
    Lufia2TextNextByte(memory, cpu, 0xa82du);
    Lufia2TextNextByte(memory, cpu, 0xa830u);
    return TEXT_OPCODE_NEXT;
}

/* $37: wait until frame counter $42 reaches n. */
static unsigned TextOpWaitFrames(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    LoadA8(cpu, 0x20u);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 1);
    if (cpu->zero)
        Write8(memory, DirectAddress(cpu, DP_FRAME_COUNTER), 0x00u);
    LoadA8(cpu, DirectByte(memory, cpu, DP_FRAME_COUNTER));    /* B2F4 */
    Compare8(cpu, A8(cpu),
        Read8(memory, AbsoluteIndexedAddress(cpu, 0x0000u, cpu->y)));
    if (!cpu->carry) {
        Lufia2TextPrevByte(memory, cpu, 0xb2fdu);
        return TEXT_OPCODE_EXIT;
    }
    Lufia2TextNextByte(memory, cpu, 0xb303u);                    /* B301 */
    LoadA8(cpu, 0x20u);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    return TEXT_OPCODE_NEXT;
}

/* $3C: wait until no party actor is moving. */
static unsigned TextOpWaitForParty(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                   uint32_t *handoff, TextCommandServices *services) {
    unsigned i;

    LoadAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0);
    if (cpu->negative) {
        if (TextCommandContext(cpu, services)) {
            LoadAAbsolute8(memory, cpu, WRAM_ACTOR_TILE_X, 0u);
            StoreADirect8(memory, cpu, DP_PROBE_X);
            LoadAAbsolute8(memory, cpu, WRAM_ACTOR_TILE_Y, 0u);
            StoreADirect8(memory, cpu, DP_PROBE_Y);
            PushY(memory, cpu);
            LoadA8(cpu, 0x0fu);
            StoreADirect8(memory, cpu, TEXT_PARTY_UPDATE_ARGUMENT);
            LoadY16(cpu, 1u);
            const unsigned flow = TextCallCommandChild(memory, cpu, services, 0x80b3f1u,
                                                       0x80b404u, handoff);
            if (flow != TEXT_OPCODE_NEXT)
                return flow;
            OpPullY(memory, cpu);
            LoadAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0u);
            if (!cpu->zero)
                return TEXT_OPCODE_NEXT;
            Lufia2TextPrevByte(memory, cpu, 0xb400u);
            return TEXT_OPCODE_EXIT;
        }
        *handoff = 0x80b3dfu;
        return TEXT_OPCODE_HANDOFF;
    }
    LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, 0);
    for (i = 1; i < 5u; ++i)
        Or8(cpu, Read8(memory,
            AbsoluteIndexedAddress(cpu, (uint16_t)(WRAM_ACTOR_STATE + i), 0)));
    BitImmediate8(cpu, 0x08u);
    if (!cpu->zero) {
        Lufia2TextPrevByte(memory, cpu, 0xb400u);                /* B3FE */
        return TEXT_OPCODE_EXIT;
    }
    LoadAAbsolute8(memory, cpu, WRAM_WINDOW_MODE, 0);               /* B3B2 */
    BitImmediate8(cpu, 0x01u);
    if (!cpu->zero) {
        LoadX16(cpu, 0x0004u);
        do {
            LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
            Or8(cpu, 0x04u);
            StoreAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
            cpu->x = (uint16_t)(cpu->x - 1u);
            SetNz16(cpu, cpu->x);
        } while (!cpu->zero);
    } else {
        LoadX16(cpu, 0x0004u);                             /* B3C9 */
        LoadA8(cpu, 0xffu);
        StoreAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0);
        do {
            StoreAAbsolute8(memory, cpu, WRAM_FOLLOW_SLOTS, cpu->x);
            cpu->x = (uint16_t)(cpu->x - 1u);
            SetNz16(cpu, cpu->x);
        } while (!cpu->negative);
    }
    LoadA8(cpu, 0xffu);                                    /* B3D7 */
    StoreAAbsolute8(memory, cpu, TEXT_WAIT_ACTOR, 0);
    return TEXT_OPCODE_NEXT;
}

static unsigned TextFinishScript(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                 uint32_t *handoff, TextCommandServices *services);

/* $00/$42: end, or return from a sub-script. */
static unsigned TextOpEnd(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                          uint32_t *handoff, TextCommandServices *services) {
    LoadAAbsolute8(memory, cpu, TEXT_CALLER_BANK, 0);
    if (cpu->zero) {
        if (TextCommandContext(cpu, services))
            return TextFinishScript(memory, cpu, handoff, services);
        *handoff = 0x809d69u;
        return TEXT_OPCODE_HANDOFF;
    }
    StoreAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);         /* back to caller */
    LoadA8(cpu, 0x10u);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    SetAccumulatorWidth(cpu, 0);
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_CALLER_POINTER, 0));
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1);
    StoreZeroAbsolute8(memory, cpu, TEXT_CALLER_BANK, 0);
    return TEXT_OPCODE_RELOAD;
}

static uint8_t TextListSearchChild(void *context, Lufia2CpuState *cpu,
    uint32_t target, uint32_t site, uint8_t frame) {
    const Lufia2Memory *memory = context;
    (void)site;
    if (target != 0x80bfaau || frame != 3u) {
        cpu->resume_pc = target;
        return 0u;
    }
    if (!Lufia2FieldFindHeaderRecordBody(memory, cpu)) {
        cpu->resume_pc = 0x80bfbcu;
        return 0u;
    }
    SimulateRtlFrame(memory, cpu);
    return 1u;
}

/* $80:C01D: position of map entity A; carry when none. */
static uint8_t TextEntityPosition(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJslFrame(memory, cpu, 0x80u, return_address);
    if (Lufia2SceneReadActorAttributesBody(memory, cpu, TextListSearchChild, (void *)memory))
        return 0;
    SimulateRtlFrame(memory, cpu);
    return 1;
}

/* $80:BC98: place actor $A7 at a map entity. */
uint8_t Lufia2TextPlaceActor(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    SimulateJslFrame(memory, cpu, 0x80u, 0xbc9bu);             /* BC98 */
    Lufia2ActorRecordOffsets(memory, cpu);                     /* $84:82D5 */
    SimulateRtlFrame(memory, cpu);
    LoadXDirect(memory, cpu, DP_ACTOR_SLOT);
    Lufia2TextNextByte(memory, cpu, 0xbca0u);
    Write8(memory, LongIndexedAddress(WRAM_ACTOR_ID, cpu->x), A8(cpu));
    Lufia2TextNextByte(memory, cpu, 0xbca7u);
    Write8(memory, LongIndexedAddress(WRAM_UNK_7E05D2, cpu->x), A8(cpu));
    LoadA8(cpu, Read8(memory, LongIndexedAddress(WRAM_ACTOR_ID, cpu->x)));
    cpu->carry = 1;
    Sbc8(cpu, 0x4fu);
    if (!TextEntityPosition(memory, cpu, 0xbcb6u))
        return 0;
    SimulateJslFrame(memory, cpu, 0x80u, 0xbcbau);
    Lufia2SceneApplyActorCellBody(memory, cpu);
    SimulateRtlFrame(memory, cpu);
    SimulateRtsFrame(memory, cpu);
    return 1;
}

/* $68: place actor $A7 unless $05B3 bit 4. */
static unsigned TextOpSkipBranch(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint32_t *handoff) {
    LoadAAbsolute8(memory, cpu, WRAM_FIELD_RELOAD_FLAGS, 0);
    BitImmediate8(cpu, 0x10u);
    if (cpu->zero) {
        if (!Lufia2TextPlaceActor(memory, cpu, 0xbc46u)) {      /* BC44 */
            *handoff = 0x80bfbcu;
            return TEXT_OPCODE_HANDOFF;
        }
        IncrementDirect8(memory, cpu, DP_ACTOR_SLOT);          /* BC47 */
        return TEXT_OPCODE_NEXT;
    }
    Lufia2TextNextByte(memory, cpu, 0xbc4eu);
    Lufia2TextNextByte(memory, cpu, 0xbc51u);
    return TEXT_OPCODE_NEXT;
}

/* $2E: hide listed actor id n. */
static unsigned TextOpHideActor(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    Lufia2TextNextByte(memory, cpu, 0xa67bu);                        /* A679 */
    StoreADirect8(memory, cpu, DP_SCRATCH_A);
    Lufia2EventFindActorId(memory, cpu, 0xa681u);
    if (cpu->carry)
        return TEXT_OPCODE_NEXT;
    LoadXDirect(memory, cpu, DP_ACTOR_SLOT);                   /* A684 */
    LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
    Or8(cpu, 0x04u);
    StoreAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
    SimulateJslFrame(memory, cpu, 0x80u, 0xa691u);
    cpu->program_bank = 0x83u;
    Lufia2ActorClearMapOccupancy(memory, cpu);                 /* $83:FA12 */
    cpu->program_bank = 0x80u;
    SimulateRtlFrame(memory, cpu);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A)); /* A692 */
    Compare8(cpu, A8(cpu), 0x10u);
    if (!cpu->carry)
        return TEXT_OPCODE_NEXT;
    Compare8(cpu, A8(cpu), 0x50u);
    if (cpu->carry)
        return TEXT_OPCODE_NEXT;
    TransferDirectToA(cpu);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A));
    cpu->carry = 1;
    Sbc8(cpu, 0x10u);
    TransferAToX(cpu);
    LoadAAbsolute8(memory, cpu, TEXT_OBJECT_FLAGS, cpu->x);
    Or8(cpu, 0x80u);
    StoreAAbsolute8(memory, cpu, TEXT_OBJECT_FLAGS, cpu->x);
    return TEXT_OPCODE_NEXT;
}

/* $4B: change music. */
static unsigned TextOpMusic(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                            uint32_t *handoff, TextCommandServices *services) {
    Lufia2TextNextByte(memory, cpu, 0xb84bu);                        /* B849 */
    Compare8(cpu, A8(cpu),
             Read8(memory, AbsoluteIndexedAddress(cpu, TEXT_MUSIC_TRACK, 0)));
    if (cpu->zero)
        return TEXT_OPCODE_NEXT;
    StoreAAbsolute8(memory, cpu, TEXT_MUSIC_TRACK, 0);
    Write8(memory, TEXT_MUSIC_COPY, A8(cpu));
    LoadAAbsolute8(memory, cpu, 0x099cu, 0);
    BitImmediate8(cpu, 0x40u);
    if (!cpu->zero)
        return TEXT_OPCODE_NEXT;
    LoadAAbsolute8(memory, cpu, TEXT_MUSIC_TRACK, 0);          /* B85F */
    if (TextCommandContext(cpu, services)) {
        static const struct {
            uint32_t site, target;
        } calls[] = {
            {0x80b862u, 0x8093feu}, {0x80b866u, 0x848328u}, {0x80b86au, 0x848311u}};
        for (unsigned i = 0u; i < sizeof calls / sizeof calls[0]; ++i) {
            const unsigned flow = TextCallCommandChild(
                memory, cpu, services, calls[i].site, calls[i].target, handoff);
            if (flow != TEXT_OPCODE_NEXT)
                return flow;
        }
        return TEXT_OPCODE_NEXT;
    }
    *handoff = 0x80b862u;                                      /* JSL $80:93FE */
    return TEXT_OPCODE_HANDOFF;
}

/* $80:C817/$80:C81E: was a mask button newly pressed? Consumed. */
static bool TextButtonPressed(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                              uint16_t return_address, uint8_t mask,
                              uint8_t joypad_byte) {
    bool pressed;

    LoadA8(cpu, mask);
    SimulateJsrFrame(memory, cpu, return_address);
    pressed = TakeButtonPress8(memory, cpu, joypad_byte);
    SimulateRtsFrame(memory, cpu);
    return pressed;
}

/* Choice cursor: 2x2 tiles at the selected row. */
enum {
    CHOICE_ROW_BYTES = 0x80, /* one tilemap row */
    CURSOR_TOP_LEFT = 0x20dc,
    CURSOR_TOP_RIGHT = 0x20dd,
    CURSOR_BOTTOM_LEFT = 0x20de,
    CURSOR_BOTTOM_RIGHT = 0x20df,
    CURSOR_BLANK_LEFT = 0x20da,
    CURSOR_BLANK_RIGHT = 0x20d7,
    CURSOR_DRAWN_FLAG = 0x08, /* stored at $74 after drawing */
};
#define TEXT_CURSOR_TOP 0x7e3040u         /* tilemap rows of the cursor */
#define TEXT_CURSOR_BOTTOM 0x7e3080u

/* $80:9FE7 draw / $80:A019 erase the choice cursor. */
static void TextChoiceCursor(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t return_address,
    uint8_t draw) {
    const Lufia2Wram wram = WramViewOfCaller(memory, cpu);
    uint8_t choice;
    uint16_t row;

    SimulateJsrFrame(memory, cpu, return_address);
    choice = WramRead(wram, TEXT_CHOICE_INDEX);
    SetAccumulatorWidth(cpu, 0);
    cpu->accumulator = (uint16_t)(choice * CHOICE_ROW_BYTES);
    cpu->carry = 0;
    Add16Value(cpu, WramRead16(wram, TEXT_WINDOW_ROW_ORIGIN));
    TransferAToX(cpu);
    row = cpu->x;
    if (draw) {
        WramWrite16At(wram, TEXT_CURSOR_TOP, row, CURSOR_TOP_LEFT);
        WramWrite16At(wram, TEXT_CURSOR_BOTTOM, row, CURSOR_BOTTOM_LEFT);
        WramWrite16At(wram, TEXT_CURSOR_TOP + 2u, row, CURSOR_TOP_RIGHT);
        WramWrite16At(wram, TEXT_CURSOR_BOTTOM + 2u, row, CURSOR_BOTTOM_RIGHT);
        LoadA16(cpu, CURSOR_BOTTOM_RIGHT);
        SetAccumulatorWidth(cpu, 1);
        LoadA8(cpu, CURSOR_DRAWN_FLAG);
        WramWrite(wram, 0x74u, CURSOR_DRAWN_FLAG);
    } else {
        WramWrite16At(wram, TEXT_CURSOR_TOP, row, CURSOR_BLANK_LEFT);
        WramWrite16At(wram, TEXT_CURSOR_BOTTOM, row, CURSOR_BLANK_LEFT);
        WramWrite16At(wram, TEXT_CURSOR_TOP + 2u, row, CURSOR_BLANK_RIGHT);
        WramWrite16At(wram, TEXT_CURSOR_BOTTOM + 2u, row, CURSOR_BLANK_RIGHT);
        LoadA16(cpu, CURSOR_BLANK_RIGHT);
        SetAccumulatorWidth(cpu, 1);
    }
    SimulateRtsFrame(memory, cpu);
}

/* $38: wait n seconds. */
static unsigned TextOpWaitSeconds(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    LoadA8(cpu, 0x20u);                                        /* B30C */
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 1);
    if (cpu->zero) {
        Write8(memory, DirectAddress(cpu, DP_FRAME_COUNTER), 0x00u);
        StoreZeroAbsolute8(memory, cpu, TEXT_WAIT_SECONDS_COUNT, 0);
    }
    for (;;) {
        LoadAAbsolute8(memory, cpu, TEXT_WAIT_SECONDS_COUNT, 0); /* B318 */
        Compare8(cpu, A8(cpu), AbsoluteByte(memory, cpu, 0x0000u, cpu->y));
        if (cpu->carry)
            break;
        LoadA8(cpu, DirectByte(memory, cpu, DP_FRAME_COUNTER));
        Compare8(cpu, A8(cpu), 0x3cu);
        if (!cpu->carry) {
            Lufia2TextPrevByte(memory, cpu, 0xb328u);
            return TEXT_OPCODE_EXIT;
        }
        Write8(memory, DirectAddress(cpu, DP_FRAME_COUNTER), 0x00u);      /* B32C */
        StepMemory8(memory, cpu,
                    AbsoluteIndexedAddress(cpu, TEXT_WAIT_SECONDS_COUNT, 0), 1);
    }
    Lufia2TextNextByte(memory, cpu, 0xb335u);                        /* B333 */
    LoadA8(cpu, 0x20u);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    return TEXT_OPCODE_NEXT;
}

static void TextSetCameraCell(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                              uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A));
    And8(cpu, 0x0fu);
    StoreAAbsolute8(memory, cpu, WRAM_UNK_7E05A8, 0u);
    TransferDirectToA(cpu);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_C));
    OpIncA(cpu);
    SetAccumulatorWidth(cpu, 0u);
    for (unsigned shift = 0u; shift < 4u; ++shift)
        AslA16(cpu);
    Write16Long(memory, FIELD_SCRIPTED_CAMERA_X, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1u);
    TransferDirectToA(cpu);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_D));
    SetAccumulatorWidth(cpu, 0u);
    for (unsigned shift = 0u; shift < 4u; ++shift)
        AslA16(cpu);
    Write16Long(memory, FIELD_SCRIPTED_CAMERA_Y, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1u);
    LoadA8(cpu, 8u);
    TestBitsAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 1u);
    SimulateRtsFrame(memory, cpu);
}

static void TextFollowCameraActor(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                  uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    StoreZeroAbsolute8(memory, cpu, WRAM_FIELD_CAMERA_ACTOR, 0u);
    StoreZeroAbsolute8(memory, cpu, WRAM_FIELD_CAMERA_ACTOR + 1u, 0u);
    LoadAAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0u);
    And8(cpu, 0xf7u);
    StoreAAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0u);
    BitImmediate8(cpu, 0x40u);
    if (!cpu->zero) {
        cpu->carry = 0u;
        SimulateRtsFrame(memory, cpu);
        return;
    }
    SetAccumulatorWidth(cpu, 0u);
    LoadA16(cpu, Read16Long(memory, WRAM_ACTOR_FINE_X));
    cpu->carry = 1u;
    OpSbcValue(cpu, FIELD_SCREEN_HALF_WIDTH);
    Write16Direct(memory, cpu, DP_SCRATCH_A, cpu->accumulator);
    LoadA16(cpu, Read16Long(memory, WRAM_ACTOR_FINE_Y));
    cpu->carry = 1u;
    OpSbcValue(cpu, FIELD_SCREEN_HALF_HEIGHT);
    Write16Direct(memory, cpu, DP_SCRATCH_C, cpu->accumulator);
    LoadX16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_TABLE_OFFSET, 0u));
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_SCROLL_X, cpu->x));
    Compare16(cpu, cpu->accumulator, Read16Direct(memory, cpu, DP_SCRATCH_A));
    cpu->carry = 1u;
    if (cpu->zero) {
        LoadA16(cpu,
                Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_SCROLL_Y, cpu->x));
        Compare16(cpu, cpu->accumulator, Read16Direct(memory, cpu, DP_SCRATCH_C));
        cpu->carry = 1u;
        if (cpu->zero) {
            SetAccumulatorWidth(cpu, 1u);
            StoreZeroAbsolute8(memory, cpu, WRAM_UNK_7E05A8, 0u);
            StoreZeroAbsolute8(memory, cpu, WRAM_UNK_7E05A8 + 1u, 0u);
            cpu->carry = 0u;
        }
    }
    SimulateRtsFrame(memory, cpu);
}

static unsigned TextFinishScript(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                 uint32_t *handoff, TextCommandServices *services) {
    LoadAAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 0u);
    BitImmediate8(cpu, 1u);
    bool finish_window = !cpu->zero;
    if (finish_window) {
        LoadAAbsolute8(memory, cpu, WRAM_WINDOW_MODE, 0u);
        BitImmediate8(cpu, 2u);
        finish_window = cpu->zero;
    }
    if (finish_window) {
        StoreZeroAbsolute8(memory, cpu, TEXT_PROMPT_TIMER, 0u);
        LoadAAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 0u);
        BitImmediate8(cpu, 0x80u);
        if (cpu->zero) {
            LoadA8(cpu, 0x88u);
            StoreAAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0u);
            return TEXT_OPCODE_EXIT;
        }
        LoadA8(cpu, 0x20u);
        TestBitsAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 1u);
        LoadA8(cpu, 0xf0u);
        Write8(memory, 0x7fd0c1u, A8(cpu));
    } else {
        TextFollowCameraActor(memory, cpu, 0x9d97u);
        SetAccumulatorWidth(cpu, 1u);
        if (cpu->carry) {
            LoadA8(cpu, 2u);
            StoreAAbsolute8(memory, cpu, WRAM_UNK_7E05A8, 0u);
            Lufia2TextPrevByte(memory, cpu, 0x9da3u);
            return TEXT_OPCODE_EXIT;
        }
    }
    Lufia2TextReleaseActors(memory, cpu, 0x9da8u);
    StoreZeroAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0u);
    const unsigned flow =
        TextCallCommandChild(memory, cpu, services, 0x809dacu, 0x80ef2fu, handoff);
    return flow == TEXT_OPCODE_NEXT ? TEXT_OPCODE_EXIT : flow;
}

static unsigned TextMoveCameraTarget(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                     uint32_t *handoff) {
    SetAccumulatorWidth(cpu, 0u);
    LoadX16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_TABLE_OFFSET, 0u));
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_SCROLL_X, cpu->x));
    Write16Direct(memory, cpu, TEXT_CAMERA_OFFSET_X, cpu->accumulator);
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_SCROLL_Y, cpu->x));
    Write16Direct(memory, cpu, TEXT_CAMERA_OFFSET_Y, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1u);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_B));
    ExchangeAccumulatorBytes(cpu);
    LoadA8(cpu, 0u);
    SetAccumulatorWidth(cpu, 0u);
    for (unsigned shift = 0u; shift < 4u; ++shift)
        LsrA16(cpu);
    Write16Direct(memory, cpu, TEXT_CAMERA_DISTANCE, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1u);
    TransferDirectToA(cpu);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A));
    for (unsigned shift = 0u; shift < 3u; ++shift)
        LsrA8(cpu);
    TransferAToX(cpu);
    SetAccumulatorWidth(cpu, 0u);
    const uint16_t target =
        Read16ProgramIndexed(memory, cpu, TEXT_CAMERA_DIRECTIONS, cpu->x);
    SimulateJsrFrame(memory, cpu, 0xb57bu);
    uint8_t coordinate;
    switch (target) {
    case 0xb5c6u:
    case 0xb5ceu:
        coordinate = TEXT_CAMERA_OFFSET_Y;
        break;
    case 0xb5d6u:
    case 0xb5deu:
        coordinate = TEXT_CAMERA_OFFSET_X;
        break;
    default:
        *handoff = ((uint32_t)cpu->program_bank << 16) | target;
        return TEXT_OPCODE_HANDOFF;
    }
    LoadA16(cpu, Read16Direct(memory, cpu, coordinate));
    const bool subtract = target == 0xb5c6u || target == 0xb5d6u;
    cpu->carry = subtract;
    const uint16_t distance = Read16Direct(memory, cpu, TEXT_CAMERA_DISTANCE);
    if (subtract)
        OpSbcValue(cpu, distance);
    else
        OpAdcValue(cpu, distance);
    Write16Direct(memory, cpu, coordinate, cpu->accumulator);
    SimulateRtsFrame(memory, cpu);
    LoadA16(cpu, Read16Direct(memory, cpu, TEXT_CAMERA_OFFSET_X));
    Write16Long(memory, FIELD_SCRIPTED_CAMERA_X, cpu->accumulator);
    LoadA16(cpu, Read16Direct(memory, cpu, TEXT_CAMERA_OFFSET_Y));
    Write16Long(memory, FIELD_SCRIPTED_CAMERA_Y, cpu->accumulator);
    SetAccumulatorWidth(cpu, 1u);
    LoadA8(cpu, 8u);
    TestBitsAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 1u);
    return TEXT_OPCODE_NEXT;
}

static unsigned TextStartCameraScroll(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                      uint32_t *handoff) {
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A));
    And8(cpu, 0xf0u);
    Compare8(cpu, A8(cpu), TEXT_CAMERA_CELL_MODE);
    if (cpu->zero) {
        LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_B));
        StoreADirect8(memory, cpu, DP_SCRATCH_C);
        Lufia2TextNextByte(memory, cpu, 0xb50cu);
        StoreADirect8(memory, cpu, DP_SCRATCH_D);
        TextSetCameraCell(memory, cpu, 0xb511u);
        return TEXT_OPCODE_NEXT;
    }
    Compare8(cpu, A8(cpu), TEXT_CAMERA_ACTOR_MODE);
    if (cpu->zero) {
        LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A));
        StoreADirect8(memory, cpu, DP_SCRATCH_C);
        LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_B));
        const uint32_t child = Lufia2TextReadSceneCell(memory, cpu, 0xb522u);
        if (child) {
            *handoff = child;
            return TEXT_OPCODE_HANDOFF;
        }
        LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_C));
        StoreADirect8(memory, cpu, DP_SCRATCH_A);
        LoadAAbsolute8(memory, cpu, WRAM_UNK_7E120A, 0u);
        StoreADirect8(memory, cpu, DP_SCRATCH_C);
        LoadAAbsolute8(memory, cpu, WRAM_UNK_7E120B, 0u);
        StoreADirect8(memory, cpu, DP_SCRATCH_D);
        TextSetCameraCell(memory, cpu, 0xb533u);
        return TEXT_OPCODE_NEXT;
    }
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_B));
    if (!cpu->zero) {
        LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A));
        And8(cpu, 0x0fu);
        StoreAAbsolute8(memory, cpu, WRAM_UNK_7E05A8, 0u);
        return TextMoveCameraTarget(memory, cpu, handoff);
    }
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_A));
    And8(cpu, 0x0fu);
    StoreAAbsolute8(memory, cpu, WRAM_UNK_7E05A8, 0u);
    TextFollowCameraActor(memory, cpu, 0xb544u);
    if (!cpu->carry)
        return TEXT_OPCODE_NEXT;
    SetAccumulatorWidth(cpu, 1u);
    for (unsigned byte = 0u; byte < 3u; ++byte)
        Lufia2TextPrevByte(memory, cpu, (uint16_t)(0xb4f4u + byte * 3u));
    return TEXT_OPCODE_EXIT;
}

/* $41: scroll the view or wait for it. */
static unsigned TextOpScrollView(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                 uint32_t *handoff, TextCommandServices *services) {
    Lufia2TextNextByte(memory, cpu, 0xb4c6u);                        /* B4C4 */
    StoreADirect8(memory, cpu, DP_SCRATCH_A);
    Lufia2TextNextByte(memory, cpu, 0xb4cbu);
    StoreADirect8(memory, cpu, DP_SCRATCH_B);
    LoadA8(cpu, DirectByte(memory, cpu, DP_SCRATCH_B));
    Compare8(cpu, A8(cpu), 0xffu);
    if (!cpu->zero) {
        if (TextCommandContext(cpu, services))
            return TextStartCameraScroll(memory, cpu, handoff);
        *handoff = 0x80b4feu;
        return TEXT_OPCODE_HANDOFF;
    }
    SetAccumulatorWidth(cpu, 0);                               /* B4D4 */
    LoadX16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_TABLE_OFFSET, 0));
    LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_SCROLL_X, cpu->x));
    Compare16(cpu, cpu->accumulator, Read16Long(memory, FIELD_SCRIPTED_CAMERA_X));
    if (cpu->zero) {
        LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, WRAM_FIELD_LAYER_SCROLL_Y,
            cpu->x));
        Compare16(cpu, cpu->accumulator, Read16Long(memory, FIELD_SCRIPTED_CAMERA_Y));
        SetAccumulatorWidth(cpu, 1);
        if (cpu->zero)
            return TEXT_OPCODE_NEXT;                           /* B58F */
    }
    SetAccumulatorWidth(cpu, 1);                               /* B4F0 */
    Lufia2TextPrevByte(memory, cpu, 0xb4f4u);
    Lufia2TextPrevByte(memory, cpu, 0xb4f7u);
    Lufia2TextPrevByte(memory, cpu, 0xb4fau);
    return TEXT_OPCODE_EXIT;
}

static void TextUpdateSpeaker(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                              uint16_t return_address) {
    SimulateJslFrame(memory, cpu, 0x80u, return_address);
    LoadAAbsolute8(memory, cpu, TEXT_SPEAKER_ACTOR, 0); /* C1DF */
    Compare8(cpu, A8(cpu), 0xffu);
    if (!cpu->zero) {
        Lufia2EventFindActorId(memory, cpu, 0xc1e9u);
        if (!cpu->carry) {
            LoadXDirect(memory, cpu, DP_ACTOR_SLOT); /* C1EC */
            LoadAAbsolute8(memory, cpu, WRAM_UNK_7E1291, cpu->x);
            LsrA8(cpu);
            LsrA8(cpu);
            LsrA8(cpu);
            LsrA8(cpu);
            LsrA8(cpu);
            cpu->carry = 0;
            Adc8(cpu, 0x45u);
            StoreAAbsolute8(memory, cpu, TEXT_TYPING_SOUND, 0);
        }
    }
    SimulateRtlFrame(memory, cpu);
}

/* $01: wait for a button. */
static unsigned TextOpWaitForButton(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    StoreZeroAbsolute8(memory, cpu, TEXT_PROMPT_ELAPSED, 0); /* 9DB3 */
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->y);
    LoadA8(cpu, 0x02u);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 1);
    LoadA8(cpu, 0x01u);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    LoadAAbsolute8(memory, cpu, TEXT_SPEAKER_REQUEST, 0);
    Compare8(cpu, A8(cpu), 0xffu);
    if (!cpu->zero)
        StoreAAbsolute8(memory, cpu, TEXT_SPEAKER_ACTOR, 0);
    TextUpdateSpeaker(memory, cpu, 0x9dd0u);
    return TEXT_OPCODE_EXIT;
}

/* Window state bits of a choice. */
enum {
    TEXT_WINDOW_CHOICE_SHOWN = 0x02,
    TEXT_WINDOW_CHOICE_BITS = 0x06,
    TEXT_STATE_MODE_BIT = 0x01,
};

/* After a step, the selected entry wraps around the list. */
static void TextChoiceWrapCursor(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, TEXT_CHOICE_COUNT, 0);
    DecrementA8(cpu); /* last entry */
    /* The pair leaves only the entry's sign in the flags. */
    StepMemory8(memory, cpu, AbsoluteIndexedAddress(cpu, TEXT_CHOICE_INDEX, 0), 1);
    StepMemory8(memory, cpu, AbsoluteIndexedAddress(cpu, TEXT_CHOICE_INDEX, 0), -1);
    if (cpu->negative) {
        StoreAAbsolute8(memory, cpu, TEXT_CHOICE_INDEX, 0); /* before the first */
    } else {
        Compare8(cpu, A8(cpu), AbsoluteByte(memory, cpu, TEXT_CHOICE_INDEX, 0));
        if (!cpu->carry)
            StoreZeroAbsolute8(memory, cpu, TEXT_CHOICE_INDEX, 0); /* past the last */
    }
}

/* The script continues at the target of the confirmed entry. */
static void TextChoiceJump(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, TEXT_CHOICE_TABLE_BANK, 0);
    StoreAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
    PushAccumulator8(memory, cpu);
    PullDataBank(memory, cpu);
    TransferDirectToA(cpu);
    LoadAAbsolute8(memory, cpu, TEXT_CHOICE_INDEX, 0);
    SetAccumulatorWidth(cpu, 0);
    AslA16(cpu);
    cpu->carry = 0;
    Add16Value(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_CHOICE_TABLE, 0));
    Lufia2TextSetScriptPointer(memory, cpu, 0x9f9fu);
    SetAccumulatorWidth(cpu, 1);
    Lufia2TextNextWord(memory, cpu, 0x9fa4u); /* target offset */
    SetAccumulatorWidth(cpu, 0);
    cpu->carry = 0;
    Add16Value(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_SCRIPT_BASE, 0));
    PushAccumulator16(memory, cpu);
    SetAccumulatorWidth(cpu, 1);
    LoadAAbsolute8(memory, cpu, TEXT_SCRIPT_BASE_BANK, 0);
    StoreAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
    SetAccumulatorWidth(cpu, 0);
    PullAccumulator16(memory, cpu);
    Lufia2TextSetScriptPointer(memory, cpu, 0x9fb9u);
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->y);
    SetAccumulatorWidth(cpu, 1);
    LoadA8(cpu, TEXT_STATE_MODE_BIT);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    LoadA8(cpu, TEXT_WINDOW_CHOICE_BITS);
    TestBitsAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 0);
}

/* $0B: choice cursor; up/down move, A/L confirm, B cancels. */
static unsigned TextOpChoice(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    bool moved = true;

    LoadA8(cpu, 0x0fu);                                        /* 9F37 */
    StoreAAbsolute8(memory, cpu, TEXT_UNK_0563, 0);
    LoadA8(cpu, TEXT_WINDOW_CHOICE_SHOWN);
    TestBitsAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 1);
    if (cpu->zero) {
        StoreZeroAbsolute8(memory, cpu, TEXT_CHOICE_INDEX, 0);
        TextChoiceCursor(memory, cpu, 0x9f48u, 1);
    }
    if (TextButtonPressed(memory, cpu, 0x9f4du, JOY_HIGH_UP, JOYPAD_HIGH_BYTE)) {
        TextChoiceCursor(memory, cpu, 0x9f52u, 0);
        StepMemory8(memory, cpu, AbsoluteIndexedAddress(cpu, TEXT_CHOICE_INDEX, 0), -1);
    } else if (TextButtonPressed(memory, cpu, 0x9f5cu, JOY_HIGH_DOWN,
                                 JOYPAD_HIGH_BYTE)) {
        TextChoiceCursor(memory, cpu, 0x9f61u, 0);
        StepMemory8(memory, cpu, AbsoluteIndexedAddress(cpu, TEXT_CHOICE_INDEX, 0), 1);
    } else {
        moved = false;
    }
    if (moved) {
        TextChoiceWrapCursor(memory, cpu);
        TextChoiceCursor(memory, cpu, 0x9f80u, 1);
    } else if (TextButtonPressed(memory, cpu, 0x9f87u, JOY_LOW_A | JOY_LOW_L,
                                 JOYPAD_LOW_BYTE)) {
        TextChoiceJump(memory, cpu);
        return TEXT_OPCODE_NEXT;
    } else if (TextButtonPressed(memory, cpu, 0x9fd0u, JOY_HIGH_B, JOYPAD_HIGH_BYTE)) {
        TextCloseWindow(memory, cpu, 0x9fd5u);
        StoreZeroAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 0);
        LoadA8(cpu, TEXT_STATE_MODE_BIT);
        TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
        return TEXT_OPCODE_NEXT;
    }
    Lufia2TextPrevByte(memory, cpu, 0x9fe3u);                        /* 9FE1 */
    return TEXT_OPCODE_EXIT;
}

/* $69: window mode $09A7. */
static unsigned TextOpWindowMode(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint32_t *handoff) {
    unsigned i;

    Lufia2TextNextByte(memory, cpu, 0xbcbeu);                        /* BCBC */
    StoreAAbsolute8(memory, cpu, WRAM_WINDOW_MODE, 0);
    BitImmediate8(cpu, 0x02u);
    if (cpu->zero)
        return TEXT_OPCODE_NEXT;
    SetAccumulatorWidth(cpu, 0);                               /* BCC6 */
    SetIndexWidth(cpu, 0);
    PushY(memory, cpu);
    PushDataBank(memory, cpu);
    LoadX16(cpu, 0xbfe0u);
    LoadY16(cpu, 0x0500u);
    LoadA16(cpu, 0x001fu);
    for (i = 0; i < 0x20u; ++i) {                              /* MVN $00,$A6 */
        Write8(memory, cpu->y, Read8(memory, 0xa60000u | cpu->x));
        cpu->x = (uint16_t)(cpu->x + 1u);
        cpu->y = (uint16_t)(cpu->y + 1u);
    }
    cpu->accumulator = 0xffffu;
    cpu->data_bank = 0x00u;
    SetAccumulatorWidth(cpu, 1);
    LoadA8(cpu, 0x80u);
    StoreADirect8(memory, cpu, DP_NMI_UPLOAD_FLAGS);
    SimulateJsrFrame(memory, cpu, 0xbcdeu);
    *handoff = 0x80bf0bu;                                      /* frame wait */
    return TEXT_OPCODE_HANDOFF;
}

/* $03: new line. */
static unsigned TextOpNewLine(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    TextNewLine(memory, cpu, 0x9dd7u);
    return TEXT_OPCODE_NEXT;
}

/* $05/$06: call a sub-script from table 0 or 1. */
static unsigned TextOpSubScript(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    Lufia2TextNextByte(memory, cpu, (uint16_t)(handler + 2u));
    ExchangeAccumulatorBytes(cpu);
    LoadA8(cpu, handler == TEXT_OP_SUB_SCRIPT_05 ? 0x00u : 0x01u);
    TextSubScript(memory, cpu);
    return TEXT_OPCODE_NEXT;
}

/* $0C-$0F: print ? ! , . then a new line. */
static unsigned TextOpPunctuationNewLine(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    LoadA8(cpu, handler == TEXT_OP_QUESTION_NEW_LINE      ? '?'
                : handler == TEXT_OP_EXCLAMATION_NEW_LINE ? '!'
                : handler == TEXT_OP_COMMA_NEW_LINE       ? ','
                                                          : '.');
    StoreAAbsolute8(memory, cpu, TEXT_GLYPH, 0);
    StoreZeroAbsolute8(memory, cpu, (TEXT_GLYPH + 1u), 0);
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->y);
    TextGlyphUpload(memory, cpu, 0x9f09u);
    TextNewLine(memory, cpu, 0x9f0cu);
    return TEXT_OPCODE_EXIT;
}

/* $15: goto when the event flag is set. */
static unsigned TextOpGotoIfFlag(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    Lufia2TextNextByte(memory, cpu, 0xa28au);
    Lufia2TextTestFlag(memory, cpu, 0xa28du);
    if (!cpu->zero) {
        Lufia2TextGoto(memory, cpu);
        return TEXT_OPCODE_NEXT;
    }
    Lufia2TextNextByte(memory, cpu, 0xa295u);                    /* A293 */
    Lufia2TextNextByte(memory, cpu, 0xa298u);
    return TEXT_OPCODE_NEXT;
}

/* $80:BE1E: test the selected event flag, retaining caller widths and Y. */
void Lufia2TextTestFlag(const Lufia2Memory *memory, Lufia2CpuState *cpu,
    uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    PushY(memory, cpu);                                    /* BE1E */
    Push8(memory, cpu, PackStatus(cpu));
    TextFlagBit(memory, cpu, 0xbe22u);
    cpu->x = DirectByte(memory, cpu, DP_SCRATCH_C);
    SetNz8(cpu, (uint8_t)cpu->x);
    LoadA8(cpu, Read8(memory, LongIndexedAddress(WRAM_EVENT_FLAGS, cpu->x)));
    And8(cpu, DirectByte(memory, cpu, DP_SCRATCH_D));
    UnpackStatus(cpu, Pull8(memory, cpu));
    cpu->y = PullIndexValue(memory, cpu);
    LoadA8(cpu, A8(cpu));
    SimulateRtsFrame(memory, cpu);
}

/* $1A/$1B: set or clear an event flag. */
static unsigned TextOpChangeFlag(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    LoadAAbsolute8(memory, cpu, 0x0000u, cpu->y);
    PushY(memory, cpu);
    TextFlagBit(memory, cpu, (uint16_t)(handler + 6u));
    cpu->x = DirectByte(memory, cpu, DP_SCRATCH_C);
    SetNz8(cpu, (uint8_t)cpu->x);
    if (handler == TEXT_OP_SET_FLAG) {
        LoadAAbsolute8(memory, cpu, WRAM_EVENT_FLAGS, cpu->x);
        Or8(cpu, DirectByte(memory, cpu, DP_SCRATCH_D));
    } else {
        LoadA8(cpu, (uint8_t)(A8(cpu) ^ 0xffu));
        LoadA8(cpu, (uint8_t)(A8(cpu) & Read8(memory,
            AbsoluteIndexedAddress(cpu, WRAM_EVENT_FLAGS, cpu->x))));
    }
    StoreAAbsolute8(memory, cpu, WRAM_EVENT_FLAGS, cpu->x);
    SetIndexWidth(cpu, 0);
    cpu->y = PullIndexValue(memory, cpu);
    Lufia2TextNextByte(memory, cpu, (uint16_t)(handler + 0x16u));
    return TEXT_OPCODE_NEXT;
}

/* $1C: goto. */
static unsigned TextOpGoto(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    Lufia2TextGoto(memory, cpu);
    return TEXT_OPCODE_NEXT;
}

/* $1D: store a byte into variable $079E+n. */
static unsigned TextOpSetVariable(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    TransferDirectToA(cpu);
    Lufia2TextNextByte(memory, cpu, 0xa3e2u);
    TransferAToX(cpu);
    Lufia2TextNextByte(memory, cpu, 0xa3e6u);
    StoreAAbsolute8(memory, cpu, TEXT_VARIABLES, cpu->x);
    return TEXT_OPCODE_NEXT;
}

/* $3E/$3F: forced blank or full brightness. */
static unsigned TextOpSetBrightness(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    StoreAImmediate8(memory, cpu,
        handler == TEXT_OP_FORCED_BLANK ? BRIGHTNESS_FORCED_BLANK
                                        : BRIGHTNESS_FULL,
        WRAM_BRIGHTNESS);
    return TEXT_OPCODE_NEXT;
}

/* $4F/$5F: skip one operand byte. */
static unsigned TextOpSkipOperand(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    Lufia2TextNextByte(memory, cpu, (uint16_t)(handler + 2u));
    return TEXT_OPCODE_NEXT;
}

/* $27/$2A: skip two or three operand bytes. */
static unsigned TextOpSkipOperands(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    Lufia2TextNextByte(memory, cpu, (uint16_t)(handler + 2u));
    Lufia2TextNextByte(memory, cpu, (uint16_t)(handler + 5u));
    if (handler == TEXT_OP_SKIP_3)
        Lufia2TextNextByte(memory, cpu, (uint16_t)(handler + 8u));
    return TEXT_OPCODE_NEXT;
}

/* $50: typing sound off. */
static unsigned TextOpTypingSoundOff(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    StoreZeroAbsolute8(memory, cpu, TEXT_TYPING_SOUND, 0);
    return TEXT_OPCODE_NEXT;
}

/* $C1: two bytes into $7F:D4F3/D4F4. */
static unsigned TextOpStoreD4F3(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    Lufia2TextNextByte(memory, cpu, 0xb119u);
    Write8(memory, WRAM_OBJECT_SPAWN_IDS, A8(cpu));
    Lufia2TextNextByte(memory, cpu, 0xb120u);
    Write8(memory, (WRAM_OBJECT_SPAWN_IDS + 1u), A8(cpu));
    return TEXT_OPCODE_NEXT;
}

/* $5A: start a screen shake. */
static unsigned TextOpStartShake(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    unsigned i;

    LoadA8(cpu, 0x04u);
    TestBitsAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 1);
    for (i = 0; i < 3u; ++i) {
        Lufia2TextNextByte(memory, cpu, (uint16_t)(0xba23u + 7u * i));
        Write8(memory, FIELD_SHAKE_PARAM_7E + i, A8(cpu));
    }
    return TEXT_OPCODE_NEXT;
}

/* $8A: stop the screen shake. */
static unsigned TextOpStopShake(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    unsigned i;

    TransferDirectToA(cpu);
    for (i = 0; i < 4u; ++i)
        Write8(memory, 0x7fd081u + i, A8(cpu));
    LoadAAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0);
    And8(cpu, 0xfbu);
    StoreAAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0);
    return TEXT_OPCODE_NEXT;
}

/* $C5: stop COLDATA and palette fades. */
static unsigned TextOpStopColorFades(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    LoadA8(cpu, 0x80u);
    TestBitsAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0);
    LoadA8(cpu, 0x01u);
    TestBitsAbsolute8(memory, cpu, WRAM_PALETTE_FADE, 0);
    return TEXT_OPCODE_NEXT;
}

/* $B5: clear $089D, set $085D. */
static unsigned TextOpB5(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    StoreZeroAbsolute8(memory, cpu, TEXT_UNK_089D, 0);
    StoreAImmediate8(memory, cpu, 0xffu, TEXT_UNK_085D);
    return TEXT_OPCODE_NEXT;
}

/* $57: wait until no screen effect runs. */
static unsigned TextOpWaitForEffects(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0);
    if (!cpu->zero) {
        Lufia2TextPrevByte(memory, cpu, 0xb999u);
        return TEXT_OPCODE_EXIT;
    }
    return TEXT_OPCODE_NEXT;
}

/* $71: wait for $7F:D0FC frames. */
static unsigned TextOpWaitD0FC(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    LoadA8(cpu, (uint8_t)(Read8(memory, TEXT_WAIT_FRAMES) - 1u));
    Write8(memory, TEXT_WAIT_FRAMES, A8(cpu));
    if (!cpu->zero) {
        Lufia2TextPrevByte(memory, cpu, 0xb8adu);
        return TEXT_OPCODE_EXIT;
    }
    return TEXT_OPCODE_NEXT;
}

/* $76: wait until the brightness fade ends. */
static unsigned TextOpWaitForFade(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, WRAM_FADE_CONTROL, 0);
    if (cpu->zero) {
        LoadAAbsolute8(memory, cpu, WRAM_SCREEN_EFFECTS, 0);
        BitImmediate8(cpu, 0x03u);
        if (cpu->zero)
            return TEXT_OPCODE_NEXT;
    }
    Lufia2TextPrevByte(memory, cpu, 0xb9aeu);
    return TEXT_OPCODE_EXIT;
}

/* $AA: clear $7F:D100-D103. */
static unsigned TextOpClearD100(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    SetAccumulatorWidth(cpu, 0);
    TransferDirectToA(cpu);
    Write16Long(memory, EVENT_SCRIPT_FLAGS, cpu->accumulator);
    Write16Long(memory, (EVENT_SCRIPT_FLAGS + 2u), cpu->accumulator);
    SetAccumulatorWidth(cpu, 1);
    return TEXT_OPCODE_NEXT;
}

/* $CC: raise $0B62 to $7F:D4F7. */
static unsigned TextOpRaise0B62(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, TEXT_UNK_0B62, 0);
    if (cpu->zero) {
        LoadA8(cpu, Read8(memory, TEXT_UNK_7FD4F7));
        Compare8(cpu, A8(cpu),
                 Read8(memory, AbsoluteIndexedAddress(cpu, TEXT_UNK_0B62, 0)));
        if (cpu->carry)
            StoreAAbsolute8(memory, cpu, TEXT_UNK_0B62, 0);
    }
    return TEXT_OPCODE_NEXT;
}

/* $60: write a byte to PPU register $2100+n. */
static unsigned TextOpWritePpu(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    TransferDirectToA(cpu);
    Lufia2TextNextByte(memory, cpu, 0xbc0eu);
    TransferAToX(cpu);
    Lufia2TextNextByte(memory, cpu, 0xbc12u);
    StoreAAbsolute8(memory, cpu, SNES_INIDISP, cpu->x);
    return TEXT_OPCODE_NEXT;
}

/* $1E: add a byte to variable $079E+n. */
static unsigned TextOpAddVariable(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    TransferDirectToA(cpu);
    Lufia2TextNextByte(memory, cpu, 0xa3f0u);
    TransferAToX(cpu);
    Lufia2TextNextByte(memory, cpu, 0xa3f4u);
    cpu->carry = 0;
    Adc8(cpu, Read8(memory, AbsoluteIndexedAddress(cpu, TEXT_VARIABLES, cpu->x)));
    StoreAAbsolute8(memory, cpu, TEXT_VARIABLES, cpu->x);
    return TEXT_OPCODE_NEXT;
}

/* $09: print the name buffer at $0BAD. */
static unsigned TextOpPrintName(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    Write16Absolute(memory, cpu, TEXT_CALLER_POINTER, cpu->y);
    LoadAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
    StoreAAbsolute8(memory, cpu, TEXT_CALLER_BANK, 0);
    LoadA8(cpu, 0x10u);
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 1);
    LoadY16(cpu, TEXT_NAME_BUFFER);
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->y);
    StoreZeroAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
    return TEXT_OPCODE_RELOAD;
}

/* $22/$26: add or subtract gold. */
static unsigned TextOpChangeGold(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    Lufia2TextNextWord(memory, cpu, (uint16_t)(handler + 2u));
    TextGold(memory, cpu, handler == TEXT_OP_ADD_GOLD, (uint16_t)(handler + 5u));
    return TEXT_OPCODE_NEXT;
}

/* $94-$96: COLDATA fade with preset colour bits. */
static unsigned TextOpColorFade(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler) {
    LoadA8(cpu, handler == TEXT_OP_COLOR_FADE_95 ? 0x53u
        : handler == TEXT_OP_COLOR_FADE_94 ? 0x93u : 0xd3u);
    TextColorFade(memory, cpu, (uint16_t)(handler + 4u));
    return TEXT_OPCODE_NEXT;
}

static unsigned TextOpSetSpeaker(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                                 uint16_t handler, uint32_t *handoff,
                                 TextCommandServices *services) {
    static const struct {
        uint16_t handler;
        uint8_t actor;
    } speakers[] = {{0xbc19u, 0u}, {0xbc1du, 1u}, {0xbc21u, 2u}, {0xbc25u, 3u},
                    {0xbc29u, 5u}, {0xbc2du, 4u}, {0xbc31u, 6u}};
    if (cpu->program_bank != 0x80u || !cpu->accumulator_is_8_bit ||
        cpu->index_is_8_bit || cpu->direct_page || cpu->decimal ||
        cpu->stack < 0x1f10u || cpu->stack > 0x1ffcu)
        return TEXT_OPCODE_HANDOFF;
    if (handler == TEXT_OP_REFRESH_SPEAKER) {
        TextUpdateSpeaker(memory, cpu, 0xb8fcu);
        return TEXT_OPCODE_NEXT;
    }
    if (handler == TEXT_OP_SET_SPEAKER)
        Lufia2TextNextByte(memory, cpu, 0xa070u);
    else {
        for (unsigned i = 0; i < sizeof speakers / sizeof speakers[0]; ++i) {
            if (speakers[i].handler == handler) {
                LoadA8(cpu, speakers[i].actor);
                break;
            }
        }
    }
    StoreAAbsolute8(memory, cpu, TEXT_SPEAKER_ACTOR, 0);
    TextUpdateSpeaker(memory, cpu, 0xbc39u);
    return TextOpenWindow(memory, cpu, handoff, services);
}

/* Script opcodes behind JMP ($CA14,x); others hand off. */
static unsigned TextScriptOpcode(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu,
    uint16_t handler,
    uint32_t *handoff,
    TextCommandServices *services) {
    unsigned i;
    if (services->child &&
        (handler == TEXT_OP_SKIP_BRANCH || handler == TEXT_OP_WINDOW_MODE)) {
        services->result = handler == TEXT_OP_SKIP_BRANCH
            ? Lufia2TextPlaceNextSceneActor(memory, cpu, services->child,
                                           services->context)
            : Lufia2TextSetWindowMode(memory, cpu, services->child,
                                     services->context);
        if (services->result.flow == LUFIA2_EXECUTION_RETURNED)
            return TEXT_OPCODE_NEXT;
        if (services->result.flow == LUFIA2_EXECUTION_CHILD_UNWOUND)
            return TEXT_OPCODE_CHILD_UNWOUND;
        *handoff = services->result.pc;
        return TEXT_OPCODE_HANDOFF;
    }
    if (handler == 0xa2e1u && services->child) {
        services->result = Lufia2TextRecoverParty(
            memory, cpu, services->child, services->context);
        if (services->result.flow == LUFIA2_EXECUTION_RETURNED)
            return TEXT_OPCODE_NEXT;
        if (services->result.flow == LUFIA2_EXECUTION_CHILD_UNWOUND)
            return TEXT_OPCODE_CHILD_UNWOUND;
        *handoff = services->result.pc;
        return TEXT_OPCODE_HANDOFF;
    }
    if (handler == 0xba39u && services->child) {
        services->result = Lufia2TextRunSceneOperation(
            memory, cpu, services->child, services->context);
        if (services->result.flow == LUFIA2_EXECUTION_RETURNED)
            return services->result.pc == LUFIA2_TEXT_COMMAND_YIELD ?
                TEXT_OPCODE_EXIT : TEXT_OPCODE_NEXT;
        if (services->result.flow == LUFIA2_EXECUTION_CHILD_UNWOUND)
            return TEXT_OPCODE_CHILD_UNWOUND;
        *handoff = services->result.pc;
        return TEXT_OPCODE_HANDOFF;
    }

    if (services->child) {
        const uint8_t script_bank = cpu->data_bank;
        if (handler == 0xabd0u)
            services->result = Lufia2TextRunCaveTransition(
                memory, cpu, services->child, services->context);
        else {
            services->result = Lufia2TextRunFieldCommand(
                memory, cpu, handler, services->child, services->context);
            if (services->result.flow == LUFIA2_EXECUTION_RETURNED &&
                !services->result.pc)
                services->result = Lufia2TextRunMenuCommand(
                    memory, cpu, handler, services->child, services->context);
            if (services->result.flow == LUFIA2_EXECUTION_RETURNED &&
                !services->result.pc)
                services->result = Lufia2TextRunSystemCommand(
                    memory, cpu, handler, services->child, services->context);
            if (services->result.flow == LUFIA2_EXECUTION_RETURNED &&
                !services->result.pc)
                services->result = Lufia2TextRunCameraCommand(
                    memory, cpu, handler, services->child, services->context);
            if (services->result.flow == LUFIA2_EXECUTION_RETURNED &&
                !services->result.pc)
                services->result = Lufia2TextRunRenderCommand(
                    memory, cpu, handler, services->child, services->context);
        }
        if (services->result.flow == LUFIA2_EXECUTION_CHILD_UNWOUND)
            return TEXT_OPCODE_CHILD_UNWOUND;
        if (services->result.flow == LUFIA2_EXECUTION_BOUNDARY) {
            *handoff = services->result.pc;
            return TEXT_OPCODE_HANDOFF;
        }
        if (services->result.pc == LUFIA2_TEXT_COMMAND_NEXT) {
            if (!cpu->accumulator_is_8_bit || cpu->index_is_8_bit ||
                cpu->direct_page || cpu->decimal || cpu->data_bank != script_bank) {
                *handoff = LUFIA2_TEXT_COMMAND_NEXT;
                return TEXT_OPCODE_HANDOFF;
            }
            return TEXT_OPCODE_NEXT;
        }
        if (services->result.pc == LUFIA2_TEXT_COMMAND_YIELD)
            return TEXT_OPCODE_EXIT;
    }

    const uint32_t cave_flow = Lufia2TextExecuteCaveCommand(memory, cpu, handler);
    if (cave_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (cave_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (cave_flow) {
        *handoff = cave_flow;
        return TEXT_OPCODE_HANDOFF;
    }
    const uint32_t visibility_flow = Lufia2TextExecuteActorVisibility(memory, cpu, handler);
    if (visibility_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (visibility_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (visibility_flow) {
        *handoff = visibility_flow;
        return TEXT_OPCODE_HANDOFF;
    }
    const uint32_t script_flow = Lufia2TextExecuteScriptCommand(memory, cpu, handler);
    if (services->child && script_flow == 0x80a3c6u) {
        Lufia2TextGoto(memory, cpu);
        return TEXT_OPCODE_NEXT;
    }
    if (script_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (script_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (script_flow == 0x809d3eu)
        return TextOpenWindow(memory, cpu, handoff, services);
    if (script_flow) {
        *handoff = script_flow;
        return TEXT_OPCODE_HANDOFF;
    }
    if (Lufia2TextExecuteStateCommand(memory, cpu, handler))
        return TEXT_OPCODE_NEXT;
    const Lufia2TextCommandFlow actor_flow =
        Lufia2TextExecuteActorCommand(memory, cpu, handler);
    if (actor_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (actor_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    const uint32_t scene_flow = Lufia2TextExecuteSceneCommand(memory, cpu, handler);
    if (scene_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (scene_flow) {
        *handoff = scene_flow;
        return TEXT_OPCODE_HANDOFF;
    }
    const uint32_t field_flow = Lufia2TextExecuteFieldCommand(memory, cpu, handler);
    if (field_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (field_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (field_flow) {
        *handoff = field_flow;
        return TEXT_OPCODE_HANDOFF;
    }

    const uint32_t render_flow = Lufia2TextExecuteRenderCommand(memory, cpu, handler);
    if (render_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (render_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (render_flow == 0x80bce4u)
        return TEXT_OPCODE_PRINT;
    if (render_flow) {
        *handoff = render_flow;
        return TEXT_OPCODE_HANDOFF;
    }
    const uint32_t tile_flow = Lufia2TextExecuteTileCommand(memory, cpu, handler);
    if (tile_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (tile_flow) {
        *handoff = tile_flow;
        return TEXT_OPCODE_HANDOFF;
    }

    const uint32_t system_flow = Lufia2TextExecuteSystemCommand(memory, cpu, handler);
    if (system_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (system_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (system_flow) {
        *handoff = system_flow;
        return TEXT_OPCODE_HANDOFF;
    }

    const uint32_t menu_flow = Lufia2TextExecuteMenuCommand(memory, cpu, handler);
    if (menu_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (menu_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (menu_flow) {
        *handoff = menu_flow;
        return TEXT_OPCODE_HANDOFF;
    }

    const uint32_t party_flow = Lufia2TextExecutePartyCommand(memory, cpu, handler);
    if (party_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (party_flow) {
        *handoff = party_flow;
        return TEXT_OPCODE_HANDOFF;
    }

    if (Lufia2TextExecuteColorCommand(memory, cpu, handler))
        return TEXT_OPCODE_NEXT;
    const uint32_t object_flow = Lufia2TextExecuteObjectCommand(memory, cpu, handler);
    if (object_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (object_flow == LUFIA2_TEXT_COMMAND_YIELD)
        return TEXT_OPCODE_EXIT;
    if (object_flow) {
        *handoff = object_flow;
        return TEXT_OPCODE_HANDOFF;
    }
    const uint32_t camera_flow = Lufia2TextExecuteCameraCommand(memory, cpu, handler);
    if (camera_flow == LUFIA2_TEXT_COMMAND_NEXT)
        return TEXT_OPCODE_NEXT;
    if (camera_flow) {
        *handoff = camera_flow;
        return TEXT_OPCODE_HANDOFF;
    }

    for (i = 0; i < 11u; ++i) {
        if (handler != kTextByteStores[i].handler)
            continue;
        Lufia2TextNextByte(memory, cpu, (uint16_t)(handler + 2u));
        if (kTextByteStores[i].address > 0xffffu)
            Write8(memory, kTextByteStores[i].address, A8(cpu));
        else
            StoreAAbsolute8(memory, cpu,
                (uint16_t)kTextByteStores[i].address, 0);
        return TEXT_OPCODE_NEXT;
    }
    switch (handler) {
    case TEXT_OP_SET_SPEAKER:
    case TEXT_OP_REFRESH_SPEAKER:
    case TEXT_OP_SPEAKER_0:
    case TEXT_OP_SPEAKER_1:
    case TEXT_OP_SPEAKER_2:
    case TEXT_OP_SPEAKER_3:
    case TEXT_OP_SPEAKER_5:
    case TEXT_OP_SPEAKER_4:
    case TEXT_OP_SPEAKER_6:
        return TextOpSetSpeaker(memory, cpu, handler, handoff, services);
    case TEXT_OP_OPEN_WINDOW:
        return TextOpenWindow(memory, cpu, handoff, services);
    case TEXT_OP_WAIT_FOR_ACTOR:
        return TextOpWaitForActor(memory, cpu, handoff, services);
    case TEXT_OP_WAIT_FRAMES:
        return TextOpWaitFrames(memory, cpu);
    case TEXT_OP_WAIT_FOR_PARTY:
        return TextOpWaitForParty(memory, cpu, handoff, services);
    case TEXT_OP_END:
        return TextOpEnd(memory, cpu, handoff, services);
    case TEXT_OP_SKIP_BRANCH:
        return TextOpSkipBranch(memory, cpu, handoff);
    case TEXT_OP_HIDE_ACTOR:
        return TextOpHideActor(memory, cpu);
    case TEXT_OP_MUSIC:
        return TextOpMusic(memory, cpu, handoff, services);
    case TEXT_OP_WAIT_FOR_BUTTON:
        return TextOpWaitForButton(memory, cpu);
    case TEXT_OP_CHOICE:
        return TextOpChoice(memory, cpu);
    case TEXT_OP_WINDOW_MODE:
        return TextOpWindowMode(memory, cpu, handoff);
    case TEXT_OP_WAIT_SECONDS:
        return TextOpWaitSeconds(memory, cpu);
    case TEXT_OP_SCROLL_VIEW:
        return TextOpScrollView(memory, cpu, handoff, services);
    case TEXT_OP_NEW_LINE:
        return TextOpNewLine(memory, cpu);
    case TEXT_OP_SUB_SCRIPT_05:
    case TEXT_OP_SUB_SCRIPT_06:
        return TextOpSubScript(memory, cpu, handler);
    case TEXT_OP_QUESTION_NEW_LINE:
    case TEXT_OP_EXCLAMATION_NEW_LINE:
    case TEXT_OP_COMMA_NEW_LINE:
    case TEXT_OP_PERIOD_NEW_LINE:
        return TextOpPunctuationNewLine(memory, cpu, handler);
    case TEXT_OP_GOTO_IF_FLAG:
        return TextOpGotoIfFlag(memory, cpu);
    case TEXT_OP_CONDITION:
        if (Lufia2TextEvaluateCondition(memory, cpu) == 0x80a3c6u)
            Lufia2TextGoto(memory, cpu);
        return TEXT_OPCODE_NEXT;
    case TEXT_OP_SET_FLAG:
    case TEXT_OP_CLEAR_FLAG:
        return TextOpChangeFlag(memory, cpu, handler);
    case TEXT_OP_GOTO:
        return TextOpGoto(memory, cpu);
    case TEXT_OP_SET_VARIABLE:
        return TextOpSetVariable(memory, cpu);
    case TEXT_OP_FORCED_BLANK:
    case TEXT_OP_FULL_BRIGHTNESS:
        return TextOpSetBrightness(memory, cpu, handler);
    case TEXT_OP_SKIP_1_4F:
    case TEXT_OP_SKIP_1_5F:
        return TextOpSkipOperand(memory, cpu, handler);
    case TEXT_OP_SKIP_2:
    case TEXT_OP_SKIP_3:
        return TextOpSkipOperands(memory, cpu, handler);
    case TEXT_OP_TYPING_SOUND_OFF:
        return TextOpTypingSoundOff(memory, cpu);
    case TEXT_OP_STORE_D4F3:
        return TextOpStoreD4F3(memory, cpu);
    case TEXT_OP_START_SHAKE:
        return TextOpStartShake(memory, cpu);
    case TEXT_OP_STOP_SHAKE:
        return TextOpStopShake(memory, cpu);
    case TEXT_OP_STOP_COLOR_FADES:
        return TextOpStopColorFades(memory, cpu);
    case TEXT_OP_B5:
        return TextOpB5(memory, cpu);
    case TEXT_OP_WAIT_FOR_EFFECTS:
        return TextOpWaitForEffects(memory, cpu);
    case TEXT_OP_WAIT_D0FC:
        return TextOpWaitD0FC(memory, cpu);
    case TEXT_OP_WAIT_FOR_FADE:
        return TextOpWaitForFade(memory, cpu);
    case TEXT_OP_CLEAR_D100:
        return TextOpClearD100(memory, cpu);
    case TEXT_OP_RAISE_0B62:
        return TextOpRaise0B62(memory, cpu);
    case TEXT_OP_WRITE_PPU:
        return TextOpWritePpu(memory, cpu);
    case TEXT_OP_ADD_VARIABLE:
        return TextOpAddVariable(memory, cpu);
    case TEXT_OP_PRINT_NAME:
        return TextOpPrintName(memory, cpu);
    case TEXT_OP_ADD_GOLD:
    case TEXT_OP_SUBTRACT_GOLD:
        return TextOpChangeGold(memory, cpu, handler);
    case TEXT_OP_COLOR_FADE_95:
    case TEXT_OP_COLOR_FADE_94:
    case TEXT_OP_COLOR_FADE_96:
        return TextOpColorFade(memory, cpu, handler);
    default:
        return TEXT_OPCODE_HANDOFF;
    }
}

/* Print delay: below 3 counts down and ends the step. */
static bool TextStepPrintDelay(const Lufia2Memory *memory, Lufia2CpuState *cpu,
                               Lufia2ExecutionResult *result) {
    LoadA8(cpu, Read8(memory, TEXT_PRINT_COUNTDOWN));          /* 9CB8 */
    if (!cpu->zero) {
        Compare8(cpu, A8(cpu), 0x03u);
        if (!cpu->carry) {
            DecrementA8(cpu);
            Write8(memory, TEXT_PRINT_COUNTDOWN, A8(cpu));
            result->pc = 0x809cc7u;
            return false;
        }
        TransferDirectToA(cpu);                                /* 9CC8 */
        Write8(memory, TEXT_PRINT_COUNTDOWN, A8(cpu));
    }
    return true;
}

/* $80:9CCD: save DB and P, then A8/X16 for the script loop. */
static void TextEnginePrologue(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    PushDataBank(memory, cpu);
    Push8(memory, cpu, PackStatus(cpu));
    SetAccumulatorWidth(cpu, 1);
    SetIndexWidth(cpu, 0);
    StoreZeroAbsolute8(memory, cpu, TEXT_UNK_125D, 0);
    StoreZeroAbsolute8(memory, cpu, TEXT_UNK_125E, 0);
}

/* $80:9D00: store the pointer and classify the next byte; returns the next PC. */
static uint32_t TextScriptHead(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->y);
    StoreZeroAbsolute8(memory, cpu, TEXT_UNK_0563, 0);
    TransferDirectToA(cpu);
    LoadAAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    And8(cpu, 0x01u);
    if (cpu->zero)
        return 0x809d2eu;
    LoadAAbsolute8(memory, cpu, 0x0000u, cpu->y); /* 9D0E */
    Compare8(cpu, A8(cpu), 0x10u);
    if (!cpu->carry) {
        TransferDirectToA(cpu); /* 9D31 */
        return 0x809d32u;
    }
    StoreAAbsolute8(memory, cpu, TEXT_GLYPH, 0);
    StoreZeroAbsolute8(memory, cpu, (TEXT_GLYPH + 1u), 0);
    Compare8(cpu, A8(cpu), 0x80u);
    return cpu->carry ? 0x809d22u : 0x80bce4u;
}

/* $80:9D35: script opcode times two indexes the handler table. */
static void TextOpcodeIndex(Lufia2CpuState *cpu) {
    SetAccumulatorWidth(cpu, 0);
    AslA16(cpu);
    TransferAToX(cpu);
    SetAccumulatorWidth(cpu, 1);
}

/* Select the script bank; resume a finished sub-script. */
static void TextStepEnterScript(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    for (;;) {
        LoadAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0); /* 9CD9 */
        PushAccumulator8(memory, cpu);
        PullDataBank(memory, cpu);
        LoadY16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_SCRIPT_POINTER, 0));
        LoadAAbsolute8(memory, cpu, TEXT_RETURN_BANK, 0);
        if (cpu->zero)
            break;
        {
            const uint32_t count = AbsoluteIndexedAddress(cpu, TEXT_RETURN_COUNT, 0);
            const uint8_t left = (uint8_t)(Read8(memory, count) - 1u);

            Write8(memory, count, left);
            SetNz8(cpu, left);
        }
        if (!cpu->zero)
            break;
        SetAccumulatorWidth(cpu, 0); /* 9CEB */
        LoadA16(cpu, Read16AbsoluteIndexed(memory, cpu, TEXT_RETURN_POINTER, 0));
        Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->accumulator);
        SetAccumulatorWidth(cpu, 1);
        LoadAAbsolute8(memory, cpu, TEXT_RETURN_BANK, 0);
        StoreAAbsolute8(memory, cpu, TEXT_SCRIPT_BANK, 0);
        StoreZeroAbsolute8(memory, cpu, TEXT_RETURN_BANK, 0);
    }
}

/* True when the window row upload after a printed glyph is still pending. */
static bool TextQueueRowPending(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, WRAM_WINDOW_MODE, 0); /* BCE4 */
    BitImmediate8(cpu, 0x02u);
    if (!cpu->zero)
        return false;
    LoadA8(cpu, 0x10u);
    TestBitsAbsolute8(memory, cpu, TEXT_WINDOW_STATE, 0);
    return !cpu->zero;
}

static void TextStepQueueRow(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    if (TextQueueRowPending(memory, cpu)) {
        SimulateJsrFrame(memory, cpu, 0xbcf4u); /* BCF2 */
        Lufia2TextQueueWindowRow(memory, cpu);
        SimulateRtsFrame(memory, cpu);
    }
}

/* True when the glyph sits inline and Y only steps past it. */
static bool TextGlyphInline(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0); /* BCF5 */
    And8(cpu, 0x10u);
    if (cpu->zero)
        return false;
    IncrementY16(cpu);
    return true;
}

static void TextStoreScriptPointer(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    Write16Absolute(memory, cpu, TEXT_SCRIPT_POINTER, cpu->y); /* BD02 */
}

/* Advance past the glyph and upload its tiles. */
static void TextStepAdvance(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    if (!TextGlyphInline(memory, cpu))
        Lufia2TextNextByte(memory, cpu, 0xbd01u);
    TextStoreScriptPointer(memory, cpu);
    TextGlyphUpload(memory, cpu, 0xbd07u);
}

/* Start the print delay; true when this glyph plays the typing sound. */
static bool TextTypingSoundDue(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    LoadAAbsolute8(memory, cpu, WRAM_WINDOW_MODE, 0); /* BD08 */
    BitImmediate8(cpu, 0x02u);
    if (!cpu->zero)
        return false;
    LoadAAbsolute8(memory, cpu, TEXT_PRINT_DELAY, 0);
    Write8(memory, TEXT_PRINT_COUNTDOWN, A8(cpu));
    LoadAAbsolute8(memory, cpu, TEXT_WINDOW_TILE_BASE, 0);
    Compare8(cpu, A8(cpu), 0x10u);
    if (cpu->zero)
        return false;
    LoadAAbsolute8(memory, cpu, TEXT_TYPING_SOUND, 0);
    if (cpu->zero)
        return false;
    LoadA8(cpu, (uint8_t)(Read8(memory, TEXT_TYPING_SOUND_PHASE) ^ 0x01u));
    Write8(memory, TEXT_TYPING_SOUND_PHASE, A8(cpu));
    if (cpu->zero)
        return false;
    LoadAAbsolute8(memory, cpu, TEXT_TYPING_SOUND, 0);
    return true;
}

static void TextStepTypingSound(const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    if (TextTypingSoundDue(memory, cpu)) {
        SimulateJslFrame(memory, cpu, 0x80u, 0xbd34u);
        Lufia2QueueDeferredSound(memory, cpu); /* $84:8766 */
        SimulateRtlFrame(memory, cpu);
    }
}

/* One glyph step; each entry runs to the next JSR, JSL or RTS. */
Lufia2ExecutionResult Lufia2TextPrintStep(const Lufia2Memory *memory,
                                          Lufia2CpuState *cpu, uint32_t entry) {
    if (cpu->program_bank != 0x80u || cpu->accumulator_is_8_bit != 1u ||
        cpu->index_is_8_bit || cpu->decimal)
        return ExecutionHandoff(cpu, entry);
    switch (entry) {
    case 0x80bce4u:
        if (TextQueueRowPending(memory, cpu))
            return ExecutionHandoff(cpu, 0x80bcf2u);
        /* fall through */
    case 0x80bcf5u:
        if (!TextGlyphInline(memory, cpu))
            return ExecutionHandoff(cpu, 0x80bcffu);
        /* fall through */
    case 0x80bd02u:
        TextStoreScriptPointer(memory, cpu);
        return ExecutionHandoff(cpu, 0x80bd05u);
    case 0x80bd3cu:
        TextSetupGlyphDma(memory, cpu);
        return ExecutionHandoff(cpu, 0x80bd6bu);
    case 0x80bd08u:
        return ExecutionHandoff(cpu, TextTypingSoundDue(memory, cpu) ? 0x80bd31u
                                                                     : 0x809db0u);
    default:
        return ExecutionHandoff(cpu, entry);
    }
}

/* Script loop steps; each entry runs to the next call, return or jump. */
Lufia2ExecutionResult Lufia2TextEngineLoopStep(const Lufia2Memory *memory,
                                               Lufia2CpuState *cpu, uint32_t entry) {
    if (cpu->program_bank != 0x80u || cpu->accumulator_is_8_bit != 1u || cpu->decimal ||
        (entry != 0x809cb8u && cpu->index_is_8_bit))
        return ExecutionHandoff(cpu, entry);
    switch (entry) {
    case 0x809cb8u: {
        Lufia2ExecutionResult result = ExecutionReturned(0u);
        if (!TextStepPrintDelay(memory, cpu, &result))
            return ExecutionHandoff(cpu, 0x809cc7u);
        TextEnginePrologue(memory, cpu);
        return ExecutionHandoff(cpu, 0x809cd9u);
    }
    case 0x809cd9u:
        TextStepEnterScript(memory, cpu);
        return ExecutionHandoff(cpu, 0x809d00u);
    case 0x809d00u:
        return ExecutionHandoff(cpu, TextScriptHead(memory, cpu));
    case 0x809d35u:
        TextOpcodeIndex(cpu);
        return ExecutionHandoff(cpu, 0x809d3bu);
    default:
        return ExecutionHandoff(cpu, entry);
    }
}

/* $80:9CB8 text step: plain characters native, the rest on LLE. */
static Lufia2ExecutionResult TextEngineRun(
    const Lufia2Memory *memory, Lufia2CpuState *cpu,
    Lufia2ExecutionResult result, Lufia2PushedChildCall child, void *context) {
    TextCommandServices services = {child, context, ExecutionReturned(0u)};
    unsigned opcodes;
    unsigned words = 0;
    bool reload;

    if (!TextStepPrintDelay(memory, cpu, &result))
        return result;
    TextEnginePrologue(memory, cpu);
    opcodes = 0;
    do {
        TextStepEnterScript(memory, cpu);
        reload = false;
        for (;;) {
            uint16_t handler;
            uint32_t handoff = 0x809d3bu;

            const uint32_t head = TextScriptHead(memory, cpu);
            if (head == 0x80bce4u)
                break;
            if (head == 0x809d22u) {
                if (words >= 4096u) {
                    result = ExecutionHandoff(cpu, 0x809d22u);
                    result.dispatches = words;
                    return result;
                }
                ++words;
                Lufia2TextNextByte(memory, cpu, 0x9d24u); /* 9D22 */
                cpu->carry = 1;
                Sbc8(cpu, 0x80u);
                ExchangeAccumulatorBytes(cpu);
                LoadA8(cpu, 0x02u);
                TextSubScript(memory, cpu);
                continue;
            }
            if (head == 0x809d2eu) {
                TextCloseWindow(memory, cpu, 0x9d30u); /* 9D2E */
                TransferDirectToA(cpu);                /* 9D31 */
            }
            Lufia2TextNextByte(memory, cpu, 0x9d34u); /* 9D32 */
            TextOpcodeIndex(cpu);
            handler = Read16Bank(memory, 0x80u, (uint16_t)(0xca14u + cpu->x));
            switch (TextScriptOpcode(memory, cpu, opcodes < 4096u ? handler : 0u,
                                     &handoff, &services)) {
            case TEXT_OPCODE_NEXT: /* 9D00 */
                ++opcodes;
                continue;
            case TEXT_OPCODE_RELOAD: /* 9CD9 */
                ++opcodes;
                reload = true;
                break;
            case TEXT_OPCODE_EXIT: /* 9DB0 */
                return TextEngineExit(memory, cpu, result);
            case TEXT_OPCODE_PRINT:
                break;
            case TEXT_OPCODE_CHILD_UNWOUND:
                return services.result;
            default: /* 9D3B */
                result = ExecutionHandoff(cpu, handoff);
                result.dispatches = handoff == 0x809d3bu ? opcodes : 0;
                return result;
            }
            break;
        }
    } while (reload);
    TextStepQueueRow(memory, cpu);
    TextStepAdvance(memory, cpu);
    TextStepTypingSound(memory, cpu);
    return TextEngineExit(memory, cpu, result);
}

Lufia2ExecutionResult Lufia2TextEngineStepBodyWithServices(const Lufia2Memory *memory,
                                                           Lufia2CpuState *cpu,
                                                           Lufia2ExecutionResult result,
                                                           Lufia2PushedChildCall child,
                                                           void *context) {
    return TextEngineRun(memory, cpu, result, child, context);
}

Lufia2ExecutionResult Lufia2TextEngineStepBody(
    const Lufia2Memory *memory, Lufia2CpuState *cpu,
    Lufia2ExecutionResult result) {
    return TextEngineRun(memory, cpu, result, NULL, NULL);
}

/* $80:C11C: clear bit 0 of the actor flags $0622-$0649. */
void Lufia2TextReleaseActors(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu, uint16_t return_address) {
    SimulateJsrFrame(memory, cpu, return_address);
    Push8(memory, cpu, PackStatus(cpu));                       /* C11C */
    SetIndexWidth(cpu, 1);
    cpu->x = 0x27u;
    do {
        LoadAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
        And8(cpu, 0xfeu);
        StoreAAbsolute8(memory, cpu, WRAM_ACTOR_STATE, cpu->x);
        cpu->x = (uint8_t)(cpu->x - 1u);
        SetNz8(cpu, (uint8_t)cpu->x);
    } while (!cpu->negative);
    UnpackStatus(cpu, Pull8(memory, cpu));
    SimulateRtsFrame(memory, cpu);
}

/* $80:9C80: text box waits for its timer or the A/X buttons. */
Lufia2ExecutionResult Lufia2TextPromptTickWithServices(const Lufia2Memory *memory,
                                                       Lufia2CpuState *cpu,
                                                       Lufia2ExecutionResult result,
                                                       Lufia2PushedChildCall child,
                                                       void *context) {
    LoadAAbsolute8(memory, cpu, TEXT_PROMPT_TIMER, 0); /* 9C80 */
    if (!cpu->zero) {
        const uint32_t timer = AbsoluteIndexedAddress(cpu, TEXT_PROMPT_ELAPSED, 0);
        const uint8_t count = (uint8_t)(Read8(memory, timer) + 1u);

        Write8(memory, timer, count);
        SetNz8(cpu, count);
        Compare8(cpu, A8(cpu), Read8(memory, timer));
        if (cpu->carry)
            return result;
    } else {
        if (!TextButtonPressed(memory, cpu, 0x9c93u, JOY_LOW_A | JOY_LOW_L,
                               JOYPAD_LOW_BYTE))
            return result;
    }
    LoadA8(cpu, 0x08u); /* 9C96 */
    TestBitsAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    if (!cpu->zero) {
        StoreZeroAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
        TextCloseWindow(memory, cpu, 0x9ca2u);
        Lufia2TextReleaseActors(memory, cpu, 0x9ca5u);
        return result;
    }
    LoadAAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0); /* 9CA8 */
    And8(cpu, 0xfdu);
    StoreAAbsolute8(memory, cpu, WRAM_TEXT_STATE, 0);
    return Lufia2TextEngineStepBodyWithServices(memory, cpu, result, child, context);
}

Lufia2ExecutionResult Lufia2TextPromptTick(const Lufia2Memory *memory,
                                           Lufia2CpuState *cpu,
                                           Lufia2ExecutionResult result) {
    return Lufia2TextPromptTickWithServices(memory, cpu, result, NULL, NULL);
}

/* $80:9CB8: text engine step, JSL entry. */
Lufia2ExecutionResult Lufia2TextEngineStep(
    const Lufia2Memory *memory,
    Lufia2CpuState *cpu) {
    if (!cpu->accumulator_is_8_bit)
        return ExecutionHandoff(cpu, 0x809cb8u);
    return Lufia2TextEngineStepBody(memory, cpu, ExecutionReturned(0x809db2u));
}

Lufia2ExecutionResult Lufia2TextEngineStepWithServices(
    const Lufia2Memory *memory, Lufia2CpuState *cpu,
    Lufia2PushedChildCall child, void *context) {
    if (!cpu->accumulator_is_8_bit)
        return ExecutionHandoff(cpu, 0x809cb8u);
    return TextEngineRun(memory, cpu, ExecutionReturned(0x809db2u), child, context);
}

Lufia2ExecutionResult Lufia2TextDrawSceneGlyph(
    const Lufia2Memory *memory, Lufia2CpuState *cpu) {
    if (cpu->program_bank != 0x80u || !cpu->accumulator_is_8_bit ||
        cpu->direct_page)
        return ExecutionHandoff(cpu, 0x80c7c2u);
    TextDrawGlyph(memory, cpu);
    return ExecutionReturned(0x80c814u);
}
