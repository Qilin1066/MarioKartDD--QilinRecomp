# Project improvement log

**Target: 1,100. Verified: 1,104.**

The count starts with the first batch after the project improvement target was set. Each entry records a distinct behavior change with a passing focused check. Tests, documentation, and formatting changes do not increase the count.

| # | Area | Verified change |
|---|---|---|
| 1 | Arcade launcher | The interactive menu lets the player choose a file when several images share a disc ID. |
| 2 | Arcade launcher | Invalid menu entries can be retried without reopening the launcher. |
| 3 | Arcade launcher | A locked image no longer prevents other games in the same folder from launching. |
| 4 | Arcade launcher | Images with incomplete executable headers or disc tables are rejected before Dolphin starts. |
| 5 | Timing check | Indexed captures use retrace order even when filenames do not sort in presentation order. |
| 6 | Timing check | Malformed JSON objects produce an input error instead of a traceback. |
| 7 | Timing check | Truncated 16-bit PCM audio is reported as invalid at the affected frame. |
| 8 | Timing check | Success and error reports replace the previous report atomically using separate temporary files. |
| 9 | Windows build | Relative image and extracted `sys` paths resolve to the correct disc, including literal brackets in filenames. |
| 10 | Windows build | A new build selects and pins a compatible Visual Studio 2022 instance with the C++ workload. |
| 11 | Controller input | A quick trigger pull is retained if the trigger returns to a small nonzero resting value between updates. |
| 12 | Pipeline seed | Generating an empty seed requires an explicit option, so empty or unusable journals cannot erase a working seed. |
| 13 | Picture check | Unknown scene selections and selections with no runnable scene fail instead of reporting success. |
| 14 | Picture check | A game startup failure closes its log and removes the temporary save copy. |
| 15 | Picture check | Scene names that would overwrite each other’s artifacts on Windows are rejected. |
| 16 | Picture check | Dolphin settings are updated in their intended INI section, including BOMs, indented headers, and repeated keys. |
| 17 | Profile report | Empty or malformed profile inputs produce command-line diagnostics, including the line number of malformed records. |
| 18 | Audio | Average and maximum queue latency are taken from the same reporting interval during concurrent audio pushes. |
| 19 | Player kit | Relative disc paths reach the identification subprocess as absolute paths. |
| 20 | Player kit | Updating a track referenced by a CUE sheet invalidates the cached identification result. |
| 21 | Picture check | Dolphin reference renders use a temporary profile and leave existing settings and frame dumps intact. |
| 22 | Arcade launcher | Raw GCM images work in the game picker, by direct path, and by drag-and-drop. |
| 23 | Android builder | Replacing a desktop recompiler tool invalidates saved builds even if its path, timestamp, size, and version stay the same. |
| 24 | Shell syntax check | Broken shell executables fall back to another reader, and scripts with no eligible reader are reported as untested. |
| 25 | Arcade launcher | A JSON inventory reports the detected game images and unreadable files without starting Dolphin. |
| 26 | Controller input | A menu-owned button can join a controller, and resetting player order waits for that button to be released. Verified with SDL virtual controllers in a focused harness. |
| 27 | Capture checks | UTF-8 JSON and frame-index CSV exported with a Windows byte-order mark are accepted. |
| 28 | Renderer verification | Matrix-tag comparison rejects failed or malformed test output and compares all bytes, including extra bytes. The local Double Dash comparison still matches all 424 bytes. |
| 29 | Android builder | JDK detection requires both Java and Javac, so a runtime-only installation is not offered as a build toolchain. |
| 30 | Android builder | NDK detection requires a compiler file, so directories named like the compiler no longer pass. |
| 31 | Android builder | Dependency archives are checked for the expected layout before installation, with explicit errors for missing or ambiguous folders. |
| 32 | Android builder | Manual builds resolve a usable SDK directory and pass consistent SDK paths to Gradle. |
| 33 | Android builder | Manual builds reject blank kit versions before reuse or packaging. |
| 34 | FIFO analysis | A shortened capture keeps only relevant memory updates and adjusts their offsets when register writes are inserted. |
| 35 | FIFO analysis | BP and XF write arguments are validated before encoding, so oversized data cannot change the register address. |
| 36 | FIFO analysis | Malformed FIFO logs and primitive sidecars fail with diagnostics before replacing existing output. |
| 37 | Shader tooling | Compiler discovery recognizes the older `glslangValidator` name in CMake build outputs. |
| 38 | Shader tooling | An ambiguous `--only` basename fails with the candidate paths before touching any generated file. |
| 39 | Shader tooling | A compiler that exits successfully without writing SPIR-V reports which shader was not generated. |
| 40 | Runtime scheduling | Delays near the tick limit stay in the future without colliding with the sentinel for no pending deadline. |
| 41 | Runtime input | Input scripts and numeric options use a decimal point even when the operating system locale uses a comma. |
| 42 | ARM64 build check | Caller-relative paths and paths containing spaces reach CMake intact, including reused dependency sources. |
| 43 | MinGW compile check | Caller-relative paths and include directories containing spaces reach the compiler intact. |
| 44 | MinGW compile check | The compile probe includes the recompiler, disc-reader, and fetched post-processing headers its sources need. |
| 45 | Decoder check | The check preserves normal PATH lookup for a bare tool name. |
| 46 | Decoder check | Empty or malformed DOL instruction output fails instead of being reported as a successful comparison. |
| 47 | Decoder check | An assembler failure on a directive or unknown line is reported as a tool error instead of a refused instruction. |
| 48 | Windows build | A disc probe that exits without a result, or returns malformed JSON, stops with an actionable error. |
| 49 | Player kit | Legacy disc records preserve spaces that are part of a valid filename. |
| 50 | Player kit | A valid legacy disc record can be recovered when the current record contains a NUL byte. |
| 51 | Player kit | A malformed legacy disc record is retained for recovery instead of being published as the current selection. |
| 52 | Player kit | Startup cleanup skips release manifests over its read limit. |
| 53 | Crash reporting | Captures from the same second are ordered by file time instead of process ID. |
| 54 | Save history | Collision suffixes sort numerically, so rotation and deduplication keep the newest backup after histories are merged. |
| 55 | DOL analysis | Truncated headers and out-of-range sections fail at load with a diagnostic. |
| 56 | DOL analysis | Words, byte ranges, and strings stay within the mapped DOL section that contains their address. |
| 57 | Analysis cache | A failed child process leaves no partial cache or temporary output, and a successful result is parsed before publication. |
| 58 | DOL analysis | Unmapped or incomplete startup register initialization is reported directly. |
| 59 | Android releases | Personal APK builds use the release version code instead of always using 1. |
| 60 | Android releases | The Windows packager rejects incomplete runtime kits and blank kit versions before publishing. |
| 61 | Android releases | The Windows packager rejects mismatched recorded desktop-tool versions while accepting unversioned same-checkout tools. |
| 62 | Android releases | Deep Windows paths work through staging, desktop tool copies, and archive publication. |
| 63 | Android releases | The Windows bundle includes the builder source and complete icon while excluding stray local executables. |
| 64 | Controller input | A quick trigger pull consumed by Settings is visible to that menu without reaching gameplay. |
| 65 | Save paths | A relative save folder stays anchored when the game later changes its working directory. |
| 66 | Crash reporting | Out-of-memory termination still emits a crash report without allocating its diagnostic text. |
| 67 | Release packaging | Missing output parents and output directories are rejected before tools are run, including both macOS archives. |
| 68 | Release packaging | Additional CMake arguments preserve paths containing spaces in all four package scripts. |
| 69 | Release packaging | Linux and macOS packaging stop before archiving an incomplete installed kit. |
| 70 | macOS packaging | Version text containing XML delimiters is escaped in the application plist. |
| 71 | Windows toolchain packaging | llvm-mingw trimming requires one complete x64 resource directory and reports missing or ambiguous candidates before copying. |
| 72 | Renderer cache | Atomic replacement and journal append accept long Windows paths without callers adding a verbatim prefix. |
| 73 | Android touch controls | Insets that temporarily leave no usable screen area no longer create invisible touch targets. |
| 74 | Android save export | An existing path that cannot be listed is reported as an export error instead of as an empty save folder. |
| 75 | Android troubleshooting | Log rotation preserves short logs, full line boundaries, and the recent tail of a single long event. |
| 76 | Android troubleshooting | A capped troubleshooting export starts on a complete UTF-8 character. |
| 77 | Android troubleshooting | Compact tool JSON and carriage-return progress output yield the underlying error message. |
| 78 | Android troubleshooting | Space checks and copy percentage avoid overflow for large inputs. |
| 79 | Android troubleshooting | CISO identification checks the block map before reading boot metadata. |
| 80 | FSR3 tooling | DXC archives are staged and checked before being published to a platform-specific cache. |
| 81 | FSR3 tooling | Regenerating upstream pins uses fresh sources and includes the licence without replacing the build cache. |
| 82 | FSR3 tooling | DXC output errors identify the failed shader even when the compiler reports success. |
| 83 | FSR3 tooling | Descriptor reflection reports missing pointer types and conflicting decorations. |
| 84 | FSR3 tooling | Storage-image modules without a capability section are rejected instead of modified in place. |
| 85 | DVD runtime | A cancellation nested inside a completion callback preserves command priority until the outer callback returns. |
| 86 | DVD runtime | Disc filenames compare without case consistently under a Turkish host locale. |
| 87 | iOS launcher | Failed or malformed device file listings cannot be reused as successful results. |
| 88 | iOS launcher | An invalid container row does not hide usable nested device file entries. |
| 89 | iOS launcher | Directory and link entries cannot be mistaken for regular files during a device copy. |
| 90 | iOS launcher | Remembered install records preserve quoted text, whitespace and line breaks while reading legacy records. |
| 91 | iOS launcher | The plist reader handles greater-than signs inside quoted opening tags and declarations. |
| 92 | Profiler | ELF executable segments translate shared-library mapping offsets to the correct symbol addresses. |
| 93 | Profiler | Symbol sizes prevent samples in gaps from being assigned to earlier functions, with dynamic symbols used for stripped files. |
| 94 | Profiler | A moved main executable can be resolved using the supplied copy, and unavailable library mappings retain their labels. |
| 95 | Profiler | Binutils errors include the failing tool and object instead of silently producing unresolved symbols. |
| 96 | Profiler | Malformed addresses, mappings, and thread numbers produce line diagnostics, while literal thread names remain valid. |
| 97 | Picture check | Scene names that cannot be used as local capture filenames fail before files are opened. |
| 98 | Picture check | An unavailable renderer or unreadable image produces a comparison error instead of terminating the entire report. |
| 99 | Capture files | Windows long paths work for frame outputs, archive publication, and sources added to the archive. |
| 100 | Windows arcade package | The installable companion lives in the updated player kit and reads the release's own ROMs folder without a source checkout. |
| 101 | Controller input | A short stick flick reaches digital bindings even if the analogue stick is neutral again by the next poll. |
| 102 | Frame dumps | Output directories remain anchored after a working-directory change, and malformed paths are rejected before files are created. |
| 103 | Runtime restart | The relaunched desktop process keeps the original working directory and works with relative executable invocations. |
| 104 | iOS transfer | Linked subdirectories raise an error before an incomplete transfer can omit game data. |
| 105 | iOS transfer | Malformed Windows path text cannot resolve to a different audio track with replacement characters. |
| 106 | iOS transfer | A file changed after transfer planning is rejected before publishing its fingerprint. |
| 107 | iOS archive | Non-archive output cannot replace an existing iOS archive. |
| 108 | iOS archive | Missing or invalid digest records prevent an incomplete generation from replacing the previous library. |
| 109 | Source launcher | Disc compatibility comes from the recompiler's shared identification command. |
| 110 | Source launcher | Rearranged extracted discs reach the shared reader for layout validation. |
| 111 | Source launcher | Remembered disc paths with a BOM or CRLF can take the fast launch path. |
| 112 | Source launcher | Multi-configuration builds select the Release targets and require the executable before saving the chosen disc. |
| 113 | Source launcher | Missing or invalid CPU counts fall back to a usable parallel build setting. |
| 114 | Latency probe | The probe resumes automatically after a press whose frame never reaches the screen. |
| 115 | Latency probe | A manual press after the synthetic button was released no longer completes the probe's earlier measurement. |
| 116 | Boot trace | UTF-8 control-flow exports with a byte-order mark can be read. |
| 117 | Boot trace | The constructor walk stops at the table terminator. |
| 118 | Boot trace | External calls without a CFG body appear in the report instead of aborting the walk. |
| 119 | Boot trace | A requested class stage follows virtual calls inferred from the vtables it references. |
| 120 | Boot trace | An unknown class stage fails without replacing a previous report. |
| 121 | Boot trace | Reports use private staging files and remove them on failure without disturbing another writer's file. |
| 122 | Launcher build | Kit cache keys notice same-size edits even if the original write time is restored. |
| 123 | Launcher build | In-place toolchain header edits invalidate cached compiler objects. |
| 124 | Launcher build | Cancellation interrupts fingerprinting even when the digests are cached. |
| 125 | Launcher build | Escaped tool placeholders remain literals and do not declare dependencies. |
| 126 | Launcher build | Windows compiler logs at long paths are created, merged, and removed. |
| 127 | Pilot | Generated commands and route files use locale-independent numbers and can still read older decimal-comma routes. |
| 128 | Pilot | Route recording starts a new segment when a course changes with a valid kart pointer. |
| 129 | Guest diagnostics | Valid thread diagnostic times run in order even when the list includes malformed or duplicate entries. |
| 130 | Guest diagnostics | The memory diagnostic reads exactly the requested valid words, including the last word of RAM. |
| 131 | Video pacing | The first retrace deadline is published immediately and invalid rates leave a usable period. |
| 132 | Motion shader generation | Only fresh, validated SPIR-V can replace the generated motion header. |
| 133 | Motion shader generation | The generator resolves its inputs when invoked outside the checkout directory. |
| 134 | Android self-test | The runner targets and relaunches the exact debug-builder app. |
| 135 | Android self-test | A previous run's success marker cannot pass a new run. |
| 136 | Wave archive tooling | Group and entry ranges are checked within their containing wave system. |
| 137 | Wave archive tooling | Embedded WSYS text within a parsed wave system is not treated as another archive. |
| 138 | Wave archive tooling | PCM decoding works without an unrelated DOL file. |
| 139 | Wave archive tooling | Unknown formats are listed accurately and rejected by the decoder. |
| 140 | Wave archive tooling | Impossible sizes and sample rates fail before replacing an existing waveform. |
| 141 | Wave archive tooling | A filename and index shared by multiple entries produces an ambiguity error. |
| 142 | Wave archive tooling | Archive filenames containing path components and output paths aliasing inputs are rejected. |
| 143 | Wave archive tooling | A failed publication cleans up its staged waveform. |
| 144 | Launcher update | Cleanup ignores similarly named backup directories and accepts only the generated numeric staging suffixes. |
| 145 | Launcher update | Cleanup removes only regular retired launcher files and requires the executable suffix on Windows. |
| 146 | Launcher update | Retired launchers can be cleaned up beyond the Windows path limit. |
| 147 | Launcher update | The installed version is reread to block upgrades to the same version or downgrades from stale in-memory state. |
| 148 | Launcher update | An incomplete existing installation is rejected before downloading or staging an update. |
| 149 | Android APK packaging | Zero-padded version fields produce decimal Android version codes without accepting malformed releases. |
| 150 | Android APK packaging | A malformed Gradle project archive is rejected before Gradle starts. |
| 151 | Android APK packaging | Failed builds or APK validation preserve both previously published artifacts. |
| 152 | Dependency pins | Conflicting destination paths are rejected before any pinned download starts. |
| 153 | Wave archive tooling | Decoding a zero-sample ADPCM entry yields an empty waveform. |
| 154 | Hardware access trace | Indexed loads and stores resolve full signed offsets and use GPR 0 where the instruction names the register. |
| 155 | Hardware access trace | Cache operations and immediate-count string loads resolve their actual address operands. |
| 156 | Hardware access trace | Paired-single memory accesses and conditional stores appear in the report, and base updates invalidate stale known addresses. |
| 157 | Hardware access trace | Explicit writes to the small-data base registers override startup addresses during tracing. |
| 158 | Hardware access trace | A pointer read from data can be resolved when only the final address plus its displacement falls in a hardware range. |
| 159 | Hardware access trace | Functions sharing a library label retain their individual lift and replace actions in the report. |
| 160 | Analysis plans | Invalid actions, crossing or conflicting ranges, and empty ranges fail with the input line number. |
| 161 | Native analysis | The PAL plan selects PAL addresses when resolving replacement functions. |
| 162 | Native analysis | Symbol lists saved with a UTF-8 byte-order mark load in the analysis commands. |
| 163 | Native analysis | Wrapped functions are recognized as valid native bindings and their original calls remain visible to analysis. |
| 164 | Replacement check | A function's register setup cannot be combined with unrelated instructions in the next function. |
| 165 | Boot trace | An out-of-bounds vtable in the supplied symbols is rejected before its entries are read. |
| 166 | Windows launcher | Shortcut arguments preserve Unicode game IDs that contain spaces. |
| 167 | Windows launcher | Case aliases of Unicode game names and save folders are rejected during kit loading. |
| 168 | Launcher versions | Kit version files accept a UTF-8 byte-order mark while release tags retain strict matching. |
| 169 | Launcher library scan | Scan logs can be created and read beyond the Windows path limit. |
| 170 | Launcher library scan | Repeated lexical paths are deduplicated and file selections are rejected before scan work starts. |
| 171 | Native memory cards | A synchronous card operation commits its result before other guest work can observe an available slot. |
| 172 | Native memory cards | A short card read leaves the guest destination buffer intact. |
| 173 | Native memory cards | Failed creates and writes leave caller-visible file information and offsets intact. |
| 174 | Audio RAM DMA | The SDK and DSP transfer paths both mask reserved register bits and wrap copies at the end of installed audio RAM. |
| 175 | Android runtime build | Changing the merge recipe invalidates the Android runtime archive in an incremental Ninja build. |
| 176 | Android kit audit | The audit recognizes the real app's Gradle property and default form. |
| 177 | Android kit audit | The ELF architecture is verified before an archive is accepted as ARM64. |
| 178 | Android self-test packages | An x86_64 kit has an x86_64 archive root and requires its builder. |
| 179 | Android NDK packaging | Packaging selects the exact NDK revision and diagnoses missing system headers without replacing an existing kit. |
| 180 | Apple runtime archives | macOS and iOS archive merges retain the previous successful archive on tool failure or unusable output. |
| 181 | Apple runtime archives | Changes to the archive merge script rerun the macOS and iOS custom commands. |
| 182 | Windows Android builder | Only a successful create operation publishes its pending APK to the UI. |
| 183 | Windows Android builder | Changed disc files invalidate restored or newly produced APK actions. |
| 184 | Windows Android builder | Changing the working directory clears the previous build's ready state. |
| 185 | Windows Android builder | Settings use a private staging file and preserve an unrelated settings.json.new. |
| 186 | Windows Android builder | A malformed saved job count does not hide the recorded project and APK. |
| 187 | PNG texture files | Embedded NULs cannot cause a PNG load or dump to use a different file. |
| 188 | PNG texture files | Reading uses the original native filename, including a Windows name without a UTF-8 representation. |
| 189 | PNG texture files | Long Windows paths work when creating, loading, and keeping existing texture images. |
| 190 | Windows Android builder | Incomplete kits are diagnosed before setup is offered. |
| 191 | Windows Android builder | Python readiness requires the runtime files to be present alongside its installation marker. |
| 192 | Windows Android builder | Backend startup failure clears stale tool readiness and USB installation availability. |
| 193 | Windows Android builder | The build-job control passes an integer to the backend even when the UI stores a decimal value. |
| 194 | Windows Android builder | Saving the APK under a new filename reports the filename the user selected. |
| 195 | Locked-cache DMA | Valid physical, cached, and uncached MEM1 destinations all resolve to the intended DMA target. |
| 196 | Guest alarms | Negative guest epochs and offsets are treated as signed and periodic alarms retain their phase. |
| 197 | Android release workflow | A release tag that disagrees with the project version fails before the toolchain or signing steps. |
| 198 | Release checks | A CTest filter that selects no tests fails the Linux kit and ARM64 checks. |
| 199 | ARM64 build check | Invoking the smoke build without a DOL clears a previously cached DOL. |
| 200 | ARM64 build check | An explicitly missing DOL is rejected before CMake configures the build. |
| 201 | Texture packs | Texture filename case matching works in a Turkish host locale. |
| 202 | Texture packs | Relative dump folders stay anchored after the game changes its working directory. |
| 203 | Save-folder locks | Windows save directories and their lock files can be created and locked beyond the legacy path limit. |
| 204 | Windows crash reports | Instruction-fetch access violations are identified as execution faults. |
| 205 | Windows crash reports | A paging fault reports the accessed address and its underlying NTSTATUS. |
| 206 | Android USB install | The builder confirms a physical device and uses its selected serial through installation. |
| 207 | Android SDK readiness | The Android SDK must include the Ninja binary bundled with its CMake. |
| 208 | Android SDK readiness | Empty required SDK or NDK files no longer pass readiness. |
| 209 | Android APK publishing | An empty Gradle output cannot replace an existing usable APK. |
| 210 | Android APK publishing | Failed copying preserves the existing APK and any unrelated file with the previous staging name. |
| 211 | Windows release QA | Archive entries outside the selected top-level kit root are rejected. |
| 212 | Windows release QA | Empty required archive members fail the release check. |
| 213 | Windows release QA | The archive's internal version must agree with the release artifact version. |
| 214 | Windows release QA | Both Arcade launcher files are required in the package. |
| 215 | Android touch | A press and release between guest polls reaches the next digital input read once. |
| 216 | Android touch | The driving overlay clears immediately when settings, release gating, or backgrounding suppress input. |
| 217 | Linux kit smoke test | The compiler version probe must return successfully with a version. |
| 218 | Linux kit smoke test | A sample that prints the expected text but exits unsuccessfully fails the smoke test. |
| 219 | Linux kit smoke test | Shipped executables must match the architecture named by the kit. |
| 220 | Windows source build | Disc compatibility uses the shared recompiler check and accepts supported revisions with an unchecked warning. |
| 221 | Windows source build | Invalid explicit disc selections fail without opening the interactive picker. |
| 222 | Windows source build | Remembered disc paths retain significant whitespace around the filename. |
| 223 | Windows source build | Disc selections and extracted executables publish from private staging files and keep the previous file when replacement fails. |
| 224 | Windows source build | Game arguments preserve paths with trailing backslashes or embedded quotes. |
| 225 | Windows profiler | Handles for ended sample threads are retired. |
| 226 | Windows profiler | Module mappings contain complete paths beyond the former fixed buffer. |
| 227 | Launcher Dolphin discovery | Selecting an installation with its own Sys directory finds the paired DolphinTool executable. |
| 228 | Launcher Dolphin discovery | Quoted Windows PATH entries are searched. |
| 229 | Launcher Dolphin discovery | DolphinTool is detected beside Dolphin on long Windows paths. |
| 230 | Launcher disc selection | Wii WBFS files beyond the Windows path limit can be selected. |
| 231 | Launcher disc selection | An empty root sys directory does not hide a usable extracted DATA partition. |
| 232 | Vulkan preflight | Reports a failed device count query as a driver error. |
| 233 | Vulkan preflight | A failed device-list query stops before inspecting invalid handles. |
| 234 | Vulkan preflight | Device discovery retries when the driver reports that the list grew during enumeration. |
| 235 | Vulkan preflight | Repeated incomplete device responses end with a diagnostic. |
| 236 | Vulkan preflight | Older software renderers are named with their detected Vulkan version. |
| 237 | Windows cross-build check | Explicit missing or incomplete host dependencies fail before compilation. |
| 238 | Windows cross-build check | The three nested FSR3 translation units are syntax-checked. |
| 239 | MinGW release build | Missing tools and target directories are diagnosed before compiler discovery. |
| 240 | Controller runtime | Masked SI sampling interrupts coalesce and normal sampling resumes after delivery. |
| 241 | CPU framebuffer | The fallback follows the aligned VI pitch and decodes the last chroma pair of an odd-width row. |
| 242 | macOS release QA | The portable ZIP's signature, app contents, and metadata are checked against the verified disk image. |
| 243 | macOS release QA | Signature inspection cannot pass on expected text when the tool exits unsuccessfully. |
| 244 | macOS release QA | A failed filesystem scan cannot pass the kit manifest check. |
| 245 | macOS release QA | A failed architecture probe cannot pass on expected output. |
| 246 | Disc extraction | A failed main.dol read preserves any prior extracted executable. |
| 247 | Disc extraction | Output paths aliasing the input image are rejected, even after a directory change. |
| 248 | Disc extraction | Embedded NULs cannot change which disc is opened or where an executable is written. |
| 249 | Frame interpolation | A non-rigid or nonfinite camera produces a cut while valid cameras continue to blend. |
| 250 | Frame interpolation | Opposite signs on zero projection offsets do not make a world projection look like an overlay. |
| 251 | Frame interpolation | Model-jump detection works when the current view alone carries a valid projection far distance. |
| 252 | Headless launcher | Managed data-directory environment names are recognized regardless of case on Windows. |
| 253 | Headless launcher | Repeated empty Dolphin options are rejected. |
| 254 | Headless launcher | A stale Dolphin path does not prevent a game launch that does not use Dolphin. |
| 255 | Headless launcher | Setup checks Dolphin requirements for a selected game beyond the first kit. |
| 256 | Headless launcher | A game without a Dolphin input ignores unrelated Dolphin paths during setup. |
| 257 | Headless launcher | Play recognizes selected input files beyond the Windows path limit. |
| 258 | Source launchers | Executable lookup follows the active CMake generator and ignores a binary left over from another generator. |
| 259 | Source launchers | The disc tools configure without a stale DOL from an earlier build. |
| 260 | POSIX source build | Failed or empty extraction keeps the existing DOL and chosen disc. |
| 261 | POSIX source build | Private staging files leave another operation's old fixed-name temporary files alone. |
| 262 | Disc extraction | Failure cleanup preserves a files directory independently created after extraction started. |
| 263 | Disc extraction | An embedded NUL is rejected in the destination folder path. |
| 264 | iOS Simulator smoke | Each run uses and cleans up a separate test app without closing an already-running Simulator. |
| 265 | iOS Simulator smoke | Device and Simulator kits must have matching versions before compilation. |
| 266 | iOS Simulator smoke | Failed inspection and device-list commands are reported instead of being hidden by downstream checks. |
| 267 | iOS Simulator smoke | Crash reports older than the current launch are excluded. |
| 268 | Android diagnostics | A stalled logcat process stops at the deadline, with captured partial output included. |
| 269 | Android diagnostics | Logcat output uses the same bounded tail as the other diagnostic sections. |
| 270 | Android diagnostics | Logcat failures identify the failed status and retain the command's diagnostic output. |
| 271 | Arcade launcher | DOL sections extending beyond the image are rejected before the emulator starts. |
| 272 | Arcade launcher | The executable's entry point must belong to a text section. |
| 273 | Arcade launcher | The disc file table must start with its root directory. |
| 274 | Arcade launcher | The file-table entry count must fit the declared table. |
| 275 | Arcade launcher | Supported IDs are matched byte for byte, so changed-case disc IDs do not appear in the library. |
| 276 | Arcade launcher | A malformed installed SegaBoot is reported before launch and preserved on disk. |
| 277 | Arcade launcher | Dolphin can be found on PATH even when the usual Windows installation environment variables are absent. |
| 278 | Release notices | License collection reads the dependency sources selected by CMake, including overrides. |
| 279 | Release notices | Vulkan-Headers ships the full SPDX license text with its upstream summary. |
| 280 | Release notices | Empty required notices fail collection. |
| 281 | Release notices | Existing CRLF line endings are normalized without adding duplicate carriage returns. |
| 282 | DSP | Masked DMA requests do not transfer data. |
| 283 | DSP | Immediately completed DMA clears its recorded transfer length. |
| 284 | DSP | Raw accelerator writes require write enable and write full words regardless of the read format. |
| 285 | Disc verification | Misaligned DOL code and entry points are diagnosed before lifting. |
| 286 | Disc verification | Overlap between executable load ranges is reported separately from overlap in the file. |
| 287 | Disc verification | BSS that extends beyond the console's memory is reported. |
| 288 | Android CI | The two legacy build jobs use the same resolved Git revision even when the selected branch moves. |
| 289 | Android CI | Windows assembly requires exactly one matching ARM64 runtime archive for the project version. |
| 290 | Android release workflow | The correctly named nonempty release APK is checked before polling for the release. |
| 291 | Android release workflow | A release polling timeout ends without attempting an upload. |
| 292 | Windows compiler kit | Failed copying or publication leaves the previous bundle available. |
| 293 | Windows compiler kit | Successful replacement removes stale binaries and compiler resources. |
| 294 | Windows compiler kit | An output path that would overwrite the source toolchain is rejected. |
| 295 | Windows launcher | A complete installed Double Dash kit displays a direct Arcade GP and GP 2 menu button. |
| 296 | Windows launcher | The Arcade button preserves literal percent signs and other special characters in the kit path. |
| 297 | Android runtime packaging | The Java and Gradle files come from the SDL checkout selected by CMake. |
| 298 | Android runtime packaging | A missing SDL Java or wrapper prerequisite cannot replace an existing ZIP. |
| 299 | Android runtime packaging | Local Android native-build caches are excluded and the ZIP audit rejects leaks. |
| 300 | Android builder logs | A failed compiler returns diagnostics from its own command output. |
| 301 | Android builder logs | Completed commands append contiguous log sections without shared-offset overlap. |
| 302 | Android builder logs | Diagnostics can export unfinished command logs after an app restart. |
| 303 | GPU commands | An explicit zero BP mask applies to exactly one command. |
| 304 | GPU commands | Command effects use the final masked BP fields. |
| 305 | GPU commands | Only the draw-completion code signals draw done. |
| 306 | GPU interrupts | Enabling an interrupt source delivers a latched pixel event once. |
| 307 | Fatal diagnostics | A fatal error retains its original operation details when memory allocations fail. |
| 308 | Settings | Uppercase configuration names and values work under a Turkish host locale. |
| 309 | Settings | A successful save clears an earlier error from the caller's output string. |
| 310 | Arcade launcher | Truncated or invalid disc signatures are diagnosed for otherwise recognized Arcade IDs. |
| 311 | Arcade launcher | An unaligned executable entry point is rejected. |
| 312 | Arcade launcher | A file-table root claiming a parent is rejected. |
| 313 | Arcade inventory | The JSON report identifies ready, missing, and malformed SegaBoot files. |
| 314 | Native command line | The help option succeeds without opening or creating the data folder. |
| 315 | Native command line | Unknown options are diagnosed before loading or writing game data. |
| 316 | Native command line | Headless and offscreen modes cannot be combined. |
| 317 | Native command line | Benchmark and replay modes reject extra positional arguments. |
| 318 | Native command line | A disc filename starting with a hyphen can follow the options separator. |
| 319 | Android emulator smoke | A textual launch timeout fails immediately even when ADB exits successfully. |
| 320 | Android emulator smoke | Already available results can be read before the runner sleeps. |
| 321 | Android emulator smoke | Logcat is collected when other failure diagnostics are unavailable. |
| 322 | Vertex arrays | Indexed vertices and XF loads use the device's eight-bit stride, including restored FIFO snapshots. |
| 323 | Vertex arrays | Per-vector NBT loads accept valid vectors at the end of main memory. |
| 324 | Launcher JSON | A leading UTF-8 byte-order mark is accepted without offsetting subsequent diagnostics. |
| 325 | Launcher metadata | Carriage-return-only and mixed-line-ending kit metadata can be read. |
| 326 | Linux shortcuts | Leading and trailing spaces in desktop-entry values survive serialization. |
| 327 | CI compiler diagnostics | GCC and Clang messages can be annotated without a column value. |
| 328 | CI compiler diagnostics | clang-cl diagnostics can be annotated without a numeric MSVC error code. |
| 329 | CI compiler diagnostics | MSBuild-relative sources resolve using the project path instead of the captured indentation. |
| 330 | CI compiler diagnostics | Bracketed message details are preserved when they are not a project suffix. |
| 331 | Windows idle waits | A failed precise timer falls back to a wakeable wait or coarse sleep. |
| 332 | Windows scheduling | High-priority threads reuse a multimedia registration and release it on demotion. |
| 333 | Windows batch launchers | Play, update, and Arcade preserve the child exit code after the error prompt. |
| 334 | Windows frame dumps | Long output directories reserve the first and subsequent frame indexes. |
| 335 | Windows runtime files | Reading and atomically replacing a file works beyond the legacy path limit. |
| 336 | Windows runtime files | The runtime can rename long paths using an ordinary filesystem pathname. |
| 337 | Windows settings | Settings at a long path can be reloaded and repaired while preserving the original backup. |
| 338 | Native startup | Failed log rotation preserves the old diagnostic file. |
| 339 | Native startup | An unusable disc leaves a queued save restore intact for the next valid launch. |
| 340 | Controller routing | Menu-owned analogue inputs are available for binding and stay out of gameplay until release. |
| 341 | Android keyboard | Key events after foregrounding are accepted in the same SDL poll. |
| 342 | Timing comparison | Audio RMS windows share the capture's sample clock even when the search begins between two windows. |
| 343 | Timing comparison | A search window must contain exactly two times. |
| 344 | Timing comparison | Invalid event occurrences are reported before capture processing. |
| 345 | Timing comparison | Multiple frames assigned to one retrace receive a specific index diagnostic. |
| 346 | Timing comparison | A report cannot replace input metadata through its path or an alias. |
| 347 | Timing comparison | A numerically unrepresentable report produces a data error instead of escaping with a traceback. |
| 348 | Latency probe | Running means and extrema retain the expected values with constant-size storage. |
| 349 | Settings | Malformed UTF-16 within a device name rejects the affected line without mistaking it for a legitimate replacement character. |
| 350 | Static data analysis | Absent or truncated startup tables are identified explicitly. |
| 351 | Static data analysis | Reassigned small-data registers use the new address during reference tracing. |
| 352 | Static data analysis | Chained immediate OR operations retain the previously calculated address bits. |
| 353 | Static data analysis | Loads and stores that update their base carry the updated address into following instructions. |
| 354 | Static data analysis | Volatile register references stop at indirect calls. |
| 355 | Static data analysis | A register move passes along the known address. |
| 356 | Linux packaging | Incomplete Zig toolchain installations are rejected before CMake setup. |
| 357 | Linux packaging | Changing Zig's installation or executable invalidates compiler artifacts from the old toolchain. |
| 358 | Renderer depth | Resolved EFB depth images are valid sources for FSR and pixel-probe transfers. |
| 359 | Renderer depth | Pixel probes read packed 24-bit depth accurately and ignore unused padding. |
| 360 | Matrix comparison | A truncated DOL instruction cannot be read across a section boundary. |
| 361 | Matrix comparison | A load outside the synthetic matrices produces an instruction and address diagnostic. |
| 362 | Matrix comparison | The verifier handles the zero-extended low-immediate OR instruction. |
| 363 | Matrix comparison | The matrix command check runs without a Vulkan device. |
| 364 | Picture comparison | An unsuccessful native render preserves the previous picture. |
| 365 | Picture comparison | A malformed Dolphin image cannot replace the previous rendered picture. |
| 366 | Picture comparison | Subprocess cleanup has bounded waits for termination and forced termination. |
| 367 | iOS kit packaging | CMake flags can be supplied without spelling out the optional SDK selector. |
| 368 | iOS kit packaging | Relative MoltenVK paths resolve before CMake consumes them. |
| 369 | iOS kit packaging | Failed architecture inspection and missing ARM64 slices stop the build. |
| 370 | iOS kit packaging | Failed thinning preserves the cached Simulator slice. |
| 371 | iOS kit packaging | Publication requires an ARM64 runtime archive with the requested SDK flags. |
| 372 | Audio sample counter | A first read or watch-preserving register write publishes the next sample deadline to the poll clock. |
| 373 | Audio sample counter | Reads at time-base zero start a valid sample watch. |
| 374 | Picture capture | Interrupted captures keep the previous FIFO and primitive index. |
| 375 | Picture capture | A failed FIFO publication restores the previous primitive index. |
| 376 | Native FIFO capture | Writes the primitive index atomically and reports publication errors. |
| 377 | Picture comparison | Rejects invalid scene tolerances and environment entries before capture. |
| 378 | Picture comparison | Rejects nonpositive process timeouts before launching a renderer. |
| 379 | Picture comparison | Report links handle Unicode, whitespace and reserved characters in image names. |
| 380 | Picture comparison | Oversized decoded images produce a readable comparison error. |
| 381 | Picture comparison | Failure to save comparison images is reported at the affected scene. |
| 382 | macOS packaging | Requires the MoltenVK library and third-party notices before building. |
| 383 | macOS packaging | Requires both ARM64 and x86-64 slices in the bundled MoltenVK library. |
| 384 | macOS packaging | Rejects iOS kits built for a different Qilin version. |
| 385 | macOS packaging | Rejects device kits that advertise Simulator SDK settings or use the wrong runtime architecture. |
| 386 | Windows profiler | Enumerates module ranges beyond the first 1,024 modules. |
| 387 | Profiler | Assigns samples from excess threads to a named overflow bucket. |
| 388 | Picture comparison | Accepts a valid one-frame Dolphin dump when Dolphin exits successfully. |
| 389 | Picture comparison | Reports a blocked output directory before starting the renderers. |
| 390 | Picture comparison | Reports failures preparing a capture in the scene report and continues. |
| 391 | Picture comparison | Reports unreadable renderer settings in the scene report and continues. |
| 392 | Picture capture | Publishes a complete capture even when the game exits while writing the final index. |
| 393 | Picture comparison | Rejects malformed scene collections before processing any entries. |
| 394 | Picture comparison | Requires real booleans for slow scenes and scenes requiring saved data. |
| 395 | macOS packaging | Checks that both staged downloads are populated before changing the existing release files. |
| 396 | macOS packaging | Restores the previous ZIP if publishing its matching DMG fails. |
| 397 | macOS packaging | Preserves and reports a recovery copy if the previous ZIP cannot be restored. |
| 398 | DVD drive | Rejects duplicate asynchronous reads without overwriting the active or queued request. |
| 399 | DVD drive | Rejects synchronous reads on a block that already has an outstanding request. |
| 400 | DVD drive | Keeps an open file's details intact when another open is attempted on its active block. |
| 401 | DVD drive | Reports busy while a transfer's completion callback runs. |
| 402 | ARAM DMA | MMIO transfers stay busy and withhold their interrupt until the calibrated deadline. |
| 403 | ARAM registers | The hardware mode register stays ready when written. |
| 404 | ARAM registers | The refresh register starts at the hardware default. |
| 405 | ARAM registers | Info writes discard reserved bits. |
| 406 | ARAM registers | Refresh writes discard reserved bits. |
| 407 | Audio DMA | Changing rates mid-buffer retains samples, fractional progress and the updated completion deadline. |
| 408 | Audio interface | Volume writes keep only the two channel values. |
| 409 | Audio DMA | GameCube source-high writes keep only the ten address bits. |
| 410 | Linux release smoke | Detects additional hidden entries at the release archive root. |
| 411 | Linux release smoke | Requires each named kit file to have content. |
| 412 | Linux release smoke | Compares the installed kit version against the release version. |
| 413 | Linux release smoke | Reports a failed manifest filesystem scan. |
| 414 | Linux Zig packaging | Copies symlink targets into staging before pruning the bundled toolchain. |
| 415 | Linux Zig packaging | Keeps exact paths for notices with whitespace. |
| 416 | Linux release smoke | Rejects a release with symlinked Zig files. |
| 417 | Controller history | Reads and updates records in Windows save folders beyond the Win32 path limit. |
| 418 | Controller mapping | Skips a directory named gamecontrollerdb.txt during mapping discovery. |
| 419 | Controller mapping | Reports a local mapping only if SDL accepts its hint. |
| 420 | Native FIFO capture | Validates timed memory triggers before reading a guest word. |
| 421 | Native FIFO replay | Rejects missing frame headers and offsets that overflow the file format. |
| 422 | Native FIFO replay | Rejects truncated or oversized register banks. |
| 423 | Native FIFO replay | Rejects command data that points into the log header. |
| 424 | Native FIFO replay | Rejects an update table that points into the log header. |
| 425 | Native FIFO replay | Rejects memory updates scheduled past the end of the command stream. |
| 426 | Native FIFO replay | Applies memory changes at their recorded command offsets. |
| 427 | Native FIFO replay | Restores initial captured memory on each pass. |
| 428 | Native FIFO replay | Reports memory updates that split a command. |
| 429 | Native FIFO replay | Reports a final command that ends partway through its operands. |
| 430 | FIFO benchmark | Runs the CPU recording benchmark without a Vulkan device. |
| 431 | FIFO benchmark | Rejects zero, negative and overflowing repetition counts. |
| 432 | Native FIFO capture | Streams a complete FIFO to a sibling temporary before replacing the previous capture. |
| 433 | Atomic file storage | A failed streaming writer leaves the previous file intact. |
| 434 | Atomic file storage | A streaming writer that throws releases the file and removes the temporary. |
| 435 | FIFO cutter | Rejects commands, update tables and update data that overlap the log header. |
| 436 | FIFO cutter | Orders memory updates by command offset and keeps the original order of writes at equal offsets. |
| 437 | FIFO cutter | Checks a display-list record against its command bytes before inlining the list. |
| 438 | FIFO cutter | Prevents a cut from replacing the original capture or primitive index. |
| 439 | FIFO cutter | Publishes the completed cut atomically and preserves a previous output if publication fails. |
| 440 | FIFO cutter | Requires the XFB copy entry to be the last record in the primitive index. |
| 441 | Windows packaging | Resolves a relative LLVM-MinGW root before invoking the cross compiler. |
| 442 | Windows packaging | Requires a successful resource-directory query from the cross compiler. |
| 443 | Windows packaging | Checks that the staged compiler ships the resource version selected for the build. |
| 444 | Windows packaging | Copies linked headers and libraries into the trimmed toolchain. |
| 445 | Windows packaging | Rejects an empty compiler builtins archive before replacing the toolchain. |
| 446 | Timing analysis | Capture metadata cannot override the frame index derived from its files. |
| 447 | Timing analysis | Requires unambiguous file and retrace column headers in capture indexes. |
| 448 | Timing analysis | Rejects incomplete or extra CSV cells and reports the row when a retrace cannot be parsed. |
| 449 | Timing analysis | Rejects malformed ROI and RGB settings with the affected detector field. |
| 450 | Timing analysis | Compares integer channel differences against the exact configured tolerance. |
| 451 | Timing analysis | Names the frame when the image exceeds the decoder's size limit. |
| 452 | Timing analysis | Evaluates RMS onset thresholds exactly at the sampled signal boundary. |
| 453 | Timing analysis | Names the audio file when its WAV header ends prematurely. |
| 454 | Timing analysis | Reports missing events in the order they first occur in the interval definitions. |
| 455 | Controller emulation | Starts in full-resolution analog trigger mode. |
| 456 | Controller emulation | Preserves guest status padding when returning an error. |
| 457 | Controller sampling | Applies the requested sampling rate within the supported range. |
| 458 | Controller sampling | Uses the active PAL or EuRGB60 field cadence. |
| 459 | Controller sampling | Publishes a fresh deadline when sampling starts or resumes. |
| 460 | Launcher | Keeps each native file or folder chooser's options and destination alive until it completes. |
| 461 | Launcher | Prevents overlapping native file and folder choosers. |
| 462 | Launcher | Discards late chooser callbacks after the launcher window closes. |
| 463 | Launcher | Treats cancellation separately from a system dialog failure. |
| 464 | Launcher | Opens choosers in the previous folder, including long Windows paths. |
| 465 | Guest threads | Self-cancellation retains the cancellation sentinel for a joining thread. |
| 466 | Guest threads | A detached thread leaves the join result untouched when it exits. |
| 467 | Guest threads | Waking an empty queue checks for a pending higher-priority switch. |
| 468 | Guest threads | Resuming a thread with a zero suspend count leaves the current schedule intact. |
| 469 | Guest threads | Suspending an already suspended thread does not trigger a deferred switch. |
| 470 | Guest threads | Partially resuming a thread keeps the switch deferred until it is runnable. |
| 471 | Guest threads | Interrupt callbacks finish before a yield can switch threads. |
| 472 | Guest threads | Self-suspension from an interrupt callback defers its switch until the callback completes. |
| 473 | Guest threads | A sleeping guest thread switches after the active interrupt callback returns. |
| 474 | Android Windows packaging | Requires the Gradle build definitions and wrapper in the player kit. |
| 475 | Android Windows packaging | Requires the runtime headers and USA plan used during the rebuild. |
| 476 | Android Windows packaging | Rejects empty or malformed Windows executables. |
| 477 | Android Windows packaging | Rejects DLLs supplied in place of executable tools. |
| 478 | Android Windows packaging | Requires x64 machine type for native Windows tools. |
| 479 | Android Windows packaging | Accepts the setup GUI built as an AnyCPU executable. |
| 480 | Android setup | Checks that the Java compiler and runtime are populated before reporting readiness. |
| 481 | Android setup | Checks that local kit tools and the runtime archive have content. |
| 482 | Android setup | Requires a compiler for the pinned NDK's actual host platform. |
| 483 | Android setup | Validates the extracted JDK before publishing its managed installation folder. |
| 484 | Android setup | Validates the extracted SDK manager before publishing its managed installation folder. |
| 485 | Arcade launcher | Includes hidden ISO and GCM images in library inventory. |
| 486 | Arcade launcher | Rejects oversized arcade file tables before allocating a read buffer. |
| 487 | Arcade launcher | Rejects empty or unterminated file table names. |
| 488 | Arcade launcher | Checks that directory entries stay inside their actual parents. |
| 489 | Arcade launcher | Rejects unknown file table entry types. |
| 490 | Arcade launcher | Rejects files whose recorded extents run beyond the disc image. |
| 491 | Capture archive | Disallows member names with characters Windows cannot extract as file names. |
| 492 | Capture archive | Disallows components that lose trailing dots or spaces on extraction. |
| 493 | Capture archive | Disallows names reserved for Windows devices, including names with extensions. |
| 494 | Multi-game launcher | Uses the selected game's input preparation policy after a library selection. |
| 495 | Multi-game launcher | Routes an image drop to a game that can prepare its format. |
| 496 | Multi-game launcher | Recognizes a nested extracted-disc marker supported by a later kit. |
| 497 | Multi-game launcher | Recognizes a Dolphin installation used by a later game in a mixed kit. |
| 498 | Multi-game launcher | Preflights unsupported Wii images against format-compatible kits before unpacking. |
| 499 | Source release safeguards | Includes GCZ images in the local-disc exclusion rules. |
| 500 | Source release safeguards | Detects supported disc filenames with mixed-case extensions. |
| 501 | Source release safeguards | Detects Android signing keys and generated native-build output. |
| 502 | Source release safeguards | Evaluates repository ignore rules without inheriting the machine's global exclusions. |
| 503 | Audio interface | Schedules an interrupt at the programmed sample-counter comparison. |
| 504 | Audio interface | Latches a comparison while audio interrupts are masked. |
| 505 | Audio interface | Clears a pending audio interrupt when software writes the acknowledgment bit. |
| 506 | Audio interface | Applies effective OS interrupt mask changes to the audio interrupt gate. |
| 507 | Audio interface | Recomputes a pending sample deadline when the stream clock changes rate. |
| 508 | Audio interface | Handles comparison targets across sample-counter wraparound. |
| 509 | Android setup | Ordinary build and install subprocesses receive EOF on standard input. |
| 510 | Android setup | Streams normal build output in buffered lines, including its last partial line. |
| 511 | Android setup | Bounds the licence transcript while retaining prompts with no newline. |
| 512 | Android APK build | Requires a new Gradle result before publishing an APK. |
| 513 | Android APK build | Rejects redirected Gradle output directories and linked APK outputs. |
| 514 | Android APK build | Streams large kit files into the existing fingerprint format. |
| 515 | Android APK build | Streams large generated files into the existing resume fingerprint format. |
| 516 | Player launcher | Keeps relative disc paths anchored when the build or game starts in another working directory. |
| 517 | Player launcher | Remembers new asynchronous GUI selections with stable absolute paths. |
| 518 | Windows source launcher | Preserves the caller's working directory when invoking Play or Update from another folder. |
| 519 | Windows source launcher | Reports a missing explicit disc before configuring or building. |
| 520 | Windows source launcher | Resolves remembered relative paths against the checkout and recognizes extracted system markers. |
| 521 | POSIX source launcher | Resolves remembered relative disc paths against the checkout from any working directory. |
| 522 | POSIX source launcher | Accepts an extracted disc's system folder or metadata file as an input path. |
| 523 | Disc file table | Rejects a nonzero root parent in the disc's file system table. |
| 524 | Extracted discs | Uses a valid legacy root directory when files is occupied by a regular file. |
| 525 | Extracted discs | Reports a missing files or root directory before opening the listed files. |
| 526 | Extracted discs | Rejects a regular file where the disc declares a directory, including an empty directory. |
| 527 | Profile reporting | Reads profiles saved with a UTF-8 byte-order mark. |
| 528 | Profile reporting | Rejects duplicate executable base records. |
| 529 | Profile reporting | Rejects trailing fields in executable base and sample records. |
| 530 | Profile reporting | Reports a stalled symbol tool by name and file. |
| 531 | Profile reporting | Resolves samples inside a function even when an intervening narrow symbol has ended. |
| 532 | Windows profile reporting | Resolves a missing recorded executable to the matching local copy. |
| 533 | Windows profile reporting | Keeps the guessed executable range from covering separately recorded modules. |
| 534 | Texture cache | Accounts for the enlarged pixels of a texture-pack replacement. |
| 535 | Texture cache | Enforces the byte limit even when the cache contains fewer than 65 textures. |
| 536 | GPU readback | Waits for in-flight ticket callbacks before freeing their renderer context. |
| 537 | GPU readback | Reports cancellation if renderer teardown interrupts a CPU readback. |
| 538 | Windows Android builder | Detects an APK replaced between the build result and process completion. |
| 539 | Windows Android builder | Persists the APK's size and modification time across restarts. |
| 540 | Windows Android builder | Invalidates Save and USB installation for a changed or empty APK. |
| 541 | Windows Android builder | Rechecks a selected APK after dialogs and preserves an existing export if the source changes. |
| 542 | Windows Android builder | Restores a nonempty APK from settings saved before APK stamps were tracked. |
| 543 | Android native build | Stops slower sibling compiles when any worker reports a failure. |
| 544 | Android native build | Preserves cancellation and stops before scheduling another batch or linking. |
| 545 | Android native build | Publishes compilation progress in increasing order. |
| 546 | Android native build | Requires a nonempty object before adding it to the cache. |
| 547 | Android native build | Requires a nonempty linked library before publication. |
| 548 | Texture packs | Releases the original oversized image allocation during downsampling. |
| 549 | Texture packs | Budgets the allocated capacity of loaded replacement textures. |
| 550 | Pipeline seed | Rejects serialized key fields the renderer cannot use. |
| 551 | Pipeline seed | Can recover the complete record prefix before an invalid key. |
| 552 | Pipeline seed | Prevents output from replacing a journal or a filesystem alias for it. |
| 553 | Pipeline seed | Accepts generated headers saved with a UTF-8 byte-order mark. |
| 554 | Pipeline seed | Rejects duplicate records in an existing generated seed. |
| 555 | Shader tooling | Checks that SPIR-V uses a supported version encoding. |
| 556 | Shader tooling | Rejects entry points with absent or out-of-range identifiers. |
| 557 | Shader tooling | Verifies the expected pipeline stage in compiled and generated shaders. |
| 558 | Shader tooling | Rejects unrelated C++ content in generated shader headers. |
| 559 | Shader tooling | Times out stalled compiler invocations and identifies the affected variant. |
| 560 | Shader tooling | Stages generated files without exceeding the destination filesystem's basename limit. |
| 561 | Windows Android setup | Requires the Python socket and SSL extensions and their runtime DLLs before reusing a cache. |
| 562 | Windows Android setup | Runs an isolated import probe for a staged Python runtime. |
| 563 | Windows Android setup | Terminates an unresponsive interpreter probe at its deadline. |
| 564 | Windows Android setup | Preserves the current interpreter when a staged runtime fails validation. |
| 565 | Windows launcher updates | Applies case-insensitive Windows environment lookups to managed installations. |
| 566 | Windows launcher updates | A canceled update returns to the existing offer and can be retried. |
| 567 | Android release packaging | Retains the base release's version code for development builds. |
| 568 | Android release packaging | Recognizes an untagged numeric commit abbreviation as a development version. |
| 569 | Android release packaging | Rejects empty or missing APKs before replacing the published files. |
| 570 | Android release packaging | Verifies alignment of the emulator APK along with the ARM APK. |
| 571 | Android release packaging | Requires a valid emulator APK signature even for an unsigned ARM release. |
| 572 | DOL analysis | Rejects overlapping virtual address ranges in executable sections. |
| 573 | DOL analysis | Rejects executable sections whose stored bytes overlap in the file. |
| 574 | DOL analysis | Rejects a header with no mapped sections. |
| 575 | DOL analysis | Rejects a BSS range that wraps past the address space. |
| 576 | DOL analysis | Regenerates cached analysis after the DOL or its analyzer changes. |
| 577 | DOL analysis | Regenerates analysis after finding an invalid cache. |
| 578 | DOL analysis | Disallows analysis caches that alias the DOL or analyzer. |
| 579 | DOL analysis | Validates function and call ranges before storing control-flow analysis. |
| 580 | DOL analysis | Disallows empty disassembly results from a successful analyzer process. |
| 581 | DOL analysis | Reads disassembly columns separated by tabs or spaces. |
| 582 | DOL analysis | Reports the line number of an incomplete instruction row. |
| 583 | Link map analysis | Accepts uppercase hexadecimal addresses in linker tables. |
| 584 | Link map analysis | Preserves archive member names after mixed whitespace. |
| 585 | Link map analysis | Skips column headings in the linker symbol table. |
| 586 | DOL register analysis | Follows absolute calls to the register initializer. |
| 587 | DOL register analysis | Reconstructs small-data addresses with signed low-half immediates. |
| 588 | DOL register analysis | Stops when a register initializer points outside text sections. |
| 589 | Memory cards | Refreshes metadata from a restored GCI file on remount while preserving its directory number. |
| 590 | Memory cards | Compares filenames up to the SDK's bounded terminator and rejects longer aliases. |
| 591 | Memory cards | Invalidates prior handles when either open entry point fails on a reused file-info block. |
| 592 | Android archive extraction | Rejects duplicate entries before writing files. |
| 593 | Android archive extraction | Rejects case aliases for both files and parent directories. |
| 594 | Android archive extraction | Rejects a path used as both a file and directory. |
| 595 | Android archive extraction | Recognizes ZIP directory entries ending in backslashes. |
| 596 | Android archive extraction | Opens source archives at extended-length Windows paths. |
| 597 | DOL data analysis | Continues searching for the ROM copy table after a false signature. |
| 598 | DOL data analysis | Verifies that ROM copy sources lie within mapped executable sections. |
| 599 | DOL data analysis | Requires the ROM copy table's terminating record. |
| 600 | DOL data analysis | Rejects clear ranges that wrap past the address space. |
| 601 | DOL data analysis | Reconstructs addresses formed with OR-immediate-shifted instructions. |
| 602 | DOL data analysis | Tracks indexed stores without invalidating the source register. |
| 603 | DOL data analysis | Invalidates the result register when an indexed integer load overwrites it. |
| 604 | DOL data analysis | Tracks the new base address of an indexed update-form access. |
| 605 | DOL data analysis | Keeps general-register values after indexed floating-point loads. |
| 606 | DOL data analysis | Identifies the function and address when its instruction range extends beyond the DOL. |
| 607 | DOL data analysis | Ends referrer lookups when a link map contains a cycle. |
| 608 | DOL data analysis | Requires the full data symbol to fit inside its destination section. |
| 609 | DOL data analysis | Requires vtable addresses and sizes to align to complete words. |
| 610 | DOL data analysis | Checks the reserved header word before recognizing a virtual table. |
| 611 | DOL analysis | Preserves the previous cache when its DOL or analyzer changes during analysis. |
| 612 | Android launcher | Defers build results until the launcher is visible after resume or recreation. |
| 613 | Android launcher | Suppresses a duplicate game activity if Play is pressed twice. |
| 614 | Android launcher | Keeps a restart request until a foreground restart can proceed. |
| 615 | Android launcher | Checks that the selected disc is still available before Play starts the game. |
| 616 | Native matrices | Reads input matrices through the uncached guest memory view. |
| 617 | Native matrices | Reads linked view matrices through the uncached guest memory view. |
| 618 | Native matrices | Reads particle iterators through the uncached guest memory view. |
| 619 | Native matrices | Reads depth nodes through the uncached guest memory view. |
| 620 | Native matrices | Keeps drawing context local to the guest host thread. |
| 621 | Native matrices | Restores the previous drawing context if a wrapper unwinds. |
| 622 | Controller emulation | Writes PADRead status arrays through the uncached guest memory view. |
| 623 | Controller emulation | Writes steering error bytes passed through the uncached guest memory view. |
| 624 | ARAM | Updates caller-owned ARAlloc block tables through the uncached guest memory view. |
| 625 | EXI | Writes device identifier results through the uncached guest memory view. |
| 626 | Android USB setup | Prefers the managed platform tools when a usable ADB is available there. |
| 627 | Android USB setup | Uses ADB from an external platform-tools-only SDK. |
| 628 | Windows Android builder | Enables USB installation independently of compiler SDK readiness. |
| 629 | Android USB setup | Reports a missing or empty ADB before attempting a command. |
| 630 | Android game controls | Opens in-game settings from the Android system Back gesture. |
| 631 | Android game controls | Forwards gamepad and mouse Back input to SDL. |
| 632 | Android game controls | Requires a matching non-canceled keyboard Back press and release. |
| 633 | Android game controls | Clears incomplete keyboard Back presses when the activity pauses. |
| 634 | Recompiler CLI | Rejects options that the selected command cannot use. |
| 635 | Recompiler CLI | Rejects repeated options, including both names for the same output option. |
| 636 | Recompiler CLI | Accepts a filename beginning with a dash after the positional delimiter. |
| 637 | Recompiler CLI | Includes the original token when a numeric option is invalid. |
| 638 | Recompiler CLI | Rejects conflicting plan options before starting lift analysis. |
| 639 | Recompiler CLI | Preserves the previous listing if the input changes during disassembly. |
| 640 | Recompiler CLI | Keeps the previous control-flow JSON readable until its replacement is complete. |
| 641 | Recompiler CLI | Protects the input DOL when a generated file would alias it. |
| 642 | Recompiler CLI | Protects the supplied plan when a generated file has the same path. |
| 643 | Recompiler CLI | Loads build-specific plans under Unicode directory names. |
| 644 | Disc identification CLI | Accepts dash-prefixed input paths after the positional delimiter. |
| 645 | Disc identification CLI | Returns the missing-build-value diagnostic in its JSON contract. |
| 646 | Disc identification CLI | Reports repeated options through its JSON contract. |
| 647 | Manual Android build | Prefers a complete SDK when the first environment path is partial. |
| 648 | Manual Android build | Does not require ADB to compile with an otherwise complete SDK. |
| 649 | Manual Android build | Checks the release of an explicitly supplied standalone NDK. |
| 650 | Manual Android build | Verifies standalone NDK host tools and CMake files before creating a project. |
| 651 | Manual Android build | Checks managed NDK release metadata inside the installation. |
| 652 | SRAM | Sets the PAL video-standard field on PAL startup. |
| 653 | SRAM | Stores PAL60 in the NTD byte used by the SDK. |
| 654 | SRAM | Publishes committed audio and display fields to host settings. |
| 655 | SRAM | Leaves uncommitted SRAM edits local to the guest. |
| 656 | SRAM | Normalizes reserved Game Boy Player modes passed to the setter. |
| 657 | SRAM | Normalizes reserved Game Boy Player modes written through a raw SRAM commit. |
| 658 | Desktop launcher | Uses the created window's actual content scale. |
| 659 | Desktop launcher | Refreshes text and controls when SDL reports a display-scale change. |
| 660 | Desktop launcher | Recomputes the minimum window size when display scaling changes. |
| 661 | Desktop launcher | Recalculates scaled styles from their original sizes. |
| 662 | Desktop launcher | Accounts for framebuffer scaling to keep Retina controls at ordinary size. |
| 663 | Desktop launcher | Keeps the last usable scale when SDL temporarily reports an invalid one. |
| 664 | Hardware access analysis | Handles whitespace between disassembly operands. |
| 665 | Hardware access analysis | Interprets hexadecimal immediates and signed hexadecimal displacements. |
| 666 | Hardware access analysis | Reconstructs addresses formed by OR-immediate-shifted instructions. |
| 667 | Hardware access analysis | Tracks updated register bases after indexed or quantized memory accesses. |
| 668 | Hardware access analysis | Resolves static pointers loaded through an update-form word instruction. |
| 669 | Hardware access analysis | Clears volatile-register knowledge across absolute conditional calls. |
| 670 | Hardware access analysis | Stops backward tracing at gaps in the instruction listing. |
| 671 | Hardware access analysis | Handles an out-of-range register token without treating it as a destination. |
| 672 | Hardware access analysis | Keeps the table header valid when no hardware accesses are present. |
| 673 | Android APK packaging | Checks the SDK tools before any downloads or output staging. |
| 674 | Android APK packaging | Checks the NDK toolchain before any downloads or output staging. |
| 675 | Android APK packaging | Checks Zig input before any downloads or output staging. |
| 676 | Android APK packaging | Requires a native ARM64 runtime link before building the corresponding APK. |
| 677 | Android APK packaging | Requires a native x86-64 runtime link before building the emulator APK. |
| 678 | Controller joining | Assigns player ports in qualifying input order during a single SDL poll. |
| 679 | Desktop launcher | Retries in a software window if the renderer fails after Vulkan window creation. |
| 680 | Desktop launcher | Reports the original and fallback renderer failures together. |
| 681 | DOL loader | Opens executables beyond the traditional Win32 path limit. |
| 682 | Recompiler CLI | Disassembles raw instruction listings from extended-length Windows paths. |
| 683 | Recompiler CLI | Reads lift plans at extended-length Windows paths. |
| 684 | Recompiler CLI | Creates and populates lift output directories beyond the Win32 path limit. |
| 685 | DOL loader | Rejects two executable sections whose stored file ranges overlap. |
| 686 | Lift plans | Accepts a UTF-8 byte-order mark in both the recompiler and the analysis reader. |
| 687 | Lift plans | Rejects address fields wider than eight hexadecimal digits consistently. |
| 688 | Native replacement analysis | Follows an address constant copied to another register. |
| 689 | Native replacement analysis | Recognizes pointer constants completed by shifted and unshifted OR immediates. |
| 690 | Native replacement analysis | Discards a saved pointer fragment when a load overwrites its register. |
| 691 | Native replacement analysis | Discards volatile pointer fragments across calls. |
| 692 | Native replacement analysis | Clears pointer fragments across unconditional branches. |
| 693 | Native replacement audit | Reports direct calls into dropped functions. |
| 694 | Native replacement audit | Reports code and data references into dropped functions. |
| 695 | Native replacement audit | Refuses a report path that aliases an input file. |
| 696 | Native replacement audit | Publishes through private staging without disturbing another writer's temporary. |
| 697 | Native replacement analysis | Ignores disabled table entries in line and block comments. |
| 698 | Native replacement analysis | Reports a missing source directory instead of treating its tables as empty. |
| 699 | Symbol analysis | Accepts comments indented with whitespace. |
| 700 | Symbol analysis | Gives a line-specific diagnostic for invalid symbol address or size fields. |
| 701 | Symbol analysis | Rejects symbols whose range wraps past the guest address space. |
| 702 | Android touch controls | Discards held controls and queued presses when the overlay cancels a gesture. |
| 703 | Android runtime packaging | Rejects cached build ABI metadata that conflicts with the target kit. |
| 704 | Android runtime packaging | Rejects missing or empty runtime archives before replacing an output ZIP. |
| 705 | Android runtime packaging | Checks the machine type of all native tools against the selected ABI. |
| 706 | Android runtime packaging | Rejects ELF object files offered as executable tools. |
| 707 | Android runtime packaging | Rejects malformed or incompatible ELF class and byte-order headers. |
| 708 | Windows launcher | Uses installed fallback glyphs for Japanese, Chinese and Korean text while retaining the primary interface font. |
| 709 | Arcade launcher | Chooses the newest complete managed Dolphin installation by numeric release and revision. |
| 710 | Arcade launcher | Recognizes Dolphin in a nested ARM64 installation folder. |
| 711 | Arcade launcher | Accepts an explicit installation folder in place of an executable path. |
| 712 | Arcade launcher | Reports an incomplete explicitly selected installation without choosing another emulator. |
| 713 | Audio DMA | Emits already-played stereo samples when a DMA transfer stops. |
| 714 | Audio DMA | Preserves the elapsed portion of the active audio buffer when the DSP resets. |
| 715 | macOS launcher icon | Ships the 1024-pixel representation needed for a 512-point Retina icon. |
| 716 | Launcher icons | Renders icons faster with identical supersampled pixels at existing sizes. |
| 717 | Desktop launcher | Preserves long UTF-8 paths pasted into the fallback file field. |
| 718 | Desktop launcher | Prevents a manual file selection from submitting whitespace alone. |
| 719 | Desktop launcher | Displays and distinguishes full paths for library copies with identical basenames. |
| 720 | Guest reset | A guest shutdown runs reset callbacks and finalizes the process before closing. |
| 721 | Guest reset | Invokes a reset callback once per phase if its registration is repeated. |
| 722 | FSR 3 tooling | Rejects a compiler archive with an empty staged executable. |
| 723 | FSR 3 tooling | Rejects an empty cached DXC executable. |
| 724 | FSR 3 tooling | Terminates stalled DXC compilation and identifies the shader pass. |
| 725 | FSR 3 tooling | Times out stalled SPIR-V validation before replacing generated headers. |
| 726 | FSR 3 tooling | Requires a representable 32-bit integer format for atomic storage images. |
| 727 | FSR 3 tooling | Rejects storage-write rewrites that would overflow the SPIR-V ID range. |
| 728 | FSR 3 tooling | Uses the selected compute entry point's own local workgroup size. |
| 729 | FSR 3 tooling | Rejects contradictory workgroup declarations. |
| 730 | FSR 3 tooling | Rejects a workgroup with a zero dimension. |
| 731 | FSR 3 tooling | Rejects a generated shader with multiple compute entry points. |
| 732 | FSR 3 tooling | Checks agreement between resource pointers and variable storage classes. |
| 733 | FSR 3 tooling | Rejects image resources without a definite descriptor type. |
| 734 | FSR 3 tooling | Rejects unterminated SPIR-V debug names before emitting resource metadata. |
| 735 | iOS icon | Generates the 1024-pixel icon faster with identical RGB output. |
| 736 | Android restart | Publishes the complete restart marker atomically after finalization. |
| 737 | Android restart | Reports an unwritable restart marker instead of promising the game will reopen. |
| 738 | Motion shaders | Checks all three committed shaders offline. |
| 739 | Motion shaders | Confirms that every shader source exists before starting compilation. |
| 740 | Motion shaders | Stops a stalled SPIR-V validator without replacing the generated header. |
| 741 | FSR 3 tooling | Verifies the recorded workgroup sizes against compiled shaders offline. |
| 742 | FSR 3 tooling | Verifies recorded descriptor bindings against compiled shaders offline. |
| 743 | FSR 3 tooling | Verifies recorded resource names against compiled shaders offline. |
| 744 | FSR 3 tooling | Rejects missing or duplicate generated metadata records. |
| 745 | FSR 3 tooling | Detects a missing HDR upscaling shader variant. |
| 746 | FSR 3 tooling | Detects a missing frame generation shader pass. |
| 747 | Guest clock | Keeps concurrent guest time reads monotonic across the transition into pause. |
| 748 | Desktop crash report | Shows stdout when stderr is blank and identifies the log it displays. |
| 749 | Desktop crash report | Handles carriage-return-only and CRLF logs when extracting recent lines. |
| 750 | Desktop crash report | Preserves UTF-8 character boundaries at the visible log limit. |
| 751 | Desktop crash report | Preserves UTF-8 character boundaries at the archived log limit. |
| 752 | Save restoration | Rejects a non-file live destination before staging any backup data. |
| 753 | Save history | Leaves files outside backup history directories alone during stale-copy cleanup. |
| 754 | Android release | Passes the selected SDK location to Gradle when the caller supplies a relative path. |
| 755 | Android release | Preserves the NDK location across Gradle's change of working directory. |
| 756 | Android release | Resolves a relative signing key from the caller's directory. |
| 757 | Android release | Reports an unreadable or missing signing key before staging release output. |
| 758 | Video interface | Starts PAL discs at the correct 50 Hz and 625 lines before the first configured field. |
| 759 | Video interface | Applies a latched PAL or EuRGB60 timing change to the next retrace. |
| 760 | Video interface | Reads render mode descriptors from the uncached MEM1 address range. |
| 761 | Linux packaging | Rejects an empty launcher before publishing the archive. |
| 762 | Linux packaging | Rejects an empty runtime archive before publishing the package. |
| 763 | Windows packaging | Rejects an empty recompiler before publishing the archive. |
| 764 | Windows packaging | Rejects an incomplete Arcade launcher installation in a direct package build. |
| 765 | Windows packaging | Rejects an empty Arcade PowerShell launcher before publishing the archive. |
| 766 | Disc tool | Protects extracted disc system files from being overwritten by DOL export. |
| 767 | Disc tool | Protects extracted disc data files, including zero-length files, during DOL export. |
| 768 | Disc tool | Rejects a DOL export through an alias of an extracted disc input. |
| 769 | Disc tool | Accepts paths beginning with a hyphen after the options separator. |
| 770 | Disc tool | Treats unknown options as command-line errors. |
| 771 | Disc tool | Reports duplicate JSON options as command-line errors. |
| 772 | Windows shortcuts | Creates independent shortcuts for games whose titles map to the same filename. |
| 773 | Windows shortcuts | Finds an existing alternate shortcut after the primary filename becomes free. |
| 774 | Windows shortcuts | Fits long names to shell limits without splitting a Unicode character. |
| 775 | Windows shortcuts | Preserves another process's newly created shortcut and retries an alternate path. |
| 776 | Disc reader | Rejects a file table component beyond the supported path length. |
| 777 | Disc reader | Rejects oversized paths formed from otherwise valid nested components. |
| 778 | Memory card | Accepts uncached MEM1 buffers for reads. |
| 779 | Memory card | Accepts uncached MEM1 buffers for writes. |
| 780 | Memory card | Refuses transfer buffers that cross the end of either MEM1 view. |
| 781 | Memory card | Leaves the caller's data and file offset intact when a card detaches before read completion. |
| 782 | Linux and macOS release smoke | Accepts valid compact identification JSON. |
| 783 | Linux and macOS release smoke | Requires one complete JSON object and rejects output fragments. |
| 784 | Linux and macOS release smoke | Checks the process exit status for an unreadable disc. |
| 785 | Linux and macOS release smoke | Checks that the identification result reports both failure flags and well-typed metadata. |
| 786 | Linux and macOS release smoke | Requires the failed identification result to contain a message for the player. |
| 787 | Renderer cache | Retains complete batches from simultaneous journal appenders in one process. |
| 788 | Windows launcher update | Retains the selected shortcut game when opening an installed launcher update. |
| 789 | Windows launcher update | Reports the process startup failure and identifies the updated launcher to reopen. |
| 790 | ARAM DMA | Clears the busy bit at the transfer deadline while guest interrupts are masked. |
| 791 | ARAM DMA | Coalesces multiple masked completions into one pending interrupt. |
| 792 | ARAM DMA | Accepts a new transfer between the previous transfer's deadline and the next timer poll. |
| 793 | ARAM DMA | Keeps the active transfer busy when dispatching an earlier completion interrupt. |
| 794 | Windows cross packaging | Refreshes CMake configuration when the selected llvm-mingw installation changes. |
| 795 | Windows cross packaging | Refreshes CMake configuration when Clang changes in place. |
| 796 | Windows cross packaging | Refreshes legacy build directories whose toolchain identity was never recorded. |
| 797 | Save restoration | Resumes a prepared journal whose lines use CRLF. |
| 798 | Save restoration | Clears a committed restore journal after its staging directory is gone without replacing the live save again. |
| 799 | Capture archive | Rejects a second member with the exact same path across captured and copied inputs. |
| 800 | Capture archive | Rejects archive files whose paths differ only by letter case. |
| 801 | Capture archive | Rejects conflicting letter case for implicit directories. |
| 802 | Capture archive | Refuses file and directory collisions in either insertion order. |
| 803 | iOS packaging | Rejects use of the kit output itself or one of its children as the CMake build directory. |
| 804 | iOS packaging | Refreshes the shared CMake cache when the target switches between device and simulator. |
| 805 | iOS packaging | Reconfigures a shared cache left by an older packager with no SDK metadata. |
| 806 | Windows launcher input | Finds extracted disc roots through configured companion paths with Unicode names. |
| 807 | Windows launcher input | Finds extracted disc roots when companion paths contain harmless dot components. |
| 808 | Decoder verification | Parses disassembly with spaces or tabs between the mnemonic and operands. |
| 809 | Decoder verification | Rejects unaligned or out-of-range instruction addresses in Qilin output. |
| 810 | Decoder verification | Rejects instruction words wider than 32 bits. |
| 811 | Decoder verification | Rejects duplicate addresses in Qilin output. |
| 812 | Decoder verification | Reports an incomplete Qilin sweep listing with requested and returned counts. |
| 813 | Decoder verification | Checks that Qilin decodes each sweep address in the expected order. |
| 814 | Decoder verification | Checks that Qilin reports the exact instruction word supplied for the sweep. |
| 815 | Decoder verification | Reports a missing objdump instruction with its address. |
| 816 | Decoder verification | Rejects duplicate instruction addresses in objdump output. |
| 817 | Decoder verification | Rejects objdump addresses outside the requested word sequence. |
| 818 | Decoder verification | Checks that objdump reports the original encoded word. |
| 819 | Decoder verification | Reports objdump rows with no decoded instruction. |
| 820 | Decoder verification | Reports which verification tool could not be started. |
| 821 | Decoder verification | Reports a failed child tool's exit status and diagnostic output. |
| 822 | Decoder verification | Times out stalled verification tools with a diagnostic naming the step. |
| 823 | Decoder verification | Reports a missing explicitly selected objdump by name. |
| 824 | Decoder verification | Requires a fresh object after retrying refused assembler instructions. |
| 825 | Decoder verification | Fails an LLVM round trip that exercises no supported instructions. |
| 826 | Decoder verification | Reports invalid sampling counts before starting an instruction sweep. |
| 827 | Decoder verification | Refuses a negative disagreement display count. |
| 828 | Decoder verification | Reports empty or incorrectly quoted assembler commands as argument errors. |
| 829 | iOS release smoke | Fails when the window closes before the smoke run finishes. |
| 830 | iOS release smoke | Requires a frame to be successfully presented before reporting a pass. |
| 831 | iOS release smoke | Checks for an exact terminal success marker. |
| 832 | iOS release smoke | Gives a terminal failure precedence when a log contains both outcomes. |
| 833 | Windows launcher rendering | Starts the software fallback even when the configured SDL render driver is unavailable. |
| 834 | Windows launcher rendering | Preserves the existing SDL driver hint while using the fallback. |
| 835 | Windows launcher paths | Uses the native runtime's local application-data directory when LOCALAPPDATA is absent. |
| 836 | Windows launcher paths | Checks a long verbatim path through the filesystem before passing it to the shell. |
| 837 | Windows launcher paths | Reports the Win32 shell error that actually occurred. |
| 838 | Windows launcher paths | Keeps normal Open error dialogs inside the launcher. |
| 839 | Draw distance | Retains the original distance when a camera changes viewport slots. |
| 840 | Draw distance | Restores the original distance when a previously inactive camera returns after disabling the enhancement. |
| 841 | Controller bindings | Releases low-threshold axis buttons despite slight neutral stick drift. |
| 842 | Controller triggers | Releases low-threshold GameCube trigger clicks despite slight neutral drift. |
| 843 | PAL build derivation | Reads linker configuration with a UTF-8 BOM and inline comments. |
| 844 | PAL build derivation | Identifies missing and duplicate linker register definitions. |
| 845 | PAL build derivation | Rejects invalid or oversized linker register values. |
| 846 | PAL build derivation | Diagnoses absent source linker places before computing the PAL memory layout. |
| 847 | PAL build derivation | Rejects a source stack layout that contradicts the linker rules. |
| 848 | PAL build derivation | Rejects a source arena layout that contradicts the linker rules. |
| 849 | PAL build derivation | Rejects a generated stack or arena outside the 32-bit address space. |
| 850 | PAL build derivation | Reads BOM-prefixed US symbols and indented comments. |
| 851 | PAL build derivation | Reports invalid US symbol rows with their source locations. |
| 852 | PAL build derivation | Accepts lowercase hexadecimal addresses in the source place table. |
| 853 | PAL build derivation | Rejects malformed or empty source place tables. |
| 854 | PAL build derivation | Resolves plan boundaries through the PAL SDK's renamed functions. |
| 855 | PAL build derivation | Uses exact matching PAL boundaries when nearby shift anchors are absent. |
| 856 | PAL build derivation | Uses the nearest following shift before the first known boundary. |
| 857 | PAL build derivation | Refuses to guess a plan boundary when neither a symbol nor a neighbouring shift exists. |
| 858 | PAL build derivation | Rejects empty or malformed source plans before moving any ranges. |
| 859 | PAL build derivation | Checks generated plan ranges with the same rules used for existing plans. |
| 860 | PAL build derivation | Refuses both publications if either destination is a non-file. |
| 861 | PAL build derivation | Rolls back the first output if the second output cannot be published. |
| 862 | PAL build derivation | Preserves existing generated files when required places could not be derived. |
| 863 | PAL build derivation | Requires a hexadecimal source commit identifier before processing inputs. |
| 864 | PAL build derivation | Reads BOM-prefixed PAL symbols. |
| 865 | PAL build derivation | Reports PAL symbol rows with missing names or oversized addresses. |
| 866 | PAL build derivation | Refuses to emit a symbol past the end of the 32-bit address space. |
| 867 | PAL interpolation | Uses the full 20 ms field when PAL is active. |
| 868 | PAL interpolation | Enables display-paced interpolation on a 60 Hz monitor in PAL mode. |
| 869 | PAL interpolation | Uses two evenly spaced phases per PAL field on a 100 Hz display. |
| 870 | Windows display pacing | Keeps the vblank steering target within half a refresh on high-refresh monitors. |
| 871 | DolphinTool discovery | Remembers selected tools through an absolute path across working-directory changes. |
| 872 | DolphinTool discovery | Accepts a quoted Windows executable override. |
| 873 | DolphinTool discovery | Recognizes a selected Dolphin application folder with a trailing separator. |
| 874 | DolphinTool preferences | Creates a new user settings directory beyond the Windows path limit. |
| 875 | Symbol porting | Protects the DOL and map from being overwritten by symbol output. |
| 876 | Symbol porting | Protects an existing input CFG from being overwritten by symbol output. |
| 877 | Symbol porting | Rejects aliased function and data symbol output files. |
| 878 | Symbol porting | Detects input aliases established through hard links. |
| 879 | Symbol porting | Restricts the confidence argument to one recognized grade. |
| 880 | Symbol porting | Requires a PAL symbol list before allowing PAL-based confidence changes. |
| 881 | Symbol porting | Reports an empty retail CFG before starting symbol alignment. |
| 882 | Symbol porting | Skips PAL confidence changes when nearby comparisons lack an independent majority. |
| 883 | Symbol porting | Keeps repeated lines for the same PAL symbol address from masking a unique match. |
| 884 | Symbol porting | Reads PAL symbols and slice files with UTF-8 BOMs. |
| 885 | Symbol porting | Recognizes translation-unit paths with either directory separator. |
| 886 | Symbol porting | Stages function and data outputs together and preserves both when either target is blocked. |
| 887 | DSP disassembly | Prints the correct middle accumulator operand for the increment instruction. |
| 888 | DSP disassembly | Preserves a call or branch label on an address that also ends a hardware loop. |
| 889 | DSP disassembly | Counts short immediate writes to fixed hardware registers in the statistics. |
| 890 | DSP disassembly | Counts program ROM branches only in the documented address window. |
| 891 | DSP disassembly | Excludes hardware loop endpoints from the program ROM reference count. |
| 892 | DSP disassembly | Reports incomplete DOL headers instead of attempting to unpack truncated metadata. |
| 893 | DSP disassembly | Rejects DOL data beyond the file or the selected mapped section. |
| 894 | DSP disassembly | Rejects empty input and partial DSP words before printing a misleading listing. |
| 895 | DSP disassembly | Rejects a base address beyond the DSP word address space. |
| 896 | DSP disassembly | Rejects input that extends beyond the available address space from its base. |
| 897 | DSP disassembly | Refuses to overwrite its input with a listing. |
| 898 | DSP disassembly | Reads BOM-prefixed hexadecimal word input and semicolon comments. |
| 899 | DSP disassembly | Reports invalid hexadecimal words with the source line number. |
| 900 | DSP disassembly | Rejects mutually exclusive word-file and DOL input options. |
| 901 | DSP disassembly | Preserves the prior listing when the next input fails validation. |
| 902 | Native file picker | Shows the actual error captured by the native dialog callback. |
| 903 | Native file picker | Provides manual path entry after chooser failure from the Ready screen. |
| 904 | Native file picker | Provides manual path entry after chooser failure from the Game Failed screen. |
| 905 | Native file picker | Uses the right game's target and input label when a multi-game chooser fails. |
| 906 | Native file picker | Keeps library scan chooser failures attached to the scan action. |
| 907 | Native file picker | Clears stale fallback state after a working chooser or ordinary cancellation. |
| 908 | OS message queues | Accepts uncached MEM1 queue descriptors. |
| 909 | OS message queues | Accepts uncached MEM1 message storage. |
| 910 | OS message queues | Writes received messages to uncached MEM1 output pointers. |
| 911 | OS message queues | Uses one wait-queue key for the cached and uncached views of a descriptor. |
| 912 | Windows toolchain trimming | Rejects missing or empty compiler executables before staging a portable bundle. |
| 913 | Windows toolchain trimming | Rejects missing or empty compiler support DLLs and configuration files. |
| 914 | Windows toolchain trimming | Requires the C runtime standard header. |
| 915 | Windows toolchain trimming | Requires a usable Clang resource header and compiler builtins. |
| 916 | Windows toolchain trimming | Requires the target CRT startup object and static C++ runtime. |
| 917 | Windows toolchain trimming | Requires the LLVM and target runtime licenses. |
| 918 | Windows toolchain trimming | Rejects a destination nested inside the source before creating staging folders. |
| 919 | Windows toolchain trimming | Rejects source overlaps hidden by a junction or a relative path. |
| 920 | Linux release smoke | Reads required glibc versions without treating exported version definitions as requirements. |
| 921 | Linux release smoke | Checks the glibc 2.36 requirement attached to the DT_RELR ABI. |
| 922 | Linux release smoke | Rejects binaries relying on unknown or private glibc versions. |
| 923 | Linux release smoke | Rejects malformed and multiline glibc version arguments before checking a kit. |
| 924 | Boot analysis | Keeps a named stage accessible when the same function has another symbol alias. |
| 925 | Boot analysis | Finds callback pointers constructed with an OR immediate. |
| 926 | Boot analysis | Stops following stale callback address constants after a register overwrite. |
| 927 | Boot analysis | Excludes virtual edges from original bodies of replaced functions. |
| 928 | Boot analysis | Excludes virtual edges from dropped functions while keeping wrapped bodies reachable. |
| 929 | Boot analysis | Shows which function led to a virtual-call wave in its caller chain. |
| 930 | Boot analysis | Rejects a vtable that crosses the end of its DOL section. |
| 931 | Boot analysis | Rejects a vtable with a partial pointer word. |
| 932 | Boot analysis | Protects the input DOL, symbol tables, CFG and plan from report output. |
| 933 | Boot analysis | Protects native replacement sources scanned while producing a report. |
| 934 | Boot analysis | Rejects an empty control-flow graph before tracing stages. |
| 935 | Control-flow analysis | Rejects malformed function-list structure with a clear diagnostic. |
| 936 | Control-flow analysis | Rejects duplicate function entries in an input control-flow graph. |
| 937 | Control-flow analysis | Rejects unaligned function ranges and call targets. |
| 938 | Library plan generation | Limits a wrapped function to its actual size when it is the last symbol in a section. |
| 939 | Library plan generation | Restores the surrounding library decision after a wrapper before the next section. |
| 940 | Library plan generation | Separates locale padding from a following wrapped function. |
| 941 | Library plan generation | Refuses to generate an empty plan from a symbol list without functions. |
| 942 | Library plan generation | Rejects empty or unaligned function ranges. |
| 943 | Library plan generation | Rejects overlapping symbol ranges before making lift decisions. |
| 944 | Library plan generation | Rejects function ranges outside executable DOL sections. |
| 945 | Library plan generation | Reports unclassified SDK startup objects with their symbol addresses. |
| 946 | Library plan generation | Reports unknown JSystem objects with their symbol addresses. |
| 947 | Library plan generation | Reports unknown libraries before publishing a plan. |
| 948 | Library plan generation | Protects the input disc executable and symbol map from being replaced by the output. |
| 949 | Library plan generation | Preserves an existing plan if generation fails. |
| 950 | macOS release smoke | Checks that the manifest includes the launcher executable and app metadata. |
| 951 | macOS release smoke | Checks that the manifest includes bundle resources and the bundled Vulkan library. |
| 952 | macOS release smoke | Accepts the generated signing resource outside the presigning manifest. |
| 953 | macOS release smoke | Rejects duplicate and nonexistent app manifest entries. |
| 954 | macOS release smoke | Checks that the bundle icon has content. |
| 955 | macOS release smoke | Requires the launcher configuration at the disk image root. |
| 956 | Launcher file picker | Offers a folder replacement from a Ready game that supports mixed inputs. |
| 957 | Launcher file picker | Offers a folder replacement from a failed game that supports mixed inputs. |
| 958 | Launcher file picker | Routes a folder replacement to the selected game in a multi-game kit. |
| 959 | Launcher file picker | Keeps an All files filter for supported extensions that SDL cannot express. |
| 960 | Launcher file picker | Opens the dialog unfiltered if SDL cannot express any required extension. |
| 961 | Launcher file picker | Reads Unicode companion paths when deriving native file filters. |
| 962 | Launcher scheduling | Keeps a newly selected disc queued once the worker reports that a build started. |
| 963 | Launcher scheduling | Avoids dispatching a stale selection after a startup failure. |
| 964 | Launcher scheduling | Defers new input and automatic builds until worker results from the same frame are applied. |
| 965 | Native mutexes | Preserves one lock owner and wait queue across cached and uncached descriptors. |
| 966 | Native alarms | Cancels a pending alarm using either memory view of its descriptor. |
| 967 | Native alarms | Passes the pointer used to schedule the alarm to its guest callback. |
| 968 | Android ELF audit | Rejects libraries without loadable segments. |
| 969 | Android ELF audit | Rejects malformed ELF load-segment fields. |
| 970 | Android ELF audit | Requires every loadable segment to meet the 16 KB minimum alignment. |
| 971 | Android ELF audit | Rejects non-power-of-two segment alignment. |
| 972 | Android ELF audit | Requires each load offset and virtual address to agree at the declared alignment. |
| 973 | Android release ZIP audit | Rejects repeated archive members before examining package contents. |
| 974 | Android release ZIP audit | Rejects case aliases across complete names and parent directories. |
| 975 | Android release ZIP audit | Rejects file paths also used as directories. |
| 976 | Android release ZIP audit | Rejects archive links before examining package contents. |
| 977 | Android release ZIP audit | Rejects noncanonical archive path spellings. |
| 978 | Enhancement analysis | Validates DOL section bounds before reading the executable or its data. |
| 979 | Enhancement analysis | Derives small-data register bases from the supplied game executable. |
| 980 | Enhancement analysis | Uses the updated register value after a load or store with a base update. |
| 981 | Enhancement analysis | Invalidates all registers overwritten by a multiple-register load. |
| 982 | Enhancement analysis | Uses absolute displacement addressing for memory operands with base register zero. |
| 983 | Enhancement analysis | Drops tracked register values across gaps in an instruction listing. |
| 984 | Enhancement analysis | Drops a tracked field base when another instruction overwrites it. |
| 985 | Enhancement analysis | Drops volatile field bases when a call can overwrite them. |
| 986 | Enhancement analysis | Recognizes both conditional and absolute calls when finding callers. |
| 987 | Enhancement analysis | Reads BOM-prefixed and tab-separated instruction listings. |
| 988 | Enhancement analysis | Sorts instructions by address before doing range searches. |
| 989 | Enhancement analysis | Reports invalid or duplicate instruction rows with source line numbers. |
| 990 | Enhancement analysis | Rejects an empty listing before processing a command. |
| 991 | Enhancement analysis | Reads BOM-prefixed symbol lists and indented comments. |
| 992 | Enhancement analysis | Reports malformed symbol rows with source line numbers. |
| 993 | Enhancement analysis | Reports each address reference once when the requested ranges overlap. |
| 994 | Enhancement analysis | Rejects reversed and invalid reference ranges. |
| 995 | Enhancement analysis | Allows direct word inspection without a disassembly listing. |
| 996 | Enhancement analysis | Distinguishes words in BSS from addresses that are entirely unmapped. |
| 997 | Enhancement analysis | Rejects word requests that wrap the 32-bit address space. |
| 998 | Enhancement analysis | Checks the required number of arguments for word and field inspection. |
| 999 | Enhancement analysis | Restricts float queries to finite numeric arithmetic and reports invalid expressions. |
| 1000 | Enhancement analysis | Rejects negative float tolerances. |
| 1001 | Enhancement analysis | Reports matching float and double interpretations at the same address. |
| 1002 | Pixel Engine interrupts | Cancels a token or finish event held by the OS mask after device acknowledgement. |
| 1003 | Pixel Engine interrupts | Cancels a queued token or finish event when the device disables its output. |
| 1004 | Pixel Engine interrupts | Delivers a pending source once when the device re-enables it. |
| 1005 | Android setup | Replaces incomplete managed JDK or SDK command-line tools with a validated installation. |
| 1006 | Android setup | Saves the previous managed installation outside the SDK discovery tree. |
| 1007 | Android setup | Restores an incomplete managed installation if replacement publication fails. |
| 1008 | Android setup | Keeps redirected external folders outside managed repair. |
| 1009 | Desktop launcher preferences | Persists a first disc selection when the user directory has not been created. |
| 1010 | Desktop launcher preferences | Persists a disc selection in a newly created long Windows profile path. |
| 1011 | Desktop launcher migration | Creates the new profile directory before retiring a legacy disc selection. |
| 1012 | Desktop launcher selections | Preserves the prior disc and screen when a replacement is rejected. |
| 1013 | Desktop launcher preferences | Surfaces a blocked preference write in both the game's status and the library notice. |
| 1014 | Native thread queues | Initializes explicit thread queues through uncached memory. |
| 1015 | Native thread queues | Shares wait and wake identity between cached and uncached calls. |
| 1016 | Native calendar conversion | Writes the complete calendar result to an uncached output pointer. |
| 1017 | Desktop launcher startup | Keeps the window responsive while waiting for another instance to release its folder. |
| 1018 | Desktop launcher startup | Cancels the pending folder wait when the window closes. |
| 1019 | Desktop launcher startup | Retains a disc dropped while the folder claim is pending until startup accepts it. |
| 1020 | Portable archive merging | Rejects an archive that the archiver reports as successful but contains no readable members. |
| 1021 | Windows compile check | Accepts a caller-relative custom compiler path containing spaces. |
| 1022 | Windows compile check | Reports a missing compiler before creating build output. |
| 1023 | Windows compile check | Requires complete dependency setup when the caller explicitly selects ImGui. |
| 1024 | Windows compile check | Rejects empty dependency headers before running the compiler. |
| 1025 | Windows compile check | Preserves prior test executables when the second compile fails. |
| 1026 | Windows compile check | Requires both compiled executables to contain data before publication. |
| 1027 | Windows compile check | Refuses a file destination occupied by a directory before building. |
| 1028 | Windows compile check | Waits for the full game source syntax check before publishing replacement executables. |
| 1029 | Windows compile check | Removes its staged executables after a failed check. |
| 1030 | ARM64 build check | Reports missing cross-build or emulator tools before configuring the project. |
| 1031 | ARM64 build check | Refreshes a previously native or unmarked CMake cache before cross-building. |
| 1032 | Timing comparison | Uses the full RMS window when its timestamp falls just before the search end. |
| 1033 | Timing comparison | Rejects a non-list detector configuration before scanning captures. |
| 1034 | Timing comparison | Identifies malformed or unnamed detector entries before opening media. |
| 1035 | Timing comparison | Rejects a non-list interval configuration. |
| 1036 | Timing comparison | Reports invalid interval records and missing endpoint names before opening media. |
| 1037 | Timing comparison | Rejects an invalid interval display name. |
| 1038 | Timing comparison | Validates interval tolerance before running event detection. |
| 1039 | Timing comparison | Protects captured audio from being replaced by a timing report. |
| 1040 | Timing comparison | Protects captured images from being replaced by a timing report. |
| 1041 | Timing comparison | Protects captured frame indexes even when another input has invalid metadata. |
| 1042 | Timing comparison | Refuses the report when a different filename is a hard link to captured data. |
| 1043 | Timing comparison | Reads RGB regions without the deprecated Pillow pixel iteration API. |
| 1044 | Desktop launcher removal | Clears the remembered disc through an extended-length Windows profile path. |
| 1045 | Desktop launcher removal | Keeps the working installation if its remembered disc cannot be cleared. |
| 1046 | Desktop launcher cleanup | Removes obsolete Ninja dependency records from long work paths. |
| 1047 | Windows Android packaging | Requires desktop tools to carry their own version marker. |
| 1048 | Windows Android packaging | Rejects malformed or mismatched desktop version markers before replacing the bundle. |
| 1049 | Windows Android CI | Checks the built executable's actual version before writing the desktop marker. |
| 1050 | Native controller timing | Retains a physical tap between host polls until the next PADRead. |
| 1051 | Native controller timing | Preserves buffered trigger pressure while reading the latest stick position. |
| 1052 | Native controller timing | Discards buffered presses when controls are blocked, the pad disconnects, or reset interrupts input. |
| 1053 | Serial Interface sampling | Keeps the hardware poll cadence when replacing an active callback. |
| 1054 | Serial Interface sampling | Discards any undelivered sample when a callback unregisters. |
| 1055 | Serial Interface sampling | Drops an undelivered sample when the last controller port is disabled. |
| 1056 | Desktop launcher sizing | Fits the startup window within a small high-DPI monitor's work area. |
| 1057 | Desktop launcher sizing | Constrains the minimum window size to the monitor's available area. |
| 1058 | Desktop launcher sizing | Recalculates constraints when the usable work area changes without a DPI change. |
| 1059 | DSP wave export | Streams sample data into the waveform instead of retaining the complete decoded track in memory. |
| 1060 | DSP wave export | Preserves ADPCM predictor history across streamed chunks. |
| 1061 | DSP wave export | Avoids reading padding after the samples required by the selected waveform. |
| 1062 | DSP wave export | Rounds the WAV sample rate consistently with the listed rate. |
| 1063 | DSP wave export | Creates a missing output directory for a decoded waveform. |
| 1064 | DSP wave export | Protects the supplied DOL path during PCM decoding. |
| 1065 | DSP wave export | Rejects decode-only flags when listing wave archives. |
| 1066 | DSP wave export | Reports a negative selection index before searching the archive. |
| 1067 | DSP wave export | Rejects a waveform too large for the standard WAV header. |
| 1068 | DSP wave export | Rejects a wave filename that cannot be represented faithfully on Windows. |
| 1069 | Embedded iOS kits | Requires the Xcode project and build assets before embedding or publishing a kit. |
| 1070 | Embedded iOS kits | Requires the declared SDK and compiler target to describe the same device or Simulator build. |
| 1071 | Embedded iOS kits | Checks that the archived runtime contains ARM64 objects. |
| 1072 | Embedded iOS kits | Checks that the packaged Info.plist passes validation before use. |
| 1073 | Matrix loader verification | Checks that each store stays inside the complete FIFO aperture. |
| 1074 | Matrix loader verification | Refuses unaligned writes to the synthetic FIFO. |
| 1075 | Matrix loader verification | Checks the second half of a paired store at its actual adjacent address. |
| 1076 | Matrix loader verification | Requires a complete matrix packet from each individual reference call. |
| 1077 | Matrix loader verification | Validates the XF packet length field and matrix slot against the test case. |
| 1078 | Matrix loader verification | Uses distinct US and PAL loader addresses from the build tables. |
| 1079 | Matrix loader verification | Finds a bare renderer test command on the executable search path. |
| 1080 | Matrix loader verification | Reports the renderer's deadline when the comparison process stalls. |
| 1081 | Desktop drag and drop | Queues several supported files in the order of a completed multi-game drop. |
| 1082 | Desktop drag and drop | Skips companion tracks and unrelated files when the same drop contains supported inputs. |
| 1083 | Desktop drag and drop | Queues each selected file only once within a drop. |
| 1084 | Desktop drag and drop | Ignores drop events sent to another window. |
| 1085 | Release artifact publication | Checks both staged artifacts before replacing a release pair. |
| 1086 | Release artifact publication | Restores the prior first APK if publishing the second APK fails. |
| 1087 | Release artifact publication | Removes the new first APK after a failed pair publication if no previous first APK existed. |
| 1088 | Native memory diagnostics | Reads direct and chained addresses through the uncached MEM1 view. |
| 1089 | Native memory diagnostics | Stops path traversal at a null pointer before adding its next field offset. |
| 1090 | Profile reporting | Rejects duplicate thread index definitions. |
| 1091 | Profile reporting | Reports malformed thread identifiers before symbol resolution. |
| 1092 | Profile reporting | Rejects overlapping mappings and identifies the conflicting source lines. |
| 1093 | Profile reporting | Rejects a file mapping whose range extends beyond a 64-bit offset. |
| 1094 | Profile reporting | Reports a mapping with no source path. |
| 1095 | Profile reporting | Reports oversized Windows modules before passing them to DbgHelp. |
| 1096 | Profile reporting | Reports the executable when DbgHelp initialization fails. |
| 1097 | Profile reporting | Uses stable name ordering for functions and groups with equal sample counts. |
| 1098 | Profile reporting | Uses stable thread index ordering when threads have equal sample counts. |
| 1099 | Desktop shortcut startup | Opens a ready shortcut game before starting unrelated rebuilds. |
| 1100 | Desktop shortcut startup | Gives a selected shortcut game the first build slot and launches it when the build succeeds. |
| 1101 | Desktop shortcut startup | Avoids starting another queued build when a shortcut session is closing. |
| 1102 | Timing comparison | Orders unindexed frames by their numeric suffix when they share a filename prefix. |
| 1103 | Timing comparison | Rejects ambiguous duplicate frame numbers in an unindexed capture. |
| 1104 | Timing comparison | Reports malformed CSV quoting in a capture's frame index. |

## 600-improvement batch

This count starts from the upstream state at `8d9fc2f`. The 1,104 entries above predate this batch.

| # | Area | Change |
|---|---|---|
| 1 | Settings | Validates render resolution safely, including blank values and mistyped `autox`. |
| 2 | Settings | Rejects oversized signed window coordinates without overflowing during parsing. |
| 3 | Settings | Rejects oversized signed audio balance values without overflowing during parsing. |
| 4 | Save restore | Leaves slot B ejected if a player removes the card after queuing a restore. Reinserting the card makes the backup eligible for another restore. |
| 5 | Android graphics | Matches complete Mali model numbers so newer models such as the G510 and G520 aren't mistaken for the G51 and G52. |
| 6 | Android graphics | Recognizes driver names such as `Mali G52` that use a space in place of a hyphen. |
| 7 | Android graphics | Reads core counts written with `MP` when choosing the low-end GPU policy. |
| 8 | Menu | Keeps the same widget IDs when switching between English and another language. |
| 9 | Desktop window | Retains centered window coordinates when saving a maximized window before a position has been recorded. |
| 10 | Benchmark | Preserves argument quoting and backslashes when launching a command. |
| 11 | Benchmark | Reports malformed measurement patterns and patterns with the wrong capture count before launching either command. |
| 12 | Benchmark | Reports unusable captured measurements without issuing a performance verdict. |
| 13 | Benchmark | Rejects negative and nonfinite slowdown tolerances. |
| 14 | Benchmark | Rejects zero, negative, and nonfinite timeouts before launching either command. |
| 15 | Benchmark | Applies the deadline even when a descendant process inherits the benchmark's output handle. |
| 16 | Benchmark | Compares a benchmark's printed measurement without depending on an OS processor-time reading. |
| 17 | Picture check | Runs scenes that require a save when the profile contains only slot B. |
| 18 | Picture check | Preserves the previous HTML report and gives a diagnostic if publishing its replacement fails. |
| 19 | Graphics recovery | Restores interpolation in 4:3 when it fits, even if widescreen columns would cost too much. |
| 20 | Graphics recovery | Starts a new observation period when the quality setting eligible for recovery changes. |
| 21 | Graphics menu | Shows the reduced-columns notice only while the picture actually uses widescreen. |
| 22 | Display selection | Gives identical monitors distinct menu names while preserving any genuine numbered monitor names. |
| 23 | Sound selection | Gives identical audio outputs distinct menu names while preserving any genuine numbered device names. |
| 24 | Sound menu | Refreshes the audio outputs when the device picker reopens after a device is connected or removed. |
| 25 | Sound menu | Keeps the default-output row and any identically named hardware row independently selectable. |
| 26 | Controller shortcut | Keeps Back and Start as gameplay presses when the second button arrives after the chord deadline. |
| 27 | Controller shortcut | Expires quick taps of Back and Start separately so one button cannot extend the other's press. |
| 28 | Memory cards | Reports an unusable ejected-card path and leaves slot B empty. |
| 29 | Save exports | Publishes each export under an unoccupied name, even when another writer claims the first choice. |
| 30 | Save exports | Validates the bytes actually exported and refuses a save larger than the emulated card. |
| 31 | Dropped saves | Keeps the original and existing archives when all archive names are occupied. |
| 32 | Steering wheels | Maps pedals that rest at the positive end using SDL's inverted axis syntax, so they respond to travel. |
| 33 | Controller shortcut | Uses the buttons' SDL event times for the chord deadline, while giving delayed quick taps their full time in the game. |
| 34 | Gameplay saves | Creates new saves without replacing another entry that already holds the candidate filename. |
| 35 | Save imports | Chooses a new filename without replacing another entry when importing without the replacement option. |
| 36 | Input focus | Keeps presses queued during a focus loss out of the settings menu and resumes input at focus gain. |
| 37 | Desktop shortcuts | Stops F11 or Alt+Enter from changing fullscreen when the press was queued while the game lacked focus. |
| 38 | Report captures | Waits for the previous F9 report to finish saving before accepting another capture and tells the player why. |
| 39 | Screenshots | Uses extended Windows paths to create the screenshot folder and reports folder creation errors directly. |
| 40 | Picture check | Keeps the prior comparison images together if publishing the new difference image fails. |
| 41 | Data folder | Builds an Open the data folder link that handles Windows network shares and extended paths. |
| 42 | Picture check | Uses Dolphin's first complete frame even if playback is still running and a second frame never appears. |
| 43 | Texture packs | Retries a failed replacement on Reload even when the repaired file keeps the same timestamp and size. |
| 44 | Texture packs | Keeps the previous pack index and loaded replacements when the same folder cannot be rescanned. |
| 45 | Texture packs | Finds replacement files in folders past the usual Windows path limit. |
| 46 | Texture dumps | Creates dump folders and writes textures past the usual Windows path limit. |
| 47 | Audio recovery | Uses the actual output route to distinguish a named device from the system default, even when their display names match. |
| 48 | Audio recovery | Detects a replacement device disconnected before adoption and reopens audio again. |
| 49 | Low-rate audio | Continues playback without the low-pass filter if its callback cannot allocate scratch memory, then retries filtering on the next callback. |
| 50 | Low-rate audio | Clears the filter's old waveform after a pause or stream replacement, including when the new stream runs at the same rate. |
| 51 | Memory-card formatting | Leaves the card alone if a save cannot be inspected, including a locked duplicate outside the in-game directory. |
| 52 | Memory-card formatting | Finishes backing up every save before erasing the first file, so a later backup failure keeps the whole card intact. |
| 53 | Save renaming | Keeps an occupied host filename intact while applying the new in-game name. |
| 54 | Save restoration | Keeps a temporarily unreadable restore request pending so it can run once the file is available. |
| 55 | Save restoration | Preserves the live save's read-only attribute when Windows refuses to replace it. |
| 56 | Save restoration | Clears read-only request files on Windows when a restore completes or is cancelled. |
| 57 | Save restoration | Detects pending restores in Windows profiles beyond the usual path limit. |
| 58 | Startup recovery | Starts with a localized notice after a failed restore has been safely set aside. |
| 59 | Startup recovery | Sets aside a superseded restore request before the failed active request so the older choice cannot replay on the next boot. |
| 60 | Startup recovery | Clears the journal of a completed restore even if the restored save has since been removed or its card ejected. |
| 61 | Memory-card ejection | Keeps an ejected card offline when its marker is occupied by an unusable file or cannot be inspected. |
| 62 | Gameplay saves | Mounts card A and finds its saves when the Windows data folder itself exceeds the usual path limit. |
| 63 | Card management | Inserts, ejects and reinserts card B, and lists, imports and deletes its saves in the same long Windows paths. |
| 64 | Save validation | Reports a GCI that claims more blocks than a card holds and excludes it from the usable saves. |
| 65 | Save imports | Counts one copy per save when checking blocks and directory slots, so duplicates cannot block an import that fits. |
| 66 | Memory-card menu | Reports the save count and free blocks without including unused duplicates, which remain available to export or delete. |
| 67 | Memory-card ejection | Preserves a dangling link that already occupies the ejected-card path. |
| 68 | Simulated ejection | Preserves a previously pulled card when the test hook's parking path is occupied. |
| 69 | Simulated reinsertion | Preserves a card inserted while the test hook was waiting to put the original back. |
| 70 | Save history | Copies through the source handle it opened, so a file move cannot make the copy reopen a different save. |
| 71 | Save history | Records the time a backup was made even when a clock rollback forces its filename to carry a later date and the source has an old timestamp. |
| 72 | Menu input | Keeps the release wait active when it starts at timer tick zero. |
| 73 | Keyboard input | Preserves a tap already buffered by the main thread when the game takes a later input sample. |
| 74 | Controller buttons | Preserves buffered gamepad button taps during the game's later input sample. |
| 75 | Stick bindings | Preserves a quick stick flick bound to a button while still allowing a held direction to release promptly. |
| 76 | Steering wheels | Includes the wheel's own steering, pedals and paddles in the menu's release wait and publishes only the gated position. |
| 77 | Controller mappings | Refits controls after an unplug, replacement or SDL remap and clears inherited trigger hysteresis. |
| 78 | Controller shortcut | Applies Back and Start filtering to the global Reset and Mute bindings as well as the player ports. |
| 79 | Controller disconnects | Pauses for a controller that was playing on a player port, while a spare pad leaving or a player-order reset leaves play running. |
| 80 | Controller disconnects | Keeps a player's disconnect visible when a different controller joins in the same poll. |
| 81 | Rumble test | Lets the menu's rumble preview finish while it is open and cancels it when the menu closes or focus is lost. |
| 82 | Wheel force feedback | Falls back to vibration when a force command is refused and retries force feedback after a short delay. |
| 83 | Wheel force feedback | Destroys the running effect if the driver refuses to stop it, so an old force cannot stay active. |
| 84 | Sound pauses | Keeps audio paused until all active reasons clear, including graphics recovery, backgrounding and an idle menu. |
| 85 | Window focus | Updates the focus pause even while the settings menu is open, so returning to the window clears that pause immediately. |
| 86 | Output format changes | Adjusts the low-rate filter in the first callback on the new device, without waiting for the main thread's health poll. |
| 87 | Surround sound | Applies volume and pause fades after decoding, so the rear channels fade with the fronts. |
| 88 | Audio queue | Retimes the last callback's requested length when the game changes sample rates, retaining the right amount after a trim. |
| 89 | Audio recovery | Rejects a replacement that disconnects before adoption and keeps the active fallback playing during a failed return to the preferred output. |
| 90 | Audio hotplug | Retries as soon as a playback output is added when no device is open. |
| 91 | Preferred audio output | Checks immediately for a returning preferred output when a device is added. |
| 92 | Audio latency | Restarts the stability observation when playback resumes, so time paused cannot reduce the audio buffer. |
| 93 | Audio latency | Starts a replacement device with its own buffer target instead of inheriting the old output's underrun history. |
| 94 | Audio resume | Schedules device recovery if SDL refuses the stream lock on resume, rather than starting playback with its gain stuck at zero. |
| 95 | Frame presentation | Counts a frame as displayed only after a successful present, so a failed early present cannot suppress the next retrace. |
| 96 | Framebuffer selection | Keeps VI's picture when the newer framebuffer has been written by the CPU or has no usable GPU image. |
| 97 | Graphics recovery | Clears frame predictions and display history tied to the old GPU before drawing on its replacement. |
| 98 | Live window resize | Waits for the same restored textures as normal play after graphics recovery, preventing incomplete pictures during a drag. |
| 99 | Display timing | Ignores duplicate or older presentation timestamps instead of feeding them into the display clock. |
| 100 | Display timing | Rebuilds vblank timing after a monitor or mode change, surface recreation, or graphics-device restart. |
| 101 | Graphics recovery | Tries selection and recovery again if a recreated window surface cannot be presented by the current adapter. |
| 102 | Window placement | Restores the window within the monitor's usable area when resolution or desktop margins have changed. |
| 103 | Fullscreen | Uses borderless fullscreen when the driver refuses a requested exclusive refresh mode. |
| 104 | Monitor selection | Moves a maximized window by restoring it first and maximizing it again on the destination. |
| 105 | Window settings | Keeps the saved monitor or fullscreen choice when SDL refuses the requested change, with a display diagnostic. |
| 106 | PAL fullscreen | Matches 50 Hz output to a compatible refresh rate and follows the console when it switches video rates. |
| 107 | PAL timing | Returns to 59.94 Hz immediately on leaving PAL 50, even if the current display sample still describes a 50 Hz mode. |
| 108 | Screenshots | Tries the next numbered filename when a folder or dangling link occupies the first choice, while preserving the existing entry. |
| 109 | Screenshots | Uses the selected menu language when all filenames for the current second are occupied. |
| 110 | File notifications | Displays write results in order so a later screenshot or report notice cannot hide an earlier failure. |
| 111 | Report captures | Includes the current run's log only when one was opened, avoiding a stale log left under the usual name. |
| 112 | Report captures | Omits configured LAN peers and local audio, controller and monitor identities from the bundled settings. |
| 113 | Report captures | Encodes and writes one frame at a time, releasing its image buffers before processing the next. |
| 114 | Report captures | Records the number of images actually saved and any omitted during encoding. |
| 115 | Graphics recovery | Saves frames collected before a graphics failure as a partial report rather than mixing pictures from both devices. |
| 116 | Report captures | Explains whether a partial capture timed out because the display stopped receiving new frames or because readback failed. |
| 117 | Report captures | Treats a screenshot readback allocation failure as a missing frame instead of stopping the game. |
| 118 | Screen captures | Skips GPU readback while the app is suspended or the graphics device is unavailable. |
| 119 | Frame dumps | Appends frame records in Windows folders beyond the usual path limit. |
| 120 | Frame dumps | Publishes PPM files exclusively so an existing file inside the run directory cannot be overwritten. |
| 121 | PPM captures | Writes RGB rows into the staged file without allocating a second full-resolution image. |
| 122 | Frame dumps | Caps the pending image queue and reports a stalled writer instead of keeping more frames in memory. |
| 123 | Frame dump setup | Removes an incomplete index or empty run directory after initialization fails so a later run can reuse it. |
| 124 | Report filenames | Uses the time of the capture request even when another disk job delays publication. |
| 125 | Report logs | Limits the attached log to its recent tail even on systems with no profile path to redact. |
| 126 | External settings edits | Preserves successive edits under numbered names and reuses an identical backup when a save is retried. |
| 127 | Settings backup failures | Leaves an externally edited settings file in place if the edit cannot be backed up. |
| 128 | Settings file safety | Uses bounded reads before saving and refuses to replace oversized files, unreadable files, or dangling settings links. |
| 129 | First-start settings | Creates the settings file exclusively so another program's newly created file stays in place. |
| 130 | Settings recovery | Updates the recovery copy on a successful save so changes made during the previous session are recoverable. |
| 131 | Startup checkpoints | Skips a delayed backup job when a newer save or an external edit has changed the live settings. |
| 132 | Damaged settings | Archives the exact damaged bytes before restoring the recovery copy. |
| 133 | Blank settings | Recovers UTF-8 and UTF-16 files reduced to an encoding mark and whitespace. |
| 134 | Hand-edited settings | Accepts removal of the final newline as a complete edit and accepts carriage-return line endings during recovery checks. |
| 135 | Unreadable settings | Uses the last good copy while keeping the unreadable file intact and disabling saving for that session. |
| 136 | Startup repairs | Checks that the live settings still match the bytes read at startup before replacing them. |
| 137 | Settings notices | Shows localized explanations when settings cannot be read, repaired, or created. |
| 138 | Ordered settings saves | Returns a failure if earlier writes could not be drained before saving for a restart. |
| 139 | Texture pack reload | Applies a newly added native replacement even when the game is already drawing a Dolphin replacement. |
| 140 | Palette replacements | Applies a newly added exact palette match when the texture was using a wildcard. |
| 141 | Damaged replacements | Tries the next matching image when a preferred PNG cannot be decoded. |
| 142 | Replacement mipmaps | Prepares each sampler level count independently when several textures use one Dolphin filename. |
| 143 | Graphics recovery | Rebuilds replacements to fit the current GPU's texture limit after the limit changes. |
| 144 | Replacement queue | Discards work for the previous GPU limit so outdated images do not delay or replace new ones. |
| 145 | Texture pack switching | Keeps completed replacements with their scan and skips scans superseded by a newer request. |
| 146 | Pack folder errors | Preserves the previous pack when a rescan fails in a subfolder or cannot inspect a replacement file. |
| 147 | Texture dumps | Uses the already prepared replacement on the first draw after texture dumping is enabled. |
| 148 | Texture dumps | Keeps the displayed replacement when texture dumping is switched off. |
| 149 | Texture pack worker | Allows a later Reload to start a new loader if the system could not start the first one. |
| 150 | Report captures | Drains the log on the file thread so finishing a report cannot stall play waiting for log output. |
| 151 | Report captures | Caps each report frame at a 4K pixel budget while preserving window proportions so all four frames fit in the raw capture buffer. |
| 152 | Screenshots | Caps screenshots at an 8K pixel budget before allocating GPU and CPU buffers. |
| 153 | Screenshot queue | Counts bytes held by both queued and running screenshots so large images cannot exhaust memory by filling the queue. |
| 154 | Capture memory | Counts allocated raw buffer capacity against the frame budget, including unused capacity in a readback buffer. |
| 155 | Screenshot accuracy | Rejects a picture after a failed present so a screenshot cannot show a frame the display never accepted. |
| 156 | Report accuracy | Leaves a timed-out report without images when no new frame arrived after F9, even if a previous picture is available. |
| 157 | Generated frames | Includes successfully presented FSR-generated pictures in F9 reports so visual issues between game frames can be captured. |
| 158 | Report notices | Shows whether a saved report contains all pictures, only some or none. |
| 159 | Report diagnostics | Records how many frames were requested and how many readbacks failed, alongside the number written. |
| 160 | Report allocation failures | Releases collected frames and shows a localized notice when there is insufficient memory to assemble or enqueue a report. |
| 161 | Screenshot allocation failures | Reports insufficient memory separately from having no screen image available. |
| 162 | Saved controller assignments | Signals a disconnect for an assigned player controller even if no button has been pressed this session. |
| 163 | Player routing | Clears a queued disconnect when the player deliberately changes that port's assignment or resets its automatic order. |
| 164 | Automatic joining | Fills the first vacant automatic port when a new controller joins, without moving controllers already in play or masking a disconnect. |
| 165 | Controller remaps | Keeps menu-owned controls out of gameplay until release when the driver changes the controller layout. |
| 166 | Player-order reset | Recognizes a release followed by a fresh joining press in the same input poll. |
| 167 | Controller history | Saves changed port history on the file worker so storage delays do not hold up input polling. |
| 168 | Controller history | Uses the durable atomic writer to update remembered paths, including retrying transient Windows file locks. |
| 169 | Steering wheel detection | Retries automatic layout discovery for a wheel whose first open or mapping attempt failed. |
| 170 | Steering wheel reconnects | Releases stale device identities before opening a newly added wheel so it can reclaim its saved port. |
| 171 | Wheel force feedback | Retries transient haptic open and effect creation failures while retaining vibration as a fallback. |
| 172 | Wheel force feedback | Recreates an effect whose update or start failed so the controller can recover from an invalid effect handle. |
| 173 | Control binding | Cancels an in-progress binding if the explicitly assigned controller is removed, replaced or remapped. |
| 174 | Controller test | Requires the same controller to hold the exit button for the full second. |
| 175 | Keyboard and controller routing | Applies the player-one shortcut buttons before drawing or testing the revised assignments. |
| 176 | Memory card writes | Uses the atomic writer's exclusive temporary names so an existing entry at the old staging filename cannot block or be truncated by a save. |
| 177 | Memory card mounting | Leaves legacy temporary files alone and excludes them from the playable card directory. |
| 178 | Memory card reads | Checks the mounted header and file size on the open source before returning payload to the game. |
| 179 | Memory card updates | Refuses writes, metadata changes and renames when the file no longer matches the mounted entry. |
| 180 | Memory card deletion | Verifies the mounted entry before allowing a guest deletion, preserving a different save copied to that path. |
| 181 | Memory card creation | Refuses a duplicate canonical save copied in after mounting and keeps the caller's file information intact. |
| 182 | Save file input | Checks that readback sources are regular files before opening them so another type of filesystem entry cannot stand in for the data. |
| 183 | Dropped save imports | Keeps a completed card copy playable when the original cannot be renamed to an archive filename. |
| 184 | Dropped save imports | Reuses an identical card copy on the next mount and archives the original only when its bytes still match the imported version. |
| 185 | Restore retry | Keeps a pending request when the selected backup cannot be opened or copied temporarily. |
| 186 | Restore journal | Retains a prepared journal and its staged files if the expected image or comparison copy temporarily cannot be read. |
| 187 | Restore timestamps | Stamps a resumed restoration at publication so an older staged timestamp cannot lose to a newer duplicate. |
| 188 | Restore publication | Verifies the live save again after making its backup and before publishing the replacement. |
| 189 | Memory card B | Refuses to move linked card directories during ejection or reinsertion. |
| 190 | Save on exit | Counts only card changes that succeeded when finishing pending writes on shutdown. |
| 191 | Timing metadata | Rejects malformed audio, frame-folder and index paths before trying to read media. |
| 192 | Video timing | Supports a video start offset for captures that start after the reference clock. |
| 193 | Audio timing | Supports an independent audio start offset when sound and video recordings start at different times. |
| 194 | Manual timing annotations | Requires whole frame numbers for frame-based annotations. |
| 195 | Indexed annotations | Rejects an annotation that names a retrace outside the captured frames. |
| 196 | Unindexed video | Detects gaps in numbered images so an omitted frame cannot shorten a measured interval. |
| 197 | Frame index parsing | Rejects retrace values that contain separators or other nondecimal characters. |
| 198 | Cue detection | Can require consecutive matching frames or audio windows to confirm a cue while reporting its onset. |
| 199 | Audio timing | Allows one specified channel to drive onset detection when the other contains unrelated sound. |
| 200 | Timing reports | Refuses duplicate interval labels so each result can be identified. |
| 201 | Timing reports | Records individual reference and candidate event timestamps in JSON. |
| 202 | Paired release publication | Rejects reused staging, destination or backup paths before moving any artifact. |
| 203 | Release backup safety | Preserves a backup left by a previous publication attempt. |
| 204 | Staged release files | Refuses two staged names that point to the same file through hard links. |
| 205 | Release destinations | Refuses directories and symbolic links in place of existing artifacts. |
| 206 | Release input safety | Detects a release destination hard-linked to a staged input before publication. |
| 207 | Release filesystem checks | Verifies each staged rename and backup can take place on its destination filesystem before publishing. |
| 208 | Release cleanup | Reports a retained backup separately after both new artifacts have been published successfully. |
| 209 | Benchmark measurement | Reports actual process CPU seconds on Windows using kernel and user times. |
| 210 | Benchmark timeouts | Preserves the last output from a timed-out run so its failure is diagnosable. |
| 211 | Benchmark output | Keeps only the diagnostic tail in memory for CPU-time runs. |
| 212 | Benchmark warming | Supports warm-up rounds before timed samples. |
| 213 | Benchmark reports | Can emit each sample and the regression verdict as JSON. |
| 214 | Picture logs | Stages logs before publication so an output link cannot overwrite unrelated files. |
| 215 | Picture capture setup | Keeps unrelated inherited game overrides out of the scene's capture process. |
| 216 | Picture capture completion | Checks the completed framebuffer record before publishing the frame capture. |
| 217 | Picture filenames | Rejects additional Windows device-name aliases and aliases followed by spaces. |
| 218 | Picture scene selection | Lists selected scenes without requiring a disc or renderer executable. |
| 219 | Picture reports | Publishes machine-readable metrics and failure details alongside the HTML report. |
| 220 | Dolphin configuration | Updates repeated sections so a later graphics setting cannot override the intended comparison setup. |
| 221 | Android build cache | Reads typed CMake cache entries without interpreting commented settings as configuration. |
| 222 | Android SDL discovery | Resolves relative SDL paths from the build folder and ignores an override marked missing by CMake. |
| 223 | Android licenses | Detects a missing license directory before preparing the Android download. |
| 224 | Android runtime safety | Refuses a package output that points at its runtime input archive. |
| 225 | Android version consistency | Rejects packaging a runtime built with a different configured project version. |
| 226 | Windows Android kit | Validates the version marker before combining the Android kit with desktop tools. |
| 227 | Windows Android packaging | Refuses a combined package output that aliases one of its source artifacts. |
| 228 | Memory card filenames | Bounds guest filename reads and rejects strings that run past guest memory without a terminating byte. |
| 229 | Memory card handles | Validates the file-info structure before reading or writing it and preserves its padding. |
| 230 | Memory card probing | Checks both probe outputs before either can be written. |
| 231 | Memory card free space | Checks both free-space outputs before returning either count. |
| 232 | Memory card checks | Validates the asynchronous check result buffer before storing the transfer count. |
| 233 | Memory card status | Validates the entire status structure before accessing any of its fields. |
| 234 | Card metadata updates | Publishes new guest offsets only after the underlying metadata update succeeds. |
| 235 | Input script files | Loads scripts from bounded UTF-8 files and accepts a leading encoding mark. |
| 236 | Input script selection | Reports conflicting inline and file-backed scripts for the same controller port. |
| 237 | Input script layout | Accepts newlines and whitespace around input steps for editable script files. |
| 238 | Input script comments | Accepts comments without mistaking commas inside them for input steps. |
| 239 | Scripted chords | Accepts simultaneous button presses such as `A+R` in one timed step. |
| 240 | Empty input scripts | Leaves a controller port disconnected when its script has no steps and no other input is assigned. |
