#include "builds.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "dol.hpp"

namespace qilin {

namespace {

// ---- GM4E01, revision 0 (USA): pinned ----
// Every value is the one the runtime and the lifter kept as constants until
// v0.x (mkdd/src/build.hpp and the replacement tables, recomp/src/main.cpp),
// found by reading the code (docs/runtime.md has how); build_test.cpp checks
// them against that list. Names are the decomp's (doldecomp/mkdd).
constexpr Place kGm4e01Places[] = {
    // __start (80003154) and what it sets up and calls.
    {"__start", 0x80003154u, true},
    {"__init_registers", 0x800032B0u, true},
    {"__init_data", 0x80003340u, true},
    {"__rom_copy_info", 0x80005544u, false, "__init_data"},  // {rom, address, size}, size 0 ends
    {"__bss_init_info", 0x800055D4u, false, "__init_data"},  // {address, size}, size 0 ends
    {"_stack_addr", 0x803E22F8u, false, "__init_registers"},
    {"_stack_end", 0x803D22F4u, false, "__OSThreadInit"},  // the end of the BSS
    {"_SDA_BASE_", 0x803D1420u, false, "__init_registers"},
    {"_SDA2_BASE_", 0x803D45A0u, false, "__init_registers"},
    // The arena after the debugger's stack, as the linker placed it, when low
    // memory gives no arena and no debugger is attached (OSInit, 800E5C9C).
    {"__ArenaLo", 0x803E4300u, false, "OSInit"},
    {"DBInit", 0x800F0714u, true},
    {"OSInit", 0x800E5B8Cu, true},
    {"__init_user", 0x800EC7B8u, true},  // the static constructors (lifted)
    {"main", 0x801CC6A8u, true},
    {"exit", 0x800FFE28u, true},  // destructors, then _ExitProcess and PPCHalt (lifted)
    // What OSInit calls in libraries with replacements of their own.
    {"EXIInit", 0x800C4B00u, true},
    {"SIInit", 0x800EEFF4u, true},
    {"DVDInit", 0x800ABE14u, true},
    {"__OSInitAudioSystem", 0x800E6DD0u, true},  // lifted, over the DSP's registers (dsp.cpp)
    // OS globals (small data, r13-relative), from the code that reads them.
    {"__OSArenaLo", 0x803C96D0u, false, "OSGetArenaLo"},  // r13 - 32080
    {"__OSArenaHi", 0x803CB380u, false, "OSGetArenaHi"},  // r13 - 24736
    {"BootInfo", 0x803CB328u, false, "OSInit"},           // r13 - 24824
    {"BI2DebugFlag", 0x803CB32Cu, false, "OSInit"},       // r13 - 24820
    {"__OSStartTime", 0x803CB360u, false, "OSInit"},      // r13 - 24768, 64 bits
    {"__PADSpec", 0x803CB420u, false, "OSInit"},          // r13 - 24576
    {"__OSFpscrEnableBits", 0x803C96D8u, false, "OSCreateThread"},  // r13 - 32072
    {"__OSErrorTable", 0x803755B0u, false, "OSSetErrorHandler"},     // [17]; OSCreateThread reads [16]
    {"OSGetArenaLo", 0x800E6DB8u, true},
    {"OSGetArenaHi", 0x800E6DB0u, true},
    // OSThread.c's own data (__OSThreadInit, 800EB010).
    {"__OSThreadInit", 0x800EB010u, true},
    {"DefaultThread", 0x80375A90u, false, "__OSThreadInit"},
    // OSRtc.c's copy of the console's SRAM and its bookkeeping (__OSInitSram).
    {"__OSInitSram", 0x800EA570u, true},
    {"Scb", 0x80375620u, false, "__OSInitSram"},
    // JAudio's DSP microcode (qilin-dsp lift), handed to the DSP by DspBoot.
    {"DspBoot__FPFPv_v", 0x800A1C40u, true},
    {"jdsp", 0x80343680u, false, "DspBoot__FPFPv_v"},

    // dolphin/os (os.cpp)
    {"DBPrintf", 0x800F07B0u, true},
    {"OSGetConsoleType", 0x800E5A00u, true},
    {"OSRegisterVersion", 0x800E6398u, true},
    {"InitializeUART", 0x800C56F4u, true},
    {"WriteUARTN", 0x800C5764u, true},
    {"__TRK_write_console", 0x801116DCu, true},
    {"__read_console", 0x80111798u, true},
    {"OSPanic", 0x800E80F8u, true},
    {"OSSetErrorHandler", 0x800E8224u, true},
    {"OSGetFontEncode", 0x800E8724u, true},
    {"OSGetPhysicalMemSize", 0x800E92D8u, true},
    {"OSProtectRange", 0x800E938Cu, true},
    {"PPCMfmsr", 0x800A9600u, true},
    {"PPCMtmsr", 0x800A9608u, true},
    {"PPCSync", 0x800A9638u, true},
    {"PPCHalt", 0x800A9640u, true},
    {"PPCMfhid2", 0x800A96CCu, true},
    {"PPCMthid2", 0x800A96D4u, true},
    {"PPCMtwpar", 0x800A96DCu, true},
    {"OSDisableInterrupts", 0x800E877Cu, true},
    {"OSEnableInterrupts", 0x800E8790u, true},
    {"OSRestoreInterrupts", 0x800E87A4u, true},
    {"__OSSetInterruptHandler", 0x800E87C8u, true},
    {"__OSGetInterruptHandler", 0x800E87E4u, true},
    {"__OSMaskInterrupts", 0x800E8B44u, true},
    {"__OSUnmaskInterrupts", 0x800E8BCCu, true},
    {"DCEnable", 0x800E7064u, true},
    {"DCInvalidateRange", 0x800E7078u, true},
    {"DCFlushRange", 0x800E70A4u, true},
    {"DCStoreRange", 0x800E70D4u, true},
    {"DCFlushRangeNoSync", 0x800E7104u, true},
    {"DCStoreRangeNoSync", 0x800E7130u, true},
    {"DCZeroRange", 0x800E715Cu, true},
    {"ICInvalidateRange", 0x800E7188u, true},
    {"ICFlashInvalidate", 0x800E71BCu, true},
    {"ICEnable", 0x800E71CCu, true},
    {"LCEnable", 0x800E72ACu, true},
    {"LCDisable", 0x800E72E4u, true},
    {"LCStoreBlocks", 0x800E730Cu, true},
    {"LCStoreData", 0x800E7330u, true},
    {"LCQueueWait", 0x800E73DCu, true},
    {"OSSetCurrentContext", 0x800E7930u, true},
    {"OSGetCurrentContext", 0x800E798Cu, true},
    {"OSGetStackPointer", 0x800E7AF0u, true},
    {"OSClearContext", 0x800E7AF8u, true},
    {"OSFillFPUContext", 0x800E7F4Cu, true},
    {"OSRegisterResetFunction", 0x800E9C28u, true},
    {"OSResetSystem", 0x800E9D64u, true},
    {"OSGetResetCode", 0x800EA01Cu, true},
    {"OSGetResetButtonState", 0x800EA140u, true},
    {"OSGetResetSwitchState", 0x800EA3D8u, true},
    {"__OSLockSram", 0x800EA6ACu, true},
    {"__OSLockSramEx", 0x800EA708u, true},
    {"__OSUnlockSram", 0x800EAAA0u, true},
    {"__OSUnlockSramEx", 0x800EAAC4u, true},
    {"__OSSyncSram", 0x800EAAE8u, true},
    {"OSGetSoundMode", 0x800EAAF8u, true},
    {"OSSetSoundMode", 0x800EAB78u, true},
    {"OSGetProgressiveMode", 0x800EAC1Cu, true},  // NTSC's SDK: the PAL one has OSGet/SetEuRgb60Mode here
    {"OSSetProgressiveMode", 0x800EAC8Cu, true},
    {"OSGetWirelessID", 0x800EAD30u, true},
    {"OSSetWirelessID", 0x800EADB4u, true},
    {"OSGetGbsMode", 0x800EAE60u, true},
    {"OSSetGbsMode", 0x800EAED0u, true},
    {"OSGetTime", 0x800EC33Cu, true},
    {"OSGetTick", 0x800EC354u, true},
    {"__OSGetSystemTime", 0x800EC35Cu, true},
    {"OSTicksToCalendarTime", 0x800EC5B4u, true},
    // threads (threads.cpp)
    {"OSInitThreadQueue", 0x800EB168u, true},
    {"OSGetCurrentThread", 0x800EB178u, true},
    {"OSIsThreadTerminated", 0x800EB184u, true},
    {"OSDisableScheduler", 0x800EB1B8u, true},
    {"OSEnableScheduler", 0x800EB1F8u, true},
    {"OSYieldThread", 0x800EB744u, true},
    {"OSCreateThread", 0x800EB780u, true},
    {"OSExitThread", 0x800EB968u, true},  // also a new thread's return address (OSCreateThread, 800EB80C)
    {"OSCancelThread", 0x800EBA4Cu, true},
    {"OSDetachThread", 0x800EBC08u, true},
    {"OSResumeThread", 0x800EBCA8u, true},
    {"OSSuspendThread", 0x800EBF30u, true},
    {"OSSleepThread", 0x800EC0A0u, true},
    {"OSWakeupThread", 0x800EC18Cu, true},
    {"OSInitMutex", 0x800E9680u, true},
    {"OSLockMutex", 0x800E96B8u, true},
    {"OSUnlockMutex", 0x800E9794u, true},
    {"OSInitMessageQueue", 0x800E9000u, true},
    {"OSSendMessage", 0x800E9060u, true},
    {"OSReceiveMessage", 0x800E9128u, true},
    {"OSJamMessage", 0x800E9204u, true},
    {"OSCreateAlarm", 0x800E641Cu, true},
    {"OSSetAlarm", 0x800E667Cu, true},
    {"OSSetPeriodicAlarm", 0x800E66E4u, true},
    {"OSCancelAlarm", 0x800E6760u, true},
    // dolphin/dvd (dvd.cpp)
    {"DVDConvertPathToEntrynum", 0x800AB56Cu, true},
    {"DVDFastOpen", 0x800AB860u, true},
    {"DVDOpen", 0x800AB8D4u, true},
    {"DVDClose", 0x800AB99Cu, true},
    {"DVDReadAsyncPrio", 0x800ABBE4u, true},
    {"DVDReadPrio", 0x800ABCD4u, true},
    {"DVDGetCommandBlockStatus", 0x800ADE4Cu, true},
    {"DVDGetDriveStatus", 0x800ADE98u, true},
    {"DVDCancel", 0x800AE220u, true},
    {"DVDGetCurrentDiskID", 0x800AE2F0u, true},
    {"DVDCheckDisk", 0x800AE2F8u, true},
    // dolphin/vi (vi.cpp)
    {"VISetPreRetraceCallback", 0x800AEEB0u, true},
    {"VISetPostRetraceCallback", 0x800AEEF4u, true},
    {"VIInit", 0x800AF1D8u, true},
    {"VIWaitForRetrace", 0x800AF688u, true},
    {"VIConfigure", 0x800AFB50u, true},
    {"VIFlush", 0x800B0378u, true},
    {"VISetNextFrameBuffer", 0x800B04A8u, true},
    {"VIGetNextFrameBuffer", 0x800B0514u, true},
    {"VIGetCurrentFrameBuffer", 0x800B051Cu, true},
    {"VISetBlack", 0x800B0524u, true},
    {"VIGetRetraceCount", 0x800B05A0u, true},
    {"VIGetNextField", 0x800B064Cu, true},
    {"VIGetCurrentLine", 0x800B06E8u, true},
    {"VIGetTvFormat", 0x800B0780u, true},
    {"VIGetDTVStatus", 0x800B07E8u, true},
    // dolphin/ar (ar.cpp)
    {"ARRegisterDMACallback", 0x800B1384u, true},
    {"ARStartDMA", 0x800B13C8u, true},
    {"ARAlloc", 0x800B14B8u, true},
    {"ARInit", 0x800B1520u, true},
    {"ARGetSize", 0x800B15E4u, true},
    // dolphin/card (card.cpp)
    {"CARDInit", 0x800B4668u, true},
    {"CARDFreeBlocks", 0x800B4870u, true},
    {"CARDCheckExAsync", 0x800B6F74u, true},
    {"CARDCheck", 0x800B7504u, true},
    {"CARDProbeEx", 0x800B7624u, true},
    {"CARDMountAsync", 0x800B7CE8u, true},
    {"CARDMount", 0x800B7E88u, true},
    {"CARDUnmount", 0x800B7F6Cu, true},
    {"__CARDFormatRegionAsync", 0x800B815Cu, true},
    {"CARDFormat", 0x800B87B4u, true},
    {"CARDFastOpen", 0x800B8C7Cu, true},
    {"CARDOpen", 0x800B8D80u, true},
    {"CARDClose", 0x800B8E9Cu, true},
    {"CARDCreateAsync", 0x800B9028u, true},
    {"CARDCreate", 0x800B9248u, true},
    {"CARDReadAsync", 0x800B9578u, true},
    {"CARDRead", 0x800B96BCu, true},
    {"CARDWriteAsync", 0x800B9924u, true},
    {"CARDWrite", 0x800B9A38u, true},
    {"CARDFastDeleteAsync", 0x800B9B24u, true},
    {"CARDFastDelete", 0x800B9C50u, true},
    {"CARDDeleteAsync", 0x800B9C98u, true},
    {"CARDDelete", 0x800B9DA8u, true},
    {"CARDGetStatus", 0x800B9FE8u, true},
    {"CARDSetStatusAsync", 0x800BA0FCu, true},
    {"CARDSetStatus", 0x800BA270u, true},
    {"CARDRenameAsync", 0x800BA2B8u, true},
    {"CARDRename", 0x800BA4B4u, true},
    // dolphin/exi (exi.cpp)
    {"EXIGetID", 0x800C4EE4u, true},
    // dolphin/eth: the Broadband Adapter's driver (eth.cpp; LAN play)
    {"ETHInit", 0x800E282Cu, true},
    {"ETHSendAsync", 0x800E3094u, true},
    {"ETHGetMACAddr", 0x800E3228u, true},
    {"ETHSetRecvCallback", 0x800E3250u, true},
    {"ETHGetLinkStateAsync", 0x800E32B4u, true},
    {"ETHSetProtoType", 0x800E3338u, true},
    {"ETHAddMulticastAddress", 0x800E34F0u, true},
    {"ETHClearMulticastAddresses", 0x800E36A0u, true},
    // dolphin/pad and si (pad.cpp)
    {"PADReset", 0x800ED5BCu, true},
    {"PADRecalibrate", 0x800ED6CCu, true},
    {"PADInit", 0x800ED7E0u, true},
    {"PADRead", 0x800ED930u, true},
    {"PADControlMotor", 0x800EDC30u, true},
    {"PADSetSpec", 0x800EDCE8u, true},
    {"PADSetAnalogMode", 0x800EE4A0u, true},
    {"SIProbe", 0x800EFF3Cu, true},
    {"SISetSamplingRate", 0x800EFF60u, true},
    {"SIRefreshSamplingRate", 0x800F0044u, true},
    {"SIResetSteeringAsync", 0x800F00B4u, true},
    {"SIReadSteering", 0x800F0450u, true},
    {"SISetSteeringSamplingCallback", 0x800F0620u, true},
    {"SIControlSteering", 0x800F0674u, true},
    // dolphin/gx and JSystem's matrix loads (mtxtag.cpp)
    {"GXLoadPosMtxImm", 0x800C20D8u, true},
    {"J3DFifoLoadPosMtxImm__FPA4_fUl", 0x80067A64u, true},
    {"j3dSys", 0x803ACF90u, false, "__sinit_J3DSys_cpp"},  // +0 mViewMtx, +0x40 the J3DShapePacket being drawn
    {"__sinit_J3DSys_cpp", 0x8004EB58u, true},
    // GXLoadPosMtxImm's call sites that draw many things of a kind (mtxtag.cpp: + the call's return offset)
    {"JPADrawBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x8007D304u, true},
    {"JPADrawRotBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x8007D3E8u, true},
    {"JPADrawDirection__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x8007DA8Cu, true},
    {"JPADrawRotDirection__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x8007DE24u, true},
    {"JPADrawDBillboard__FP18JPAEmitterWorkDataP15JPABaseParticle", 0x8007E240u, true},
    {"drawParentBillBoard__14stParticleDrawFR29JSUListIterator<10stParticle>", 0x802000A0u, true},
    {"drawParentDirectional__14stParticleDrawFR29JSUListIterator<10stParticle>", 0x80200228u, true},
    {"simpleDraw__7ExModelFUlPA4_fUl", 0x801832F0u, true},
    {"draw__10TFlareLineFv", 0x8026F5B0u, true},  // 0x350 bytes: its own matrix loads
    // The game's own (the plan's wraps, the widened picture, the pilot and touch controls)
    {"beginRender__10JFWDisplayFv", 0x8007A984u, true},
    {"endRender__10JFWDisplayFv", 0x8007AE78u, true},
    {"calc__7LogoAppFv", 0x801CFB24u, true},
    {"drawPlayerMark__6Race2DFv", 0x8014573Cu, true},
    {"drawAlarm__6Race2DFv", 0x80146CF0u, true},
    {"drawBomb__6Race2DFv", 0x80147B1Cu, true},
    {"getZValue__Q214ZCaptureScreen12ZCaptureNodeFv", 0x8029582Cu, true},
    {"drawBufferImage__11TWipeCircleFP10JUTTextureRQ29JGeometry8TBox2<f>RQ29JGeometry8TBox2<f>", 0x80278978u, true},
    {"getPerspAspect__6SystemFv", 0x801D0F50u, true},
    {"getPerspAspectDiv2__6SystemFv", 0x801D0F58u, true},
    {"getPerspAspectDiv4__6SystemFv", 0x801D0F60u, true},
    {"scAspect__10SystemData", 0x803CBE08u, false, "getPerspAspect__6SystemFv"},
    {"scAspectDiv2__10SystemData", 0x803CBE0Cu, false, "getPerspAspectDiv2__6SystemFv"},
    {"init__6SystemFv", 0x801D048Cu, true},
    {"mspDisplay__6System", 0x803CBD70u, false, "init__6SystemFv"},  // the JFWDisplay
    {"__ct__7RaceMgrFP8RaceInfo", 0x80187980u, true},
    {"sRaceManager__7RaceMgr", 0x803CB7E8u, false, "__ct__7RaceMgrFP8RaceInfo"},  // set as its constructor starts, cleared by its destructor
    {"makeKartCtrl__8KartCtrlFv", 0x8029F638u, true},
    {"mCtrl__8KartCtrl", 0x803CC588u, false, "makeKartCtrl__8KartCtrlFv"},  // set by makeKartCtrl, never cleared
    {"createManager__8JUTVideoFPC16_GXRenderModeObj", 0x8002392Cu, true},
    {"sManager__8JUTVideo", 0x803CAD40u, false, "createManager__8JUTVideoFPC16_GXRenderModeObj"},
    {"sManager__6JUTXfb", 0x803CAD58u, false, "beginRender__10JFWDisplayFv"},  // r13 - 0x66C8
    {"gGamePad1P", 0x803B4410u, false, "calc__7LogoAppFv"},  // +0x18 its held buttons
    {"tstPause__12PauseManagerFv", 0x80127158u, true},
    {"mIsPause__12PauseManager", 0x803CB6DCu, false, "tstPause__12PauseManagerFv"},  // r13 - 0x5D44
    {"setRaceCourse__Q29GameAudio10ParametersF9ECourseID", 0x80119360u, true},
    {"sRaceCourse__Q29GameAudio10Parameters", 0x803CB6A8u, false, "setRaceCourse__Q29GameAudio10ParametersF9ECourseID"},
    {"mixOut__8JAISeMgrFv", 0x8008B230u, true},
    {"mixOut__9JAISeqMgrFv", 0x8008D01Cu, true},
    {"mixOut__12JAIStreamMgrFv", 0x8008F5F8u, true},
    {"calc__6AppMgrFv", 0x801D1B68u, true},
    {"msGameApp__6AppMgr", 0x803CBDA0u, false, "calc__6AppMgrFv"},  // the application now (driving.hpp)
    {"setPort__8GrafPortFv", 0x802B3350u, true},  // the cameras' angle (enhance.cpp's set_camera_view)
    {"SetClipper__7KartCamFv", 0x802B3190u, true},
    {"CheckClipper__7KartCamFv", 0x802B3200u, true},
    {"GetCamFovy__8KartCtrlFi", 0x802B1254u, true},
    {"DoLod__8KartCtrlFv", 0x802B0E40u, true},  // which karts are drawn plainer (enhance.cpp's set_whole_karts)
};

// The EABI runtime's memcpy and __fill_mem in .init (native_memory.hpp's helpers).
constexpr MemoryRoutine kGm4e01Memory[] = {
    {0x80003540u, 0x50, "2ae30d938e412adf2364d7d2c9768f1b36c4b0bcefaf934345ec62b428b2a046", "try_native_memcpy_2007"},
    {0x80003488u, 0xB8, "d1f1a1fe917b2c7bb44a8a2f9e7aaccd8c0cd1849e5fb616f027fb22bb86ae12", "try_native_fill_mem"},
    // __THPDecompressiMCURowNxN (native_thp.hpp)
    {0x800F4E50u, 0x1AAC, "44f6b1854cf2cc5f2d5d4c8ceb1a866f2bac2b488e3c76212d9a32ea1e4cf6de", "try_native_thp_row(c, kThpGm4e01)", "qilin/rt/native_thp.hpp"},
    // decompSZS_subroutine of JKRDvdRipper.cpp and of JKRAram.cpp, with their nextSrcData (native_szs.hpp)
    {0x80012210u, 0x2BC, "c8051529b12a225b7074767bdfe438454894497a2571d1585adc24b69f8dbdf1", "try_native_szs(c, kSzsDvdGm4e01, fn_8001258C)", "qilin/rt/native_szs.hpp"},
    {0x8000AF04u, 0x2AC, "3bdd448650362f35a09d4ec9019aa0d3dd2ffb39761e35cde61c00b058d22aef", "try_native_szs(c, kSzsAramGm4e01, fn_8000B250)", "qilin/rt/native_szs.hpp"},
    // ExModel::setCurrentViewNo, with the ctrlPacket it calls (native_models.hpp)
    {0x80182FA4u, 0x9C, "f85c9fb1f5bb8ad4e4f1b2ef11730cf2b2f2a62e459a6b99d99f4acccbd9d7c3", "try_native_set_current_view", "qilin/rt/native_models.hpp"},
    // CrsData::GroundC::checkPosition (native_course.hpp)
    {0x8017DDD4u, 0x468, "cd2a8e6bfb48621ca4b419f539ff220f50e0e1f9f8f497febd00c669df22a3c3", "try_native_check_position", "qilin/rt/native_course.hpp"},
    // CrsData::GridC::searchGround, which calls it for each triangle of a cell
    {0x8017DA80u, 0xF0, "5f89cba04182d065d4bb3e97d6709d25826b8c094a68eb01d100e20b399d86b4", "try_native_search_ground", "qilin/rt/native_course.hpp"},
    // J3DDifferedTexMtx::loadExecute, with the ten routines it goes through (native_texgen.hpp)
    {0x80076EB8u, 0x614, "76c23bdf3cbd5b19efc68453fb2f458ab7f9033d5cb771d98642a0accec6f638", "try_native_load_texgens<>(c, kTexGenGm4e01)", "qilin/rt/native_texgen.hpp"},
    // J3DShape::loadPreDrawSetting
    {0x80050ED0u, 0xA0, "bd7ebd643db938f03bef45a72150b9c557e164f3205dbb0e9d20a6cbaf3c40a7", "try_native_pre_draw", "qilin/rt/native_lists.hpp"},
    // J3DMaterial::calcCurrentMtx, with the eight virtual calls it makes
    {0x80053478u, 0x29C, "cde962adae21c8e25d47dd15299c65ddb08713c1406538472e50f42b2c06321f", "try_native_current_matrices(c, kTexGenGm4e01)", "qilin/rt/native_texgen.hpp"},
    // PSMTXConcat and J3DPSMtxArrayConcat, with the addresses of their (0, 1) (native_math.hpp)
    {0x800A9774u, 0xCC, "6e66680364de85d2a6406633c023ee587543deaf950424afccebd199d065d429", "try_native_mtx_concat<>(c, 0x803C9568u)", "qilin/rt/native_math.hpp"},
    {0x8004F890u, 0xDC, "eebc158039f0140e014e072411696cbe363a48210e841988a22a4997669ced14", "try_native_mtx_array_concat<>(c, 0x803C9490u)", "qilin/rt/native_math.hpp"},
    // JASChannel::updateEffectorParam (native_jaudio.hpp)
    {0x80093294u, 0x2B4, "ee9c7e9840bf7a346ca801701f3d710217b463f5d4b014e65958ea36767926e7", "try_native_update_effector", "qilin/rt/native_jaudio.hpp"},
};

// ---- GM4P01, revision 0 (Europe): unchecked ----
#include "builds_gm4p01.inc"

// The OS's language codes, one bit each (builds.hpp).
constexpr uint8_t kEnglish = 1u << 0;
constexpr uint8_t kPalLanguages = 1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 4;  // English, German, French, Spanish, Italian

constexpr Build kBuilds[] = {
    {
        .disc_id = "GM4E01",
        .revision = 0,
        .title = "Mario Kart: Double Dash!! (USA)",
        // recomp/src/dol.cpp's known build (identify): build_test.cpp checks they agree.
        .sha256 = "e96b8578451b9157e2b68fe5e918ebb572940c3ea54d6c8c7d45c24382bf12ae",
        .sha1 = "",
        .source = "pinned: played and checked",
        .places = kGm4e01Places,
        .memory_routines = kGm4e01Memory,
        .video = Video::Ntsc,
        .languages = kEnglish,  // files/MRAM_Locale/English only
        .default_language = 0,
        .card_game_codes = "GM4E GM4P GM4J",
    },
    {
        .disc_id = "GM4P01",
        .revision = 0,
        .title = "Mario Kart: Double Dash!! (Europe)",
        .sha256 = "",
        // doldecomp/mkdd's config/Release_eu/config.yml (hash of sys/main.dol).
        .sha1 = "f3bf225dd81cd9eb094fa9f8415f95f6bbcb9d10",
        .source = "experimental: derived from the decomp's config/Release_eu and from GM4E01",
        .places = kGm4p01Places,
        .memory_routines = kGm4p01Memory,
        .video = Video::Pal,  // 50 Hz, or 60 (EuRGB60) by the settings
        .languages = kPalLanguages,
        .default_language = 0,
        .card_game_codes = "GM4E GM4P GM4J",
    },
};
static_assert(!kBuilds[0].sha256.empty() && kBuilds[1].sha256.empty(), "GM4E01 is pinned, GM4P01 is not");

const Build* g_running = nullptr;

void hex(std::string& out, uint32_t v) {
    char s[16];
    std::snprintf(s, sizeof s, "%08X", static_cast<unsigned>(v));
    out += s;
}

}  // namespace

const Place* Build::place(std::string_view name) const {
    for (const Place& p : places)
        if (p.name == name) return &p;
    return nullptr;
}

uint32_t Build::address(std::string_view name) const {
    const Place* p = place(name);
    return p ? p->address : 0;
}

bool Build::shares_card_file(const uint8_t* game_and_maker, std::string_view own_maker) const {
    if (own_maker.size() != 2 || std::memcmp(game_and_maker + 4, own_maker.data(), 2) != 0) return false;
    for (size_t at = 0; at + 4 <= card_game_codes.size(); at += 5)
        if (std::memcmp(game_and_maker, card_game_codes.data() + at, 4) == 0) return true;
    return false;
}

std::span<const Build> builds() { return kBuilds; }

const Build* build_for(std::string_view sha256_hex, std::string_view sha1_hex) {
    if (!sha256_hex.empty())
        for (const Build& b : kBuilds)
            if (b.sha256 == sha256_hex) return &b;
    if (!sha1_hex.empty())
        for (const Build& b : kBuilds)
            if (b.sha256.empty() && b.sha1 == sha1_hex) return &b;
    return nullptr;
}

const Build* build_for(const Dol& dol) { return build_for(dol.sha256, dol.sha1); }

const Build* build_named(std::string_view disc_id) {
    for (const Build& b : kBuilds)
        if (b.disc_id == disc_id) return &b;
    return nullptr;
}

const Build* running_build() { return g_running; }
void set_running_build(const Build& build) { g_running = &build; }

namespace {

// Whether the code from `start` to the next function refers to `target`: the
// values its lis/addi/ori chains build, and the addresses its loads and
// stores reach from them or from r13 and r2. A register is known only from a
// lis or an addi/ori of a known one until something else writes it or a
// call returns; branches don't reset it (enough for a witness).
bool refers_to(const Dol& dol, uint32_t start, uint32_t target, uint32_t r13, uint32_t r2,
               const std::function<bool(uint32_t)>& is_function) {
    uint32_t value[32] = {};
    bool known[32] = {};
    const auto s16 = [](uint32_t imm) { return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm))); };
    for (uint32_t a = start; a - start < 0x4000 && dol.mapped(a, 4); a += 4) {
        if (a != start && is_function(a)) break;
        const uint32_t w = dol.u32(a), op = w >> 26, d = w >> 21 & 31, ra = w >> 16 & 31, imm = w & 0xFFFFu;
        auto base = [&](uint32_t r, uint32_t& out) {
            if (r == 13 && !known[13]) return out = r13, true;
            if (r == 2 && !known[2]) return out = r2, true;
            if (known[r]) return out = value[r], true;
            return false;
        };
        uint32_t b = 0;
        if (op == 15) {  // addis: lis when rA is 0
            if (ra == 0) value[d] = imm << 16, known[d] = true;
            else if (base(ra, b)) value[d] = b + (imm << 16), known[d] = true;
            else known[d] = false;
            continue;
        }
        if (op == 14) {  // addi (li when rA is 0)
            if (ra != 0 && base(ra, b)) {
                value[d] = b + s16(imm), known[d] = true;
                if (value[d] == target) return true;
            } else known[d] = false;
            continue;
        }
        if (op == 24) {  // ori rA, rS, imm (the destination is rA)
            if (known[d]) {
                value[ra] = value[d] | imm, known[ra] = true;
                if (value[ra] == target) return true;
            } else known[ra] = false;
            continue;
        }
        if (op >= 32 && op <= 55) {  // D-form loads and stores (lmw/stmw included)
            const bool has_base = base(ra, b);
            if (has_base && b + s16(imm) == target) return true;
            const bool store = op == 36 || op == 37 || op == 38 || op == 39 || op == 44 || op == 45 || op == 47 ||
                               (op >= 52 && op <= 55);
            if (!store && op < 48) known[d] = false;  // an integer load writes rD (lmw: from rD up)
            if (op == 46)
                for (uint32_t r = d; r < 32; ++r) known[r] = false;
            // The update forms (lwzu, stwu, lfsu, ...: odd, but stmw) leave the address in rA.
            if ((op & 1u) && op != 47 && ra != 0) {
                if (has_base) value[ra] = b + s16(imm), known[ra] = true;
                else known[ra] = false;
            }
            continue;
        }
        if (op == 18 && (w & 1u)) {  // bl: the callee may change the volatile registers
            for (uint32_t r = 0; r <= 12; ++r) known[r] = false;
            continue;
        }
        if (op == 31 || op == 21 || op == 20 || op == 23 || op == 28 || op == 29 || op == 7 || op == 8 || op == 12 ||
            op == 13) {
            // Most of these write rD (X-form) or rA (rlwinm, andi., mulli, addic ...): forget both.
            known[d] = false;
            known[ra] = false;
        }
    }
    return false;
}

}  // namespace

// JUTXfb's sManager: read only to make a frame's copy before its retrace (vi.cpp). System's display: only to undo
// LAN play's frame skipping (enhance.cpp), and its witness, System::init, is 0x78 bytes longer in the European build.
bool does_without(std::string_view place) { return place == "sManager__6JUTXfb" || place == "mspDisplay__6System" || place == "msGameApp__6AppMgr"; }

std::string verify_build(const Build& build, const Dol& dol, const std::function<bool(uint32_t)>& is_function,
                         std::vector<std::string_view>* left_out) {
    std::string problems;
    auto line = [&](const std::string& s) { problems += s + "\n"; };
    const uint32_t r13 = build.address("_SDA_BASE_"), r2 = build.address("_SDA2_BASE_");

    // __init_registers: lis rD,hi then ori rD,rD,lo for r1, r2 and r13.
    if (const uint32_t init = build.address("__init_registers"); init && dol.mapped(init, 0x90)) {
        uint32_t found[32] = {};
        bool seen[32] = {};
        for (uint32_t a = init; a + 8 <= init + 0x90; a += 4) {
            const uint32_t lis = dol.u32(a), ori = dol.u32(a + 4), d = lis >> 21 & 31;
            const bool is_lis = (lis >> 26) == 15 && (lis >> 16 & 31) == 0;
            const bool is_ori = (ori >> 26) == 24 && (ori >> 21 & 31) == d && (ori >> 16 & 31) == d;
            if (!is_lis || !is_ori || seen[d] || (d != 1 && d != 2 && d != 13)) continue;
            seen[d] = true;
            found[d] = (lis & 0xFFFFu) << 16 | (ori & 0xFFFFu);
        }
        const struct {
            unsigned reg;
            const char* place;
        } registers[] = {{1, "_stack_addr"}, {2, "_SDA2_BASE_"}, {13, "_SDA_BASE_"}};
        for (const auto& r : registers) {
            std::string s = "__init_registers: r" + std::to_string(r.reg) + " ";
            if (!seen[r.reg]) line(s + "is set by no lis/ori pair");
            else if (found[r.reg] != build.address(r.place)) {
                s += "is ";
                hex(s, found[r.reg]);
                s += std::string(", the description's ") + r.place + " ";
                hex(s, build.address(r.place));
                line(s);
            }
        }
    } else {
        line("__init_registers is missing or outside main.dol");
    }

    // __start's calls (a bl each, but exit's: __start ends with a b to it).
    if (const uint32_t start = build.address("__start"); start && dol.mapped(start, 0x15C)) {
        for (const char* callee : {"DBInit", "OSInit", "__init_user", "main", "exit"}) {
            const uint32_t to = build.address(callee);
            bool called = false;
            for (uint32_t a = start; a < start + 0x15C && !called; a += 4) {
                const uint32_t w = dol.u32(a);
                if ((w >> 26) != 18 || (w & 2u) != 0) continue;  // bl, or b (exit is its tail call)
                uint32_t li = w & 0x03FFFFFCu;
                if (li & 0x02000000u) li |= 0xFC000000u;
                called = a + li == to;
            }
            if (!called) {
                std::string s = std::string("__start: no bl to ") + callee + " (";
                hex(s, to);
                line(s + ")");
            }
        }
    } else {
        line("__start is missing or outside main.dol");
    }

    for (const Place& p : build.places) {
        if (p.code) {
            if (!dol.mapped(p.address, 4) || !is_function(p.address)) {
                std::string s = std::string(p.name) + " (";
                hex(s, p.address);
                line(s + ") is not the start of a function");
            }
            continue;
        }
        if (p.witness.empty()) continue;
        const Place* w = build.place(p.witness);
        if (!w || !w->code) {
            line(std::string(p.name) + ": its witness " + std::string(p.witness) + " is no function of the description");
            continue;
        }
        if (!refers_to(dol, w->address, p.address, r13, r2, is_function)) {
            if (left_out && does_without(p.name)) {
                left_out->push_back(p.name);
                continue;
            }
            std::string s = std::string(p.name) + " (";
            hex(s, p.address);
            line(s + ") isn't referred to by " + std::string(p.witness) + "'s code");
        }
    }
    return problems;
}

}  // namespace qilin
