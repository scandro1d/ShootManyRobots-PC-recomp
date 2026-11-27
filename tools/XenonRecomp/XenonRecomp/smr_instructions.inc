// Shoot Many Robots port: instructions upstream XenonRecomp does not implement.
// This file is #included inside the instruction switch in recompiler.cpp, so it
// has access to the same helper lambdas (r, f, v, cr, ctr, xer, temp, vTemp, ea ...).
//
// Conventions inherited from upstream:
//  * Vector registers hold the 16 bytes fully reversed (host little-endian), so
//    element i on the host is element (N-1-i) in PowerPC order. Element-wise
//    operations need no adjustment; anything that mixes lanes does.
//  * Pack instructions: PowerPC puts vA in the high half, vB in the low half; on
//    the host that is pack(vB, vA).
//  * Every `.` (Rc=1) form must update cr0 (integer) or cr6 (vector).

// ------------------------------------------------------------ update-form loads
#define SMR_LOAD_U(KIND, EXPR)                                                                              \
    println("\t{} = {} + {}.u32;", ea(), int32_t(insn.operands[1]), r(insn.operands[2]));                   \
    EXPR;                                                                                                   \
    println("\t{}.u32 = {};", r(insn.operands[2]), ea());

#define SMR_LOAD_UX(EXPR)                                                                                   \
    println("\t{} = {}.u32 + {}.u32;", ea(), r(insn.operands[1]), r(insn.operands[2]));                     \
    EXPR;                                                                                                   \
    println("\t{}.u32 = {};", r(insn.operands[1]), ea());

case PPC_INST_LHZU:
    SMR_LOAD_U(, println("\t{}.u64 = PPC_LOAD_U16({});", r(insn.operands[0]), ea()))
    break;

case PPC_INST_LHAU:
    SMR_LOAD_U(, println("\t{}.s64 = int16_t(PPC_LOAD_U16({}));", r(insn.operands[0]), ea()))
    break;

case PPC_INST_LFSU:
    printSetFlushMode(false);
    SMR_LOAD_U(, (println("\t{}.u32 = PPC_LOAD_U32({});", temp(), ea()), println("\t{}.f64 = double({}.f32);", f(insn.operands[0]), temp())))
    break;

case PPC_INST_LFDU:
    printSetFlushMode(false);
    SMR_LOAD_U(, println("\t{}.u64 = PPC_LOAD_U64({});", f(insn.operands[0]), ea()))
    break;

case PPC_INST_LHZUX:
    SMR_LOAD_UX(println("\t{}.u64 = PPC_LOAD_U16({});", r(insn.operands[0]), ea()))
    break;

case PPC_INST_LBZUX:
    SMR_LOAD_UX(println("\t{}.u64 = PPC_LOAD_U8({});", r(insn.operands[0]), ea()))
    break;

case PPC_INST_LWZUX:
    SMR_LOAD_UX(println("\t{}.u64 = PPC_LOAD_U32({});", r(insn.operands[0]), ea()))
    break;

case PPC_INST_LDUX:
    SMR_LOAD_UX(println("\t{}.u64 = PPC_LOAD_U64({});", r(insn.operands[0]), ea()))
    break;

case PPC_INST_LFSUX:
    printSetFlushMode(false);
    SMR_LOAD_UX((println("\t{}.u32 = PPC_LOAD_U32({});", temp(), ea()), println("\t{}.f64 = double({}.f32);", f(insn.operands[0]), temp())))
    break;

case PPC_INST_LFDUX:
    printSetFlushMode(false);
    SMR_LOAD_UX(println("\t{}.u64 = PPC_LOAD_U64({});", f(insn.operands[0]), ea()))
    break;

case PPC_INST_LHBRX:
    print("\t{}.u64 = __builtin_bswap16(PPC_LOAD_U16(", r(insn.operands[0]));
    if (insn.operands[1] != 0)
        print("{}.u32 + ", r(insn.operands[1]));
    println("{}.u32));", r(insn.operands[2]));
    break;

case PPC_INST_LVEHX:
    // Like upstream lvewx: load the whole aligned quadword (the other lanes are undefined anyway).
    print("\tsimde_mm_store_si128((simde__m128i*){}.u8, simde_mm_shuffle_epi8(simde_mm_load_si128((simde__m128i*)(base + ((", v(insn.operands[0]));
    if (insn.operands[1] != 0)
        print("{}.u32 + ", r(insn.operands[1]));
    println("{}.u32) & ~0xF))), simde_mm_load_si128((simde__m128i*)VectorMaskL)));", r(insn.operands[2]));
    break;

// ----------------------------------------------------------- update-form stores
case PPC_INST_STHU:
    println("\t{} = {} + {}.u32;", ea(), int32_t(insn.operands[1]), r(insn.operands[2]));
    println("\tPPC_STORE_U16({}, {}.u16);", ea(), r(insn.operands[0]));
    println("\t{}.u32 = {};", r(insn.operands[2]), ea());
    break;

case PPC_INST_STFSU:
    printSetFlushMode(false);
    println("\t{} = {} + {}.u32;", ea(), int32_t(insn.operands[1]), r(insn.operands[2]));
    println("\t{}.f32 = float({}.f64);", temp(), f(insn.operands[0]));
    println("\tPPC_STORE_U32({}, {}.u32);", ea(), temp());
    println("\t{}.u32 = {};", r(insn.operands[2]), ea());
    break;

case PPC_INST_STFDU:
    printSetFlushMode(false);
    println("\t{} = {} + {}.u32;", ea(), int32_t(insn.operands[1]), r(insn.operands[2]));
    println("\tPPC_STORE_U64({}, {}.u64);", ea(), f(insn.operands[0]));
    println("\t{}.u32 = {};", r(insn.operands[2]), ea());
    break;

case PPC_INST_STHUX:
    println("\t{} = {}.u32 + {}.u32;", ea(), r(insn.operands[1]), r(insn.operands[2]));
    println("\tPPC_STORE_U16({}, {}.u16);", ea(), r(insn.operands[0]));
    println("\t{}.u32 = {};", r(insn.operands[1]), ea());
    break;

case PPC_INST_STBUX:
    println("\t{} = {}.u32 + {}.u32;", ea(), r(insn.operands[1]), r(insn.operands[2]));
    println("\tPPC_STORE_U8({}, {}.u8);", ea(), r(insn.operands[0]));
    println("\t{}.u32 = {};", r(insn.operands[1]), ea());
    break;

case PPC_INST_STDUX:
    println("\t{} = {}.u32 + {}.u32;", ea(), r(insn.operands[1]), r(insn.operands[2]));
    println("\tPPC_STORE_U64({}, {}.u64);", ea(), r(insn.operands[0]));
    println("\t{}.u32 = {};", r(insn.operands[1]), ea());
    break;

case PPC_INST_STFSUX:
    printSetFlushMode(false);
    println("\t{} = {}.u32 + {}.u32;", ea(), r(insn.operands[1]), r(insn.operands[2]));
    println("\t{}.f32 = float({}.f64);", temp(), f(insn.operands[0]));
    println("\tPPC_STORE_U32({}, {}.u32);", ea(), temp());
    println("\t{}.u32 = {};", r(insn.operands[1]), ea());
    break;

#undef SMR_LOAD_U
#undef SMR_LOAD_UX

// ------------------------------------------------------------------- integer
case PPC_INST_EQV:
    println("\t{}.u64 = ~({}.u64 ^ {}.u64);", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[2]));
    if (strchr(insn.opcode->name, '.'))
        println("\t{}.compare<int32_t>({}.s32, 0, {});", cr(0), r(insn.operands[0]), xer());
    break;

case PPC_INST_ADDC:
    println("\t{}.ca = {}.u32 + {}.u32 < {}.u32;", xer(), r(insn.operands[1]), r(insn.operands[2]), r(insn.operands[1]));
    println("\t{}.u64 = {}.u64 + {}.u64;", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[2]));
    if (strchr(insn.opcode->name, '.'))
        println("\t{}.compare<int32_t>({}.s32, 0, {});", cr(0), r(insn.operands[0]), xer());
    break;

case PPC_INST_ADDME:
    // rD = rA + CA - 1; carry out unless rA == 0 and CA == 0 (32-bit mode).
    println("\t{}.u8 = ({}.u32 != 0) | {}.ca;", temp(), r(insn.operands[1]), xer());
    println("\t{}.s64 = {}.s64 + {}.ca - 1;", r(insn.operands[0]), r(insn.operands[1]), xer());
    println("\t{}.ca = {}.u8;", xer(), temp());
    if (strchr(insn.opcode->name, '.'))
        println("\t{}.compare<int32_t>({}.s32, 0, {});", cr(0), r(insn.operands[0]), xer());
    break;

case PPC_INST_SUBFZE:
    // rD = ~rA + CA; carry out only when rA == 0 and CA == 1 (32-bit mode).
    println("\t{}.u8 = ({}.u32 == 0) & {}.ca;", temp(), r(insn.operands[1]), xer());
    println("\t{}.u64 = ~{}.u64 + {}.ca;", r(insn.operands[0]), r(insn.operands[1]), xer());
    println("\t{}.ca = {}.u8;", xer(), temp());
    if (strchr(insn.opcode->name, '.'))
        println("\t{}.compare<int32_t>({}.s32, 0, {});", cr(0), r(insn.operands[0]), xer());
    break;

case PPC_INST_MULHD:
    println("\t{}.s64 = int64_t((__int128({}.s64) * __int128({}.s64)) >> 64);", r(insn.operands[0]), r(insn.operands[1]), r(insn.operands[2]));
    if (strchr(insn.opcode->name, '.'))
        println("\t{}.compare<int64_t>({}.s64, 0, {});", cr(0), r(insn.operands[0]), xer());
    break;

case PPC_INST_FRSQRTE:
    printSetFlushMode(false);
    println("\t{}.f64 = 1.0 / sqrt({}.f64);", f(insn.operands[0]), f(insn.operands[1]));
    break;

// --------------------------------------------------------- condition register
case PPC_INST_CROR:
case PPC_INST_CRORC:
{
    constexpr std::string_view fields[] = { "lt", "gt", "eq", "so" };
    auto bit = [&](uint32_t b) { return fmt::format("{}.{}", cr(b / 4), fields[b % 4]); };
    if (id == PPC_INST_CROR)
        println("\t{} = {} | {};", bit(insn.operands[0]), bit(insn.operands[1]), bit(insn.operands[2]));
    else
        println("\t{} = {} | !{};", bit(insn.operands[0]), bit(insn.operands[1]), bit(insn.operands[2]));
    break;
}

// ------------------------------------------------------------------- branches
case PPC_INST_BDZF:
case PPC_INST_BDNZT:
{
    constexpr std::string_view fields[] = { "lt", "gt", "eq", "so" };
    const uint32_t bi = insn.operands[0];
    println("\t--{}.u64;", ctr());
    if (id == PPC_INST_BDZF)
        println("\tif ({}.u32 == 0 && !{}.{}) goto loc_{:X};", ctr(), cr(bi / 4), fields[bi % 4], insn.operands[1]);
    else
        println("\tif ({}.u32 != 0 && {}.{}) goto loc_{:X};", ctr(), cr(bi / 4), fields[bi % 4], insn.operands[1]);
    break;
}

// --------------------------------------------------------- vector: integer
#define SMR_V2(OP, LANE)                                                                                    \
    println("\tsimde_mm_store_si128((simde__m128i*){}." LANE ", " OP "(simde_mm_load_si128((simde__m128i*){}." LANE "), simde_mm_load_si128((simde__m128i*){}." LANE ")));", \
        v(insn.operands[0]), v(insn.operands[1]), v(insn.operands[2]))

case PPC_INST_VADDSBS:
    SMR_V2("simde_mm_adds_epi8", "s8");
    break;

case PPC_INST_VSUBSHS:
    SMR_V2("simde_mm_subs_epi16", "s16");
    break;

case PPC_INST_VSUBUBM:
    SMR_V2("simde_mm_sub_epi8", "u8");
    break;

case PPC_INST_VMAXSH:
    SMR_V2("simde_mm_max_epi16", "s16");
    break;

case PPC_INST_VMINSH:
    SMR_V2("simde_mm_min_epi16", "s16");
    break;

case PPC_INST_VAVGUH:
    SMR_V2("simde_mm_avg_epu16", "u16");
    break;

case PPC_INST_VADDSWS:
    for (size_t i = 0; i < 4; i++)
    {
        println("\t{}.s64 = int64_t({}.s32[{}]) + int64_t({}.s32[{}]);", temp(), v(insn.operands[1]), i, v(insn.operands[2]), i);
        println("\t{}.s32[{}] = {}.s64 > INT_MAX ? INT_MAX : {}.s64 < INT_MIN ? INT_MIN : {}.s64;", v(insn.operands[0]), i, temp(), temp(), temp());
    }
    break;

case PPC_INST_VSUBUWS:
    for (size_t i = 0; i < 4; i++)
        println("\t{}.u32[{}] = {}.u32[{}] > {}.u32[{}] ? {}.u32[{}] - {}.u32[{}] : 0;", v(insn.operands[0]), i,
            v(insn.operands[1]), i, v(insn.operands[2]), i, v(insn.operands[1]), i, v(insn.operands[2]), i);
    break;

// Per-lane shifts/rotates: lane i of vB holds the shift for lane i of vA (same order on host).
case PPC_INST_VSLH:
    for (size_t i = 0; i < 8; i++)
        println("\t{}.u16[{}] = {}.u16[{}] << ({}.u16[{}] & 0xF);", v(insn.operands[0]), i, v(insn.operands[1]), i, v(insn.operands[2]), i);
    break;

case PPC_INST_VSRH:
    for (size_t i = 0; i < 8; i++)
        println("\t{}.u16[{}] = {}.u16[{}] >> ({}.u16[{}] & 0xF);", v(insn.operands[0]), i, v(insn.operands[1]), i, v(insn.operands[2]), i);
    break;

case PPC_INST_VSRAH:
    for (size_t i = 0; i < 8; i++)
        println("\t{}.s16[{}] = {}.s16[{}] >> ({}.u16[{}] & 0xF);", v(insn.operands[0]), i, v(insn.operands[1]), i, v(insn.operands[2]), i);
    break;

case PPC_INST_VRLH:
    for (size_t i = 0; i < 8; i++)
    {
        println("\t{}.u32 = {}.u16[{}] & 0xF;", temp(), v(insn.operands[2]), i);
        println("\t{}.u16[{}] = uint16_t(({}.u16[{}] << {}.u32) | ({}.u16[{}] >> ((16 - {}.u32) & 0xF)));",
            v(insn.operands[0]), i, v(insn.operands[1]), i, temp(), v(insn.operands[1]), i, temp());
    }
    break;

case PPC_INST_VSRAB:
    for (size_t i = 0; i < 16; i++)
        println("\t{}.s8[{}] = {}.s8[{}] >> ({}.u8[{}] & 0x7);", v(insn.operands[0]), i, v(insn.operands[1]), i, v(insn.operands[2]), i);
    break;

case PPC_INST_VSPLTISH:
{
    const int32_t simm = int32_t(insn.operands[1] << 27) >> 27;
    println("\tsimde_mm_store_si128((simde__m128i*){}.u16, simde_mm_set1_epi16(short({})));", v(insn.operands[0]), simm);
    break;
}

case PPC_INST_VSLO:
case PPC_INST_VSLO128:
    // Shift left by octets; the count lives in bits 121:124 of vB = PowerPC byte 15 = host byte 0.
    // A PowerPC left shift moves bytes toward byte 0, i.e. toward higher indices on the host.
    println("\t{}.u32 = ({}.u8[0] >> 3) & 0xF;", temp(), v(insn.operands[2]));
    println("\tsimde_mm_store_si128((simde__m128i*){}.u8, simde_mm_load_si128((simde__m128i*){}.u8));", vTemp(), v(insn.operands[1]));
    println("\tfor (int i = 0; i < 16; i++) {}.u8[i] = i >= int({}.u32) ? {}.u8[i - {}.u32] : 0;", v(insn.operands[0]), temp(), vTemp(), temp());
    break;

case PPC_INST_VNOR128:
    println("\tsimde_mm_store_si128((simde__m128i*){}.u8, simde_mm_xor_si128(simde_mm_or_si128(simde_mm_load_si128((simde__m128i*){}.u8), simde_mm_load_si128((simde__m128i*){}.u8)), simde_mm_set1_epi32(-1)));",
        v(insn.operands[0]), v(insn.operands[1]), v(insn.operands[2]));
    break;

case PPC_INST_VSEL128:
    // vsel128 vD, vA, vB, vD: the mask is the destination register (operand 3).
    println("\tsimde_mm_store_si128((simde__m128i*){}.u8, simde_mm_or_si128(simde_mm_andnot_si128(simde_mm_load_si128((simde__m128i*){}.u8), simde_mm_load_si128((simde__m128i*){}.u8)), simde_mm_and_si128(simde_mm_load_si128((simde__m128i*){}.u8), simde_mm_load_si128((simde__m128i*){}.u8))));",
        v(insn.operands[0]), v(insn.operands[3]), v(insn.operands[1]), v(insn.operands[3]), v(insn.operands[2]));
    break;

// ------------------------------------------------------------ vector: packs
case PPC_INST_VPKSWSS:
case PPC_INST_VPKSWSS128:
    println("\tsimde_mm_store_si128((simde__m128i*){}.s16, simde_mm_packs_epi32(simde_mm_load_si128((simde__m128i*){}.s32), simde_mm_load_si128((simde__m128i*){}.s32)));",
        v(insn.operands[0]), v(insn.operands[2]), v(insn.operands[1]));
    break;

case PPC_INST_VPKSHSS:
case PPC_INST_VPKSHSS128:
    println("\tsimde_mm_store_si128((simde__m128i*){}.s8, simde_mm_packs_epi16(simde_mm_load_si128((simde__m128i*){}.s16), simde_mm_load_si128((simde__m128i*){}.s16)));",
        v(insn.operands[0]), v(insn.operands[2]), v(insn.operands[1]));
    break;

case PPC_INST_VPKSWUS:
case PPC_INST_VPKSWUS128:
    println("\tsimde_mm_store_si128((simde__m128i*){}.u16, simde_mm_packus_epi32(simde_mm_load_si128((simde__m128i*){}.s32), simde_mm_load_si128((simde__m128i*){}.s32)));",
        v(insn.operands[0]), v(insn.operands[2]), v(insn.operands[1]));
    break;

case PPC_INST_VPKUHUS:
case PPC_INST_VPKUHUS128:
    // Unsigned source: clamp to 0xFF first, since packus treats its input as signed.
    println("\tsimde_mm_store_si128((simde__m128i*){}.u8, simde_mm_packus_epi16(simde_mm_min_epu16(simde_mm_load_si128((simde__m128i*){}.u16), simde_mm_set1_epi16(0xFF)), simde_mm_min_epu16(simde_mm_load_si128((simde__m128i*){}.u16), simde_mm_set1_epi16(0xFF))));",
        v(insn.operands[0]), v(insn.operands[2]), v(insn.operands[1]));
    break;

case PPC_INST_VPKUWUS:
case PPC_INST_VPKUWUS128:
    println("\tsimde_mm_store_si128((simde__m128i*){}.u16, simde_mm_packus_epi32(simde_mm_min_epu32(simde_mm_load_si128((simde__m128i*){}.u32), simde_mm_set1_epi32(0xFFFF)), simde_mm_min_epu32(simde_mm_load_si128((simde__m128i*){}.u32), simde_mm_set1_epi32(0xFFFF))));",
        v(insn.operands[0]), v(insn.operands[2]), v(insn.operands[1]));
    break;

// ------------------------------------------------------ vector: conversions
case PPC_INST_VCTUXS:
case PPC_INST_VCFPUXWS128:
    // float -> uint32 with saturation, scaled by 2^UIMM; NaN -> 0.
    printSetFlushMode(true);
    for (size_t i = 0; i < 4; i++)
    {
        println("\t{}.f64 = double({}.f32[{}]) * {}.0;", temp(), v(insn.operands[1]), i, 1u << insn.operands[2]);
        println("\t{}.u32[{}] = !({}.f64 > 0.0) ? 0u : {}.f64 >= 4294967295.0 ? 0xFFFFFFFFu : uint32_t({}.f64);",
            v(insn.operands[0]), i, temp(), temp(), temp());
    }
    break;

// --------------------------------------------------------- vector: compares
#define SMR_VCMP(OP, LANE)                                                                                  \
    SMR_V2(OP, LANE);                                                                                       \
    if (strchr(insn.opcode->name, '.'))                                                                     \
        println("\t{}.setFromMask(simde_mm_load_si128((simde__m128i*){}.u8), 0xFFFF);", cr(6), v(insn.operands[0]));

case PPC_INST_VCMPEQUH:
    SMR_VCMP("simde_mm_cmpeq_epi16", "u16")
    break;

case PPC_INST_VCMPGTSH:
    SMR_VCMP("simde_mm_cmpgt_epi16", "s16")
    break;

case PPC_INST_VCMPGTSW:
    SMR_VCMP("simde_mm_cmpgt_epi32", "s32")
    break;

case PPC_INST_VCMPGTUW:
    SMR_VCMP("simde_mm_cmpgt_epu32_", "u32")
    break;

#undef SMR_VCMP
#undef SMR_V2
