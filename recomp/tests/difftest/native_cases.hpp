// qilin_game_difftest --natives: the routines that have a native fast path (native_math.hpp and its
// neighbours), each run many times on the inputs that decide between the fast path and the lifted
// original: ordinary matrices and vectors, zeros, values at the edges of what a single holds,
// infinities and NaNs, results that vanish, arguments that overlap in every way, and unaligned
// ones. Every register and every byte must be the interpreter's. --time measures them instead.
#pragma once

#include <cstdint>
#include <string_view>

namespace qilin::difftest {

// An argument: a pointer to so many bytes of floats the routine reads (R) or writes (W), of 16-bit
// integers (H), a count from 2 to 24 (N; the arrays before it are sized for that) or a float in the
// next FPR (F).
struct NativeArg {
    char kind;
    uint16_t bytes = 0;
};
struct NativeCase {
    uint32_t address;  // GM4E01
    std::string_view name;
    NativeArg args[6] = {};
};
inline constexpr uint16_t kVec = 12, kMtx = 48, kMtx33 = 36, kMtx44 = 64, kQuat = 16;
inline constexpr NativeCase kNativeCases[] = {
    {0x800A9714u, "PSMTXIdentity", {{'W', kMtx}}},
    {0x800A9740u, "PSMTXCopy", {{'R', kMtx}, {'W', kMtx}}},
    {0x800A9774u, "PSMTXConcat", {{'R', kMtx}, {'R', kMtx}, {'W', kMtx}}},
    {0x800A9840u, "PSMTXTranspose", {{'R', kMtx}, {'W', kMtx}}},
    {0x800A9890u, "PSMTXInverse", {{'R', kMtx}, {'W', kMtx}}},
    {0x800A9BC8u, "PSMTXTrans", {{'W', kMtx}, {'F'}, {'F'}, {'F'}}},
    {0x800A9BFCu, "PSMTXTransApply", {{'R', kMtx}, {'W', kMtx}, {'F'}, {'F'}, {'F'}}},
    {0x800A9C48u, "PSMTXScale", {{'W', kMtx}, {'F'}, {'F'}, {'F'}}},
    {0x800A9C70u, "PSMTXScaleApply", {{'R', kMtx}, {'W', kMtx}, {'F'}, {'F'}, {'F'}}},
    {0x800A9CC8u, "PSMTXQuat", {{'W', kMtx}, {'R', kQuat}}},
    {0x800AA04Cu, "PSMTXMultVec", {{'R', kMtx}, {'R', kVec}, {'W', kVec}}},
    {0x800AA0A0u, "PSMTXMultVecSR", {{'R', kMtx}, {'R', kVec}, {'W', kVec}}},
    {0x800AA0F4u, "PSMTXMultVecArraySR", {{'R', kMtx}, {'R', kVec * 24}, {'W', kVec * 24}, {'N'}}},
    {0x800AA380u, "PSMTX44MultVec", {{'R', kMtx44}, {'R', kVec}, {'W', kVec}}},
    {0x800AA3F8u, "PSVECAdd", {{'R', kVec}, {'R', kVec}, {'W', kVec}}},
    {0x800AA41Cu, "PSVECSubtract", {{'R', kVec}, {'R', kVec}, {'W', kVec}}},
    {0x800AA440u, "PSVECScale", {{'R', kVec}, {'W', kVec}, {'F'}}},
    {0x800AA45Cu, "PSVECNormalize", {{'R', kVec}, {'W', kVec}}},
    {0x800AA4A0u, "PSVECMag", {{'R', kVec}}},
    {0x800AA4E4u, "PSVECDotProduct", {{'R', kVec}, {'R', kVec}}},
    {0x800AA504u, "PSVECCrossProduct", {{'R', kVec}, {'R', kVec}, {'W', kVec}}},
    {0x800AA540u, "PSVECDistance", {{'R', kVec}, {'R', kVec}}},
    {0x800AA594u, "PSQUATMultiply", {{'R', kQuat}, {'R', kQuat}, {'W', kQuat}}},
    {0x800AA5F0u, "PSQUATScale", {{'R', kQuat}, {'W', kQuat}, {'F'}}},
    {0x800AA60Cu, "PSQUATDotProduct", {{'R', kQuat}, {'R', kQuat}}},
    {0x8004F1ACu, "J3DPSCalcInverseTranspose", {{'R', kMtx}, {'W', kMtx33}}},
    {0x8004F76Cu, "J3DMtxProjConcat", {{'R', kMtx}, {'R', kMtx44}, {'W', kMtx}}},
    {0x8004F890u, "J3DPSMtxArrayConcat", {{'R', kMtx}, {'R', kMtx * 24}, {'W', kMtx * 24}, {'N'}}},
    {0x8008F938u, "JASCalc::imixcopy", {{'R', 48}, {'R', 48}, {'W', 96}, {'N'}}},
    // (game.cpp makes these their structures)
    {0x8005B564u, "J3DDeformer::deform_VtxPosF32", {}},
    {0x8005A8CCu, "J3DGetKeyFrameInterpolation<s>", {}},
    {0x8017DDD4u, "CrsData::GroundC::checkPosition", {}},
    {0x8017DA80u, "CrsData::GridC::searchGround", {}},
    {0x80182FA4u, "ExModel::setCurrentViewNo", {}},
    // (a matrix, then numbers; what goes down the pipe is compared too)
    {0x80076EB8u, "J3DDifferedTexMtx::loadExecute", {}},
    {0x80053478u, "J3DMaterial::calcCurrentMtx", {}},
    {0x80050ED0u, "J3DShape::loadPreDrawSetting", {}},
    {0x800C21ACu, "GXLoadTexMtxImm", {{'R', kMtx}}},
    {0x800C2128u, "GXLoadNrmMtxImm", {{'R', kMtx}}},
    {0x80067AE8u, "J3DFifoLoadNrmMtxImm", {{'R', kMtx}}},
    {0x80067B58u, "J3DFifoLoadNrmMtxImm3x3", {{'R', kMtx33}}},
    {0x80067BC8u, "J3DFifoLoadNrmMtxToTexMtx", {{'R', kMtx}}},
    {0x80067C64u, "J3DFifoLoadNrmMtxToTexMtx3x3", {{'R', kMtx33}}},
    // (a matrix or a register's number, then numbers or a colour; the display list is one of the test's)
    {0x80054080u, "J3DGDLoadTexMtxImm", {{'R', kMtx}}},
    {0x800546A4u, "J3DGDLoadPostTexMtxImm", {{'R', kMtx}}},
    {0x80067338u, "J3DGDSetTevColorS10", {}},
    {0x800671C8u, "J3DGDSetTevKColor", {}},
    {0x800662D8u, "J3DGDSetTexLookupMode", {}},
    {0x80012210u, "JKRDvdRipper decompSZS_subroutine", {}},
    {0x8000AF04u, "JKRAram decompSZS_subroutine", {}},
};

}  // namespace qilin::difftest
