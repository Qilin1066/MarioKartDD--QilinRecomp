// The library routines with a native fast path that are the same bytes in every build
// (builds.hpp's NativeRoutine). The ones that name an address of their build are in builds.cpp.

#include "builds.hpp"

namespace qilin {
namespace {

constexpr const char* kMath = "qilin/rt/native_math.hpp";
constexpr const char* kJSystem = "qilin/rt/native_jsystem.hpp";
constexpr const char* kLists = "qilin/rt/native_lists.hpp";

constexpr NativeRoutine kNatives[] = {
    // PSMTXCopy, PSMTXInverse, PSMTXMultVec, PSMTXMultVecSR
    {0x34, "16a1071dcfbc5fc2775a7b929ee6903ac5ab4d946af9119d57f5c8b823f41df1", "try_native_mtx_copy<>", kMath},
    {0xF8, "619aff730415a57f4337d133f8eb8710461266610bfe500ab12dfa9660c5d20c", "try_native_mtx_inverse<>", kMath},
    {0x54, "0e86b49668bd9172bfd1256aa2842a4326032efab48cb6b8df58523a63992e78", "try_native_mtx_mult_vec<>", kMath},
    {0x54, "831561b9c18bf5233f08767cec93407f1c3816f570908000c04ab6be57d3f780", "try_native_mtx_mult_vec_sr<>", kMath},
    // PSMTXScaleApply, PSMTXTransApply
    {0x58, "a80e661ad837f24fd73ee2aed9890c8bd1d5b8c8236c53c33d4a636a0065c453", "try_native_mtx_scale_apply<>", kMath},
    {0x4C, "282352ff267e0d5e83043d89188bc46363fe127380a6eb5414487ff0da6072f7", "try_native_mtx_trans_apply<>", kMath},
    // PSVECCrossProduct
    {0x3C, "5628e2b0f92b5abb682884c6b2ca18d2286f3036053e283dbc44550998ee11a4", "try_native_vec_cross<>", kMath},
    // J3DPSCalcInverseTranspose
    {0xC8, "717a735041ffa95cd45fbc6f6b55bd4736b273e31418810c19258b31553dd8f5", "try_native_inverse_transpose<>", kMath},
    // J3DDeformer::deform_VtxPosF32, J3DGetKeyFrameInterpolation<s>, JASCalc::imixcopy
    {0x160, "3c76b6a62f335228182499bd576da20f9dd18ef26857205cf200eee4d0b76059", "try_native_deform_positions<>", kJSystem},
    {0x238, "4c4666459b3340ad3bbc0407d140599c94b22c0869cffebcd4acab555a24a0e7", "try_native_key_frame_s16<>", kJSystem},
    {0x110, "ab802a74d65c754ff0c751f58d51d16774004bd9effc1730bfa3c4b0b6707d3e", "try_native_interleave", kJSystem},
    // GXLoadTexMtxImm, GXLoadNrmMtxImm
    {0xB4, "e95c945ade5e22f9a4c07c5cf446df38f2f86fe56bf811b6f911ed238ba8a455", "try_native_load_tex_mtx<>", kLists},
    {0x50, "500c8bd32c56d620bbcd397a8f1f16108d323e63203ae8dbeff87df377410273", "try_native_load_nrm_mtx<>", kLists},
    // J3DFifoLoadNrmMtxImm and 3x3, J3DFifoLoadNrmMtxToTexMtx and 3x3
    {0x70, "db3c8db049636f21b6d1a76918cadb67f7ecd6d2b61ef79e5c4c5b03061a3a92", "try_native_fifo_nrm_mtx", kLists},
    {0x70, "beaf1c3e13dafe37f3ec3728c154a9112d679edb25254c7dd40623e0dfab3d13", "try_native_fifo_nrm_mtx33", kLists},
    {0x9C, "45af72240550adbad65cb05dd4104d841f3a19ee45b021a120f7b01a2d32ea8d", "try_native_fifo_nrm_to_tex", kLists},
    {0x9C, "f029f4f83ed08b64630cc3a90214d66ab2b2ade8d077340da41747eb6f766e41", "try_native_fifo_nrm_to_tex33", kLists},
    // J3DGDLoadTexMtxImm, J3DGDLoadPostTexMtxImm
    {0x5CC, "66ace85bed4a9017847a1cdcdd4e5f34eec6b9d78e0c0fdbde926e0fdfdbadc5", "try_native_list_tex_mtx", kLists},
    {0x5A8, "1bd6703afbc3434d1e3a8274afbcf6cfe4833d72a2e625e49f7768a1207e3202", "try_native_list_post_tex_mtx", kLists},
    // J3DGDSetTevColorS10, J3DGDSetTevKColor
    {0x240, "eb48a8f5583b990d809c6816dd69891c4679abfa798ba609b003fb2384d552e8", "try_native_list_tev_colour", kLists},
    {0x170, "ae2063107a3d10632de3532191505d24b0cc99ce8115c0a27b32cd9ce8b6ae1b", "try_native_list_tev_k_colour", kLists},
    // J3DGDSetTexLookupMode
    {0x1D0, "6b24271d319adf239b238a2a7d7f259f59a28d0806b94fe4bc16f03e7d823c4d", "try_native_list_tex_lookup", kLists},
};

}  // namespace

std::span<const NativeRoutine> native_routines() { return kNatives; }

}  // namespace qilin
