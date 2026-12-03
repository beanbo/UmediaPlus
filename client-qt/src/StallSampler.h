#pragma once
// GUI-stall sampler (03.11.2026). DebugRelay's heartbeat learns of a stall only once it is OVER:
// «UI STALL 653 ms (after stage: exo-open)» says how long the GUI thread was stuck, never on what.
// A heartbeat cannot do better — it runs on the very thread that is stuck. So a second, low-priority
// thread watches the beat's timestamp, and once the GUI thread is late by ~250 ms it interrupts it
// every ~100 ms with a reserved real-time signal. The handler only copies (no malloc, no locks, no
// unwinding): the registers and the used part of the stack go into a preallocated buffer. The
// watcher — not the handler — unwinds that copy (every other byte it reads goes through the kernel, so
// nothing it touches can fault), maps each PC to module+offset from the loader's list (dl_iterate_phdr),
// and when the beat is back logs, through the same UmpDebug channel as the UI STALL line:
//   STALL STACK 653 ms (n=4): libumediaplus_client_armeabi-v7a.so+0x1a2b3c ExoEngine::open x4 | …
// (innermost frame first; "xK" = in K of the n samples; «…+N» = N frames left out), plus
//   STALL JAVA 653 ms (3/4): UmpExoPlayer.open:412 | …    when the GUI thread was inside Java (JNI).
// tools/symbolize_stall/symbolize.py turns the offsets into function + file:line against the
// unstripped .so archived per versionCode. Without a stall nothing happens: no signal, no
// allocation, one atomic store per beat. Kill switch: UMP_STALL_SAMPLER=0. Android only (the TV);
// elsewhere install()/beat()/captureCurrentThread() are no-ops.
//
// The portable core below (EHABI decoding, the armv7 unwinder, choosing what to print) is plain code
// over an abstract memory reader, so tests/stall_sampler checks it on the desktop against
// llvm-readelf's own decoding of the TV's .so files.
#include <QtGlobal>
#include <QByteArray>
#include <QList>
#include <QString>

namespace StallSampler {

// GUI thread, once, from UmpDebug::install(): records the GUI thread, installs the signal handler,
// starts the watcher. Reads UMP_STALL_SAMPLER (0 = off), UMP_STALL_SAMPLE_AFTER_MS,
// UMP_STALL_SAMPLE_EVERY_MS and the UMP_TEST_STALL_* / UMP_STALL_SELFTEST verification hooks.
void install();
// Qt Quick's render thread, once (DebugRelay's first-frame hook): sampled along with the GUI thread, its
// stack is logged as «STALL RENDER …» when the GUI thread was waiting on it (a QWaitCondition: the sync).
void setRenderThread();
// GUI thread, every DebugRelay heartbeat. stallMs > 0 = this very beat closed a «UI STALL stallMs»
// (the samples taken during it get logged); active = the application is in the foreground.
void beat(qint64 stallMs, bool active);
// Any thread: logs «THREAD STACK (why) tid N name: frames» for the calling thread, once per process
// per call site kind — for warnings that say a thread did something wrong but not where.
void captureCurrentThread(const QString &why);
// DebugRelay's UI STALL threshold: UMP_STALL_MS (discovery runs lower it), else 400 ms.
int stallThresholdMs();

namespace core {

// Everything the unwinder reads goes through here, bounds-checked: the stack copy or a mapped
// module — never a raw pointer that a (possibly stale) stack slot handed over.
class Memory
{
public:
    virtual ~Memory() = default;
    virtual bool read32(quint64 addr, quint32 *out) const = 0;
    bool read16(quint64 addr, quint16 *out) const;
};

// What the unwinder needs to know about code: is an address inside an executable segment of a
// loaded module, and where is that module's .ARM.exidx (absolute address, entry count).
class CodeMap
{
public:
    virtual ~CodeMap() = default;
    virtual bool isCode(quint64 addr) const = 0;
    virtual bool exidxFor(quint64 pc, quint64 *exidx, quint32 *count) const = 0;
};

struct ArmRegs { quint32 r[16] = {}; };   // r13 = sp, r14 = lr, r15 = pc (bit 0 set = Thumb)

// ARM EHABI ("Exception Handling ABI for the ARM Architecture", §6–§10): the unwind opcode bytes of
// the .ARM.exidx entry covering `pc`. False = no entry, EXIDX_CANTUNWIND or an unknown model.
bool ehabiOpcodes(const Memory &m, quint64 exidx, quint32 count, quint32 pc, QByteArray *ops,
                  quint32 *fnStart = nullptr);
// One virtual unwind step: applies the opcodes to `regs`; pc = lr when r15 was not popped.
bool ehabiExecute(const QByteArray &ops, ArmRegs *regs, const Memory &m);
// Does a BL/BLX sit right before `ra`? (Thumb when bit 0 is set.) Filters stale stack words.
bool armCallPrecedes(const Memory &m, quint32 ra);

struct UnwindStats { int ehabi = 0, fp = 0, scan = 0; };
// armv7 unwind from interrupted registers over a stack copy: EHABI where the module has tables,
// else the r7/r11 frame-record chain, else a scan up the stack for the nearest valid frame record
// (how it gets past JIT-compiled Java and assembly without tables). Appends "lookup" addresses,
// innermost first: the exact pc for frame 0, (return address & ~1) - 1 — inside the call
// instruction — for every caller, so a symbolizer names the calling line.
void unwindArm(ArmRegs regs, bool thumb, const CodeMap &code, const Memory &mem, quint64 stackHi,
               int maxFrames, QList<quint64> *out, UnwindStats *stats = nullptr);

// x86/x86_64/arm64: no table interpreter there, so a scan of the copied stack for words that are return
// addresses — inside a library's code, right after a call instruction (and for x86 `call rel32`, a call
// whose target is code too). Appends pc, then each such word - 1, innermost first.
using CallCheck = bool (*)(const Memory &, const CodeMap &, quint64);
bool x86CallPrecedes(const Memory &m, const CodeMap &code, quint64 ra);
bool a64CallPrecedes(const Memory &m, const CodeMap &code, quint64 ra);
void scanStack(quint64 pc, quint64 sp, quint64 stackHi, int word, const CodeMap &code, const Memory &mem,
               CallCheck precedes, int maxFrames, QList<quint64> *out, UnwindStats *stats = nullptr);

// The most typical of several samples (frame keys innermost first): the one whose frames are
// shared by the most samples in total. counts[i] = in how many samples its i-th frame appears.
int representative(const QList<QList<quint64>> &samples, QList<int> *counts);
// Which frames of that sample to print within `budget`: indices, innermost first; a negative entry
// -N stands for N frames left out. Keeps the leaf side and runs up to the innermost frame of our
// own code that most samples share (the culprit, usually) plus a few of its callers.
QList<int> chooseFrames(const QList<bool> &isApp, const QList<int> &counts, int samples, int budget = 20);
// "void Foo<int>::bar(int, QString const&) const" → "Foo<int>::bar", capped at `maxLen` characters.
QString shortName(const QString &demangled, int maxLen = 90);

} // namespace core
} // namespace StallSampler
