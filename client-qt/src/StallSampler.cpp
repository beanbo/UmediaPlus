// GUI-stall sampler — see StallSampler.h for what and why (03.11.2026).
#include "StallSampler.h"

#include <QHash>
#include <QSet>
#include <QtAlgorithms>
#include <cstring>
#include <QStringList>

namespace StallSampler {

int stallThresholdMs()
{
    // UMP_STALL_MS lowers it for discovery runs on the fast emulator (the beat is 100 ms, so 160
    // means "a block of ~60 ms"); below ~110 every scheduler hiccup of the beat itself would count.
    static const int ms = [] {
        bool ok = false;
        const int v = qEnvironmentVariableIntValue("UMP_STALL_MS", &ok);
        return ok && v >= 110 ? v : 400;
    }();
    return ms;
}

namespace core {

bool Memory::read16(quint64 addr, quint16 *out) const
{
    if (addr & 1)
        return false;
    quint32 w = 0;
    if (!read32(addr & ~quint64(3), &w))
        return false;
    *out = quint16((addr & 2) ? (w >> 16) : (w & 0xFFFF));   // little-endian
    return true;
}

// EHABI's self-relative 31-bit offsets (§4.4.2); addresses are 32-bit on armv7.
static quint64 prel31(quint64 where, quint32 w)
{
    return (where + quint64(qint64(qint32(w << 1) >> 1))) & 0xFFFFFFFFu;
}

bool ehabiOpcodes(const Memory &m, quint64 exidx, quint32 count, quint32 pc, QByteArray *ops, quint32 *fnStart)
{
    if (!count)
        return false;
    // The last entry whose function starts at or before pc: the table is sorted by function address
    // and an entry covers everything up to the next one.
    qint64 lo = 0, hi = qint64(count) - 1, found = -1;
    while (lo <= hi) {
        const qint64 mid = (lo + hi) / 2;
        const quint64 e = exidx + quint64(mid) * 8;
        quint32 w0 = 0;
        if (!m.read32(e, &w0))
            return false;
        if (prel31(e, w0) <= pc) {
            found = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    if (found < 0)
        return false;
    const quint64 e = exidx + quint64(found) * 8;
    quint32 w0 = 0, w1 = 0;
    if (!m.read32(e, &w0) || !m.read32(e + 4, &w1))
        return false;
    if (fnStart)
        *fnStart = quint32(prel31(e, w0));
    if (w1 == 1)
        return false;   // EXIDX_CANTUNWIND
    ops->clear();
    // Opcode bytes sit most-significant first inside each word (§10.2).
    auto take = [ops](quint32 w, int fromByte) {
        for (int b = fromByte; b < 4; ++b)
            ops->append(char((w >> (24 - 8 * b)) & 0xFF));
    };
    if (w1 & 0x80000000u) {   // compact model inlined in the index: personality 0 only (§6.3)
        if ((w1 >> 24) & 0x0F)
            return false;
        take(w1, 1);
        return true;
    }
    const quint64 tab = prel31(e + 4, w1);   // .ARM.extab
    quint32 h = 0;
    if (!m.read32(tab, &h))
        return false;
    int extra = 0;
    quint64 next = 0;
    if (h & 0x80000000u) {   // compact model in the table: Su16 (3 opcodes) or Lu16/Lu32 (+N words)
        const int index = (h >> 24) & 0x0F;
        if (index == 0) {
            take(h, 1);
            return true;
        }
        if (index != 1 && index != 2)
            return false;
        extra = (h >> 16) & 0xFF;
        take(h, 2);
        next = tab + 4;
    } else {
        // Generic model: a prel31 to the personality routine (__gxx_personality_v0), then the opcodes
        // in the Lu16 layout — every assembler (GNU as, LLVM, armasm) emits them this way.
        quint32 d = 0;
        if (!m.read32(tab + 4, &d))
            return false;
        extra = (d >> 24) & 0xFF;
        take(d, 1);
        next = tab + 8;
    }
    for (int i = 0; i < extra; ++i) {
        quint32 w = 0;
        if (!m.read32(next + 4 * quint64(i), &w))
            return false;
        take(w, 0);
    }
    return true;
}

bool ehabiExecute(const QByteArray &ops, ArmRegs *regs, const Memory &m)
{
    quint32 vsp = regs->r[13];
    bool pcSet = false;
    const int n = int(ops.size());
    auto at = [&ops](int i) { return quint8(ops.at(i)); };
    // Pops the registers in `mask` (bit k = register base + k), lowest register at the lowest
    // address. Popping r13 sets vsp to the loaded value once the whole list is read (§10.3 note 1).
    auto pop = [&](quint32 mask, int base) -> bool {
        bool spPopped = false;
        quint32 newSp = 0;
        for (int k = 0; k < 16; ++k) {
            if (!(mask & (1u << k)))
                continue;
            quint32 v = 0;
            if (!m.read32(vsp, &v))
                return false;
            vsp += 4;
            const int r = base + k;
            if (r > 15)
                return false;
            if (r == 13) {
                spPopped = true;
                newSp = v;
            } else {
                regs->r[r] = v;
            }
            if (r == 15)
                pcSet = true;
        }
        if (spPopped)
            vsp = newSp;
        return true;
    };
    for (int i = 0; i < n;) {
        const quint8 b = at(i++);
        if ((b & 0xC0) == 0x00) {                 // 00xxxxxx: vsp += (x << 2) + 4
            vsp += ((b & 0x3Fu) << 2) + 4;
        } else if ((b & 0xC0) == 0x40) {          // 01xxxxxx: vsp -= (x << 2) + 4
            vsp -= ((b & 0x3Fu) << 2) + 4;
        } else if ((b & 0xF0) == 0x80) {          // 1000iiii iiiiiiii: pop r4–r15 under mask
            if (i >= n)
                return false;
            const quint32 mask = (quint32(b & 0x0F) << 8) | at(i++);
            if (!mask || !pop(mask, 4))           // mask 0 = "refuse to unwind"
                return false;
        } else if ((b & 0xF0) == 0x90) {          // 1001nnnn: vsp = r[n] (13, 15 reserved)
            const int r = b & 0x0F;
            if (r == 13 || r == 15)
                return false;
            vsp = regs->r[r];
        } else if ((b & 0xF0) == 0xA0) {          // 1010Lnnn: pop r4–r[4+n] (+ r14 when L)
            const quint32 mask = (0xFFu >> (7 - (b & 7))) | ((b & 0x08) ? (1u << 10) : 0u);
            if (!pop(mask, 4))
                return false;
        } else if (b == 0xB0) {                   // finish
            break;
        } else if (b == 0xB1) {                   // 10110001 0000iiii: pop r0–r3 under mask
            if (i >= n)
                return false;
            const quint8 mask = at(i++);
            if (!mask || (mask & 0xF0) || !pop(mask, 0))
                return false;
        } else if (b == 0xB2) {                   // 10110010 uleb128: vsp += 0x204 + (v << 2)
            quint32 v = 0;
            int shift = 0;
            quint8 c = 0;
            do {
                if (i >= n || shift > 28)
                    return false;
                c = at(i++);
                v |= quint32(c & 0x7F) << shift;
                shift += 7;
            } while (c & 0x80);
            vsp += 0x204 + (v << 2);
        } else if (b == 0xB3) {                   // VFP D[s]–D[s+c] saved by FSTMFDX
            if (i >= n)
                return false;
            vsp += ((at(i++) & 0x0Fu) + 1) * 8 + 4;
        } else if ((b & 0xF8) == 0xB8) {          // VFP D[8]–D[8+n] by FSTMFDX
            vsp += ((b & 7u) + 1) * 8 + 4;
        } else if (b == 0xC6 || b == 0xC8 || b == 0xC9) {   // iWMMXt wR[s..], VFP D[16+s..], D[s..] (VPUSH)
            if (i >= n)
                return false;
            vsp += ((at(i++) & 0x0Fu) + 1) * 8;
        } else if (b == 0xC7) {                   // iWMMXt wCGR under mask
            if (i >= n)
                return false;
            const quint8 mask = at(i++);
            if (!mask || (mask & 0xF0))
                return false;
            vsp += 4 * quint32(qPopulationCount(mask));
        } else if ((b & 0xF8) == 0xC0) {          // C0–C5: iWMMXt wR[10]–wR[10+n]
            vsp += ((b & 7u) + 1) * 8;
        } else if ((b & 0xF8) == 0xD0) {          // VFP D[8]–D[8+n] (VPUSH)
            vsp += ((b & 7u) + 1) * 8;
        } else {                                  // B4–B7, CA–CF, D8–FF: spare
            return false;
        }
    }
    regs->r[13] = vsp;
    if (!pcSet)
        regs->r[15] = regs->r[14];
    return true;
}

bool armCallPrecedes(const Memory &m, quint32 ra)
{
    if (ra & 1) {   // Thumb
        const quint32 a = ra & ~1u;
        if (a < 4)
            return false;
        quint16 h1 = 0, h2 = 0;
        if (!m.read16(a - 2, &h2))
            return false;
        if ((h2 & 0xFF87) == 0x4780)   // BLX Rm (16-bit)
            return true;
        if (!m.read16(a - 4, &h1))
            return false;
        return (h1 & 0xF800) == 0xF000 && (h2 & 0xC000) == 0xC000;   // BL / BLX imm (32-bit)
    }
    if ((ra & 3) || ra < 4)
        return false;
    quint32 w = 0;
    if (!m.read32(ra - 4, &w))
        return false;
    if ((w & 0x0FFFFFF0) == 0x012FFF30 && (w >> 28) != 0xF)   // BLX Rm
        return true;
    if ((w & 0xFE000000) == 0xFA000000)                        // BLX imm
        return true;
    return (w & 0x0F000000) == 0x0B000000 && (w >> 28) != 0xF; // BL
}

// Right after an `svc #0`: the thread sits in a syscall, i.e. in one of bionic's syscall stubs, which
// keep the caller's r7 in ip (r12) while r7 holds the syscall number. Blocking in a syscall is the
// commonest stall of all (futex, read, binder), so this one case is worth knowing about.
static bool afterSvc(const Memory &m, quint32 pc, bool thumb)
{
    if (thumb) {
        quint16 h = 0;
        return m.read16((pc & ~1u) - 2, &h) && h == 0xDF00;
    }
    quint32 w = 0;
    return !(pc & 3) && m.read32(pc - 4, &w) && w == 0xEF000000;
}

// A frame record — {saved r7/r11, saved lr} — at `at`: lr must be a real return address and the
// saved frame pointer must point further up the stack (or be 0, the outermost frame).
static bool frameRecord(const Memory &m, const CodeMap &code, quint64 at, quint64 stackHi, quint32 *fp, quint32 *lr)
{
    if ((at & 3) || at + 8 > stackHi)
        return false;
    if (!m.read32(at, fp) || !m.read32(at + 4, lr))
        return false;
    if (!code.isCode(*lr & ~1u) || !armCallPrecedes(m, *lr))
        return false;
    return *fp == 0 || (*fp > at && quint64(*fp) + 8 <= stackHi && !(*fp & 3));
}

// Frame 0 only: is pc still inside its function's prologue — every instruction from the entry up to pc
// a push / vpush / `sub sp` / frame-pointer set-up? Then undo exactly those. EHABI tables describe the
// function BODY, and clang's begin with "vsp = r7": until the prologue's `add r7, sp, #n` has run, r7 is
// still the caller's, and the step silently skips a frame. Measured on real armv7 code stopped at random
// instructions (the sampler's unicorn harness): 87 % of stacks exact without this, the rest one frame short.
static bool prologueStep(const Memory &m, const CodeMap &code, quint32 fnStart, bool thumb, ArmRegs *regs)
{
    const quint32 pc = regs->r[15] & ~1u;
    quint32 a = fnStart & ~1u;
    if (pc < a || pc - a > 40)
        return false;
    // Offsets are from the sp at entry (= the caller's sp): `depth` bytes are below it so far.
    quint32 depth = 0;
    qint64 slot[16];
    for (qint64 &x : slot)
        x = -1;
    auto pushed = [&](quint32 mask) {   // lowest register at the lowest address
        const int n = qPopulationCount(mask);
        depth += 4 * quint32(n);
        int i = 0;
        for (int r = 0; r < 16; ++r)
            if (mask & (1u << r))
                slot[r] = qint64(depth) - 4 * i++;   // = entry sp - address
    };
    while (a < pc) {
        if (thumb) {
            quint16 h = 0, h2 = 0;
            if (!m.read16(a, &h))
                return false;
            if ((h & 0xF800) >= 0xE800) {   // 32-bit Thumb-2
                if (!m.read16(a + 2, &h2))
                    return false;
                if (h == 0xE92D)                                         // push.w {…}
                    pushed(h2 & 0x5FFF);
                else if (h == 0xF84D && (h2 & 0x0FFF) == 0x0D04)        // str.w rT, [sp, #-4]!
                    pushed(1u << (h2 >> 12));
                else if (h == 0xED2D && ((h2 & 0x0E00) == 0x0A00))     // vpush {d…} / {s…}
                    depth += quint32(h2 & 0xFF) * 4;
                else
                    return false;
                a += 4;
                continue;
            }
            if ((h & 0xF500) == 0xB100 && depth == 0) {                  // cbz/cbnz before the push: a
                // shrink-wrapped early exit. Only when it jumps past pc can the push below have run.
                const quint32 target = a + 4 + ((((h >> 9) & 1u) << 6) | (((h >> 3) & 0x1Fu) << 1));
                if (target <= pc)
                    return false;
            } else if (((h & 0xF800) == 0x2800 || (h & 0xF800) == 0x2000) && depth == 0) {
                // cmp / movs rN, #imm ahead of the push: the guard's own set-up
            } else if ((h & 0xFE00) == 0xB400)                           // push {…[, lr]}
                pushed((h & 0xFF) | ((h & 0x100) ? 0x4000u : 0u));
            else if ((h & 0xFF80) == 0xB080)                             // sub sp, #imm
                depth += (h & 0x7Fu) * 4;
            else if ((h & 0xFF00) != 0xAF00 && h != 0x466F)              // add r7, sp, #imm / mov r7, sp
                return false;
            a += 2;
        } else {
            quint32 w = 0;
            if (!m.read32(a, &w))
                return false;
            if ((w & 0xFFFF0000) == 0xE92D0000)                          // push {…}
                pushed(w & 0xFFFF);
            else if ((w & 0xFFFF0FFF) == 0xE52D0004)                     // str rT, [sp, #-4]!
                pushed(1u << ((w >> 12) & 0xF));
            else if ((w & 0xFFFF0E00) == 0xED2D0A00)                     // vpush
                depth += (w & 0xFF) * 4;
            else if ((w & 0xFFFFF000) == 0xE24DD000) {                   // sub sp, sp, #imm (rotated)
                const quint32 rot = 2 * ((w >> 8) & 0xF), imm = w & 0xFF;
                depth += rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
            } else if ((w & 0xFFFFF000) != 0xE28DB000 && w != 0xE1A0B00D) // add r11, sp, #imm / mov r11, sp
                return false;
            a += 4;
        }
    }
    const quint32 entrySp = regs->r[13] + depth;
    quint32 lr = regs->r[14];
    if (slot[14] >= 0 && !m.read32(entrySp - quint32(slot[14]), &lr))
        return false;
    if (!code.isCode(lr & ~1u) || !armCallPrecedes(m, lr))
        return false;
    for (int r : {4, 5, 6, 7, 8, 9, 10, 11})
        if (slot[r] >= 0) {
            quint32 v = 0;
            if (m.read32(entrySp - quint32(slot[r]), &v))
                regs->r[r] = v;
        }
    regs->r[13] = entrySp;
    regs->r[14] = lr;
    regs->r[15] = lr;
    return true;
}

void unwindArm(ArmRegs regs, bool thumb, const CodeMap &code, const Memory &mem, quint64 stackHi,
               int maxFrames, QList<quint64> *out, UnwindStats *stats)
{
    UnwindStats scratch;
    UnwindStats &st = stats ? *stats : scratch;
    if (thumb)
        regs.r[15] |= 1;
    out->append(regs.r[15] & ~1u);
    const bool inSyscall = afterSvc(mem, regs.r[15], thumb);
    if (inSyscall)
        regs.r[7] = regs.r[12];
    // Clang keeps r7 frame records in Thumb code — ours and Qt's prebuilt libs alike (checked on the
    // 6.11 armv7 kit: `push {r4-r7, lr}; add r7, sp, #12` all over) — so where the tables give up
    // (JIT-compiled Java, hand-written assembly) the chain or a scan for it usually carries on.
    constexpr quint64 kScanBytes = 64 * 1024;
    for (bool first = true; out->size() < maxFrames; first = false) {
        const quint32 pc = regs.r[15], sp = regs.r[13];
        bool stepped = false;
        quint64 exidx = 0;
        quint32 count = 0;
        QByteArray ops;
        // A caller's pc is a return address: look up the call instruction (pc - 1), not what follows
        // it — after a call to a noreturn function that is already the next function.
        quint32 fnStart = 0;
        if (code.exidxFor(pc & ~1u, &exidx, &count)
            && ehabiOpcodes(mem, exidx, count, first ? (pc & ~1u) : (pc & ~1u) - 1, &ops, &fnStart)) {
            ArmRegs next = regs;
            if (first && prologueStep(mem, code, fnStart, thumb, &next)) {
                regs = next;
                stepped = true;
                ++st.ehabi;
            } else if (ehabiExecute(ops, &next, mem)) {
                const quint32 npc = next.r[15], nsp = next.r[13];
                if (npc == 0)
                    return;   // the outermost frame says so
                if ((nsp > sp || (first && nsp == sp)) && nsp < stackHi && code.isCode(npc & ~1u)
                    && armCallPrecedes(mem, npc)) {
                    regs = next;
                    stepped = true;
                    ++st.ehabi;
                }
            }
        }
        if (!stepped && first && inSyscall) {   // a syscall stub is a leaf: its caller is in lr
            const quint32 lr = regs.r[14];
            if (code.isCode(lr & ~1u) && armCallPrecedes(mem, lr)) {
                regs.r[15] = lr;
                stepped = true;
                ++st.fp;
            }
        }
        if (!stepped) {
            // The frame-pointer register of this frame's instruction set first, then the other one:
            // an ARM-mode leaf (libc's assembly) sits on Thumb callers whose chain runs through r7.
            const bool t = first ? thumb : (pc & 1);
            for (const int reg : {t ? 7 : 11, t ? 11 : 7}) {
                const quint32 fp = regs.r[reg];
                quint32 nfp = 0, nlr = 0;
                if (fp >= sp && frameRecord(mem, code, fp, stackHi, &nfp, &nlr)) {
                    regs.r[15] = nlr;
                    regs.r[14] = nlr;
                    regs.r[13] = fp + 8;
                    regs.r[7] = regs.r[11] = nfp;
                    stepped = true;
                    ++st.fp;
                    break;
                }
            }
        }
        if (!stepped) {
            // The nearest frame record further up whose own saved frame pointer leads to another
            // valid one: two links make a stale pair of words that merely look like one unlikely.
            for (quint64 a = (quint64(sp) + 3) & ~quint64(3); a + 8 <= stackHi && a < quint64(sp) + kScanBytes; a += 4) {
                quint32 nfp = 0, nlr = 0, f2 = 0, l2 = 0;
                if (!frameRecord(mem, code, a, stackHi, &nfp, &nlr))
                    continue;
                if (nfp && !frameRecord(mem, code, nfp, stackHi, &f2, &l2))
                    continue;
                regs.r[15] = nlr;
                regs.r[14] = nlr;
                regs.r[13] = quint32(a + 8);
                regs.r[7] = regs.r[11] = nfp;
                stepped = true;
                ++st.scan;
                break;
            }
        }
        if (!stepped)
            return;
        out->append((regs.r[15] & ~1u) - 1);
    }
}

static bool readByte(const Memory &m, quint64 a, quint8 *out)
{
    quint32 w = 0;
    if (!m.read32(a & ~quint64(3), &w))
        return false;
    *out = quint8(w >> (8 * (a & 3)));
    return true;
}

bool x86CallPrecedes(const Memory &m, const CodeMap &code, quint64 ra)
{
    quint8 b[7];   // b[i] = the byte at ra - 7 + i
    for (int i = 0; i < 7; ++i)
        if (!readByte(m, ra - 7 + quint64(i), &b[i]))
            return false;
    if (b[2] == 0xE8) {   // call rel32 — and its target must be code too, which stale words rarely manage
        qint32 rel = 0;
        memcpy(&rel, b + 3, 4);
        if (code.isCode(ra + quint64(qint64(rel))))
            return true;
    }
    return (b[1] == 0xFF && b[2] == 0x15)              // call [rip + disp32]
        || (b[1] == 0xFF && (b[2] & 0xF8) == 0x90)     // call [reg + disp32]
        || (b[3] == 0xFF && b[4] == 0x54)              // call [rsp + disp8] (SIB)
        || (b[4] == 0xFF && (b[5] & 0xF8) == 0x50)     // call [reg + disp8]
        || (b[5] == 0xFF && (b[6] & 0xF8) == 0xD0)     // call reg
        || (b[5] == 0xFF && (b[6] & 0xF8) == 0x10);    // call [reg]
}

bool a64CallPrecedes(const Memory &m, const CodeMap &, quint64 ra)
{
    quint32 w = 0;
    if ((ra & 3) || !m.read32(ra - 4, &w))
        return false;
    return (w & 0xFC000000) == 0x94000000 || (w & 0xFFFFFC1F) == 0xD63F0000;   // BL / BLR
}

void scanStack(quint64 pc, quint64 sp, quint64 stackHi, int word, const CodeMap &code, const Memory &mem,
               CallCheck precedes, int maxFrames, QList<quint64> *out, UnwindStats *stats)
{
    out->append(pc);
    for (quint64 a = (sp + quint64(word) - 1) & ~quint64(word - 1); a + quint64(word) <= stackHi && out->size() < maxFrames;
         a += quint64(word)) {
        quint32 lo = 0, hi = 0;
        if (!mem.read32(a, &lo) || (word == 8 && !mem.read32(a + 4, &hi)))
            break;
        const quint64 v = (quint64(hi) << 32) | lo;
        if (!code.isCode(v) || !precedes(mem, code, v))
            continue;
        if (out->last() == v - 1)
            continue;
        out->append(v - 1);
        if (stats)
            ++stats->scan;
    }
}

int representative(const QList<QList<quint64>> &samples, QList<int> *counts)
{
    QHash<quint64, int> freq;
    for (const QList<quint64> &s : samples) {
        QSet<quint64> seen;
        for (quint64 f : s)
            if (!seen.contains(f)) {
                seen.insert(f);
                ++freq[f];
            }
    }
    int best = -1;
    qint64 bestScore = -1;
    for (int i = 0; i < samples.size(); ++i) {
        qint64 score = 0;
        for (quint64 f : samples[i])
            score += freq.value(f);
        if (score > bestScore) {
            bestScore = score;
            best = i;
        }
    }
    counts->clear();
    if (best >= 0)
        for (quint64 f : samples[best])
            counts->append(freq.value(f));
    return best;
}

QList<int> chooseFrames(const QList<bool> &isApp, const QList<int> &counts, int samples, int budget)
{
    const int len = int(counts.size());
    const int majority = (samples + 1) / 2;
    int culprit = -1;
    for (int i = 0; i < len && culprit < 0; ++i)
        if (isApp.value(i) && counts[i] >= majority)
            culprit = i;
    for (int i = 0; i < len && culprit < 0; ++i)
        if (isApp.value(i))
            culprit = i;
    // Up to our innermost shared frame plus three of its callers: who called the culprit matters,
    // the event loop and main() below that never do.
    const int end = culprit >= 0 ? qMin(len, culprit + 4) : qMin(len, budget);
    QList<int> out;
    if (end <= budget) {
        for (int i = 0; i < end; ++i)
            out << i;
    } else {
        const int head = qMin(8, budget / 2), tail = budget - head;
        for (int i = 0; i < head; ++i)
            out << i;
        out << -(end - tail - head);
        for (int i = end - tail; i < end; ++i)
            out << i;
    }
    if (end < len)
        out << -(len - end);
    return out;
}

QString shortName(const QString &demangled, int maxLen)
{
    QString s = demangled.trimmed();
    // Member-function qualifiers, then the argument list: the last balanced "(…)" at the end.
    for (bool again = true; again;) {
        again = false;
        for (const QLatin1String q : {QLatin1String(" const"), QLatin1String(" volatile"), QLatin1String(" &&"),
                                      QLatin1String(" &")})
            if (s.endsWith(q)) {
                s.chop(q.size());
                again = true;
            }
    }
    if (s.endsWith(QLatin1Char(')'))) {
        int depth = 0;
        for (int i = int(s.size()) - 1; i >= 0; --i) {
            if (s[i] == QLatin1Char(')'))
                ++depth;
            else if (s[i] == QLatin1Char('(') && --depth == 0) {
                s.truncate(i);
                break;
            }
        }
    }
    // A return type in front (template functions demangle with one): cut at the last space outside
    // <…> and (…) — but not inside "operator new" and the like.
    int angle = 0, paren = 0, cut = -1;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s[i];
        if (c == QLatin1Char('<')) ++angle;
        else if (c == QLatin1Char('>')) --angle;
        else if (c == QLatin1Char('(')) ++paren;
        else if (c == QLatin1Char(')')) --paren;
        else if (c == QLatin1Char(' ') && angle <= 0 && paren <= 0 && !s.left(i).endsWith(QLatin1String("operator")))
            cut = i;
    }
    if (cut >= 0)
        s = s.mid(cut + 1);
    if (s.size() > maxLen) {   // template arguments go first, then the head
        QString t;
        int depth = 0;
        for (const QChar c : std::as_const(s)) {
            if (c == QLatin1Char('<')) {
                if (depth++ == 0)
                    t += QStringLiteral("<...>");
            } else if (c == QLatin1Char('>')) {
                --depth;
            } else if (depth == 0) {
                t += c;
            }
        }
        s = t;
    }
    if (s.size() > maxLen)
        s = QStringLiteral("...") + s.right(maxLen - 3);
    return s;
}

} // namespace core
} // namespace StallSampler

#ifndef Q_OS_ANDROID

namespace StallSampler {
void install() {}
void setRenderThread() {}
void beat(qint64, bool) {}
void captureCurrentThread(const QString &) {}
} // namespace StallSampler

#else   // ---------------------------------------------------------------- Android runtime

#include "DebugRelay.h"   // UmpDebug::note / mark — the channel that reaches tv_debug.log
#include <QCoreApplication>
#include <QThreadPool>
#include <QTimer>
#include <QJniEnvironment>
#include <QJniObject>
#include <algorithm>
#include <atomic>
#include <memory>
#include <thread>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <ctime>
#include <cxxabi.h>
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/ucontext.h>
#include <unistd.h>

#ifndef PT_ARM_EXIDX
#define PT_ARM_EXIDX 0x70000001
#endif

// The verification hook's victims (UMP_TEST_STALL_MS): exported C names, so a STALL STACK names them
// even before symbolize.py has seen the build. Never called unless that variable is set.
extern "C" Q_DECL_EXPORT __attribute__((noinline)) void ump_test_stall_spin(int ms)
{
    timespec t0{}, t{};
    clock_gettime(CLOCK_MONOTONIC, &t0);
    volatile quint64 sink = 0;
    do {
        for (int i = 0; i < 20000; ++i)
            sink = sink + quint64(i) * 2654435761u;
        clock_gettime(CLOCK_MONOTONIC, &t);
    } while ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000 < ms);
}
extern "C" Q_DECL_EXPORT __attribute__((noinline)) void ump_test_stall_sleep(int ms)
{
    timespec d{ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&d, &d) != 0 && errno == EINTR) {}
}
extern "C" Q_DECL_EXPORT __attribute__((noinline)) void ump_test_stall_outer(int ms, int sleep)
{
    if (sleep)
        ump_test_stall_sleep(ms);
    else
        ump_test_stall_spin(ms);
    asm volatile("" ::: "memory");   // no tail call: this frame must stay on the stack
}
// UMP_TEST_THREAD_WARNING=1: a QObject parented to the application from a pool thread — Qt then
// warns «QObject: Cannot create children for a parent that is in a different thread», the very
// message the TV logs at startup, and the THREAD STACK it triggers must name this function.
extern "C" Q_DECL_EXPORT __attribute__((noinline)) void ump_test_thread_warning()
{
    QObject probe(QCoreApplication::instance());
    asm volatile("" ::: "memory");
}

namespace StallSampler {
namespace {

constexpr int kMaxSamples = 20;
constexpr int kMaxFrames = 64;
constexpr size_t kStackCopy = 256 * 1024;   // the GUI thread's used stack is far smaller; deeper is lost

qint64 monoUs()
{
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return qint64(t.tv_sec) * 1000000 + t.tv_nsec / 1000;
}
qint64 monoMs() { return monoUs() / 1000; }
void sleepUs(long us)
{
    timespec d{us / 1000000, (us % 1000000) * 1000L};
    while (nanosleep(&d, &d) != 0 && errno == EINTR) {}
}

// One capture: the requester fills the inputs and sends the signal, the handler (on the target
// thread) fills the outputs. A state machine instead of a lock — the handler may not block.
enum : int { Idle = 0, Requested = 1, Busy = 2, Done = 3 };
struct Req
{
    std::atomic<int> state{Idle};
    std::atomic<pid_t> tid{0};
    quint8 *buf = nullptr;
    size_t cap = 0;
    quint64 stackLo = 0, stackHi = 0;
    quint64 regs[17] = {};   // armv7: r0…r15, cpsr; elsewhere [0] = pc
    quint64 sp = 0;
    size_t len = 0;
    qint64 handlerUs = 0;
};
Req g_gui, g_self, g_render;   // the GUI thread, a thread logging about itself, Qt Quick's render thread
int g_sig = -1;
std::atomic<qint64> g_beatMs{0};
std::atomic<bool> g_active{true};
std::atomic<int> g_stallSeq{0};
std::atomic<qint64> g_stallMs{0};
int g_after = 250, g_every = 100;
quint8 *g_buf = nullptr, *g_renderBuf = nullptr;
QString g_appModule;   // "libumediaplus_client_<abi>.so": the frames that count as "ours"

struct Jni
{
    jclass thread = nullptr;
    jobject guiThread = nullptr;
    jmethodID currentThread = nullptr, getStackTrace = nullptr, className = nullptr, methodName = nullptr,
              lineNumber = nullptr, isNative = nullptr;
} g_jni;

// It does no unwinding at all, on any ABI: libunwind from a signal frame takes the linker's lock and
// dereferences whatever the interrupted frames say — on the emulator it faulted unwinding the render
// thread out of the vendor GL library (03.11.2026, the app died). The watcher unwinds the copy instead.
void onSignal(int, siginfo_t *, void *ucv)
{
    const int savedErrno = errno;
    const pid_t me = gettid();
    Req *r = g_self.tid.load(std::memory_order_relaxed) == me ? &g_self
           : g_gui.tid.load(std::memory_order_relaxed) == me ? &g_gui
           : g_render.tid.load(std::memory_order_relaxed) == me ? &g_render : nullptr;
    int expected = Requested;
    if (r && r->state.compare_exchange_strong(expected, Busy, std::memory_order_acq_rel)) {
        const qint64 t0 = monoUs();
        const auto *uc = static_cast<const ucontext_t *>(ucv);
#if defined(__arm__)
        const unsigned long *g = &uc->uc_mcontext.arm_r0;   // arm_r0 … arm_r10, fp, ip, sp, lr, pc, cpsr
        for (int i = 0; i < 17; ++i)
            r->regs[i] = g[i];
        r->sp = uc->uc_mcontext.arm_sp;
#elif defined(__aarch64__)
        r->regs[0] = uc->uc_mcontext.pc;
        r->sp = uc->uc_mcontext.sp;
#elif defined(__x86_64__)
        r->regs[0] = quint64(uc->uc_mcontext.gregs[REG_RIP]);
        r->sp = quint64(uc->uc_mcontext.gregs[REG_RSP]);
#elif defined(__i386__)
        r->regs[0] = quint64(quint32(uc->uc_mcontext.gregs[REG_EIP]));
        r->sp = quint64(quint32(uc->uc_mcontext.gregs[REG_ESP]));
#endif
        r->len = 0;
        if (r->buf && r->sp >= r->stackLo && r->sp < r->stackHi) {
            r->len = size_t(qMin<quint64>(r->stackHi - r->sp, r->cap));
            memcpy(r->buf, reinterpret_cast<const void *>(uintptr_t(r->sp)), r->len);
        }
        r->handlerUs = monoUs() - t0;
        r->state.store(Done, std::memory_order_release);
    }
    errno = savedErrno;
}

// Interrupts `tid` and waits (≤ ~100 ms) for its handler. False when the signal was not taken —
// e.g. a thread in an uninterruptible kernel sleep only runs the handler once it is back.
bool capture(Req &r, pid_t tid)
{
    r.state.store(Requested, std::memory_order_release);
    if (syscall(SYS_tgkill, getpid(), tid, g_sig) != 0) {
        int e = Requested;
        r.state.compare_exchange_strong(e, Idle);
        return false;
    }
    for (int i = 0; i < 200; ++i) {
        if (r.state.load(std::memory_order_acquire) == Done) {
            r.state.store(Idle, std::memory_order_relaxed);
            return true;
        }
        sleepUs(500);
    }
    int e = Requested;
    if (r.state.compare_exchange_strong(e, Idle))
        return false;   // never ran: a late handler sees Idle and does nothing
    while (r.state.load(std::memory_order_acquire) != Done)
        sleepUs(100);   // it is mid-copy right now: microseconds
    r.state.store(Idle, std::memory_order_relaxed);
    return true;
}

// ---- safe reads -------------------------------------------------------------------------------------
// Every byte the watcher reads outside the signal-copied stack goes through here (03.11.2026). The first
// version read the ELF headers of /proc/self/maps entries straight from memory, and on the emulator one
// of them was gone by the time it looked: SIGSEGV in the watcher, the app dead (integration run, APK 91
// candidate). write()-ing the address into a pipe makes the KERNEL do the read: an unmapped, unreadable
// or truncated page comes back as EFAULT, never as a fault in this thread. write() is allowed by every
// seccomp policy (process_vm_readv is not guaranteed to be, and a blocked syscall there is a SIGSYS).
// Whole 4 KB pages, cached for one stall: the EHABI binary search reads the same pages over and over.
class SafePages
{
public:
    static constexpr quint64 kPage = 4096;   // a read granule; any page size is a multiple of it
    SafePages()
    {
        if (pipe2(m_fd, O_CLOEXEC | O_NONBLOCK) != 0)
            m_fd[0] = m_fd[1] = -1;
    }
    ~SafePages()
    {
        if (m_fd[0] >= 0)
            ::close(m_fd[0]);
        if (m_fd[1] >= 0)
            ::close(m_fd[1]);
    }
    SafePages(const SafePages &) = delete;
    SafePages &operator=(const SafePages &) = delete;

    bool read(quint64 addr, void *out, size_t n)
    {
        auto *o = static_cast<quint8 *>(out);
        while (n) {
            const quint64 p = addr & ~(kPage - 1);
            const size_t off = size_t(addr - p), take = qMin<size_t>(n, size_t(kPage) - off);
            const QByteArray *pg = page(p);   // copied out before the next page() may rehash the cache
            if (!pg)
                return false;
            memcpy(o, pg->constData() + off, take);
            addr += take;
            o += take;
            n -= take;
        }
        return true;
    }
    bool read32(quint64 a, quint32 *out) { return read(a, out, 4); }
    // A NUL-terminated string (a symbol or file name the loader handed us), at most `max` bytes.
    QByteArray cstring(const void *p, int max = 512)
    {
        QByteArray s;
        quint64 a = quint64(uintptr_t(p));
        char c = 0;
        while (p && s.size() < max && read(a++, &c, 1) && c)
            s.append(c);
        return s;
    }
    void clear() { m_pages.clear(); }
    int faults() const { return m_faults; }
    int pagesRead() const { return m_reads; }

private:
    const QByteArray *page(quint64 p)
    {
        auto it = m_pages.constFind(p);
        if (it != m_pages.constEnd())
            return it->isEmpty() ? nullptr : &*it;
        if (m_pages.size() > 2048)   // 8 MB at most
            m_pages.clear();
        QByteArray buf;
        if (m_fd[1] >= 0) {
            ++m_reads;
            const ssize_t w = ::write(m_fd[1], reinterpret_cast<const void *>(uintptr_t(p)), size_t(kPage));
            if (w == ssize_t(kPage)) {
                buf.resize(int(kPage));
                if (::read(m_fd[0], buf.data(), size_t(kPage)) != ssize_t(kPage))
                    buf.clear();
            } else {
                ++m_faults;
                char sink[512];
                for (ssize_t left = w; left > 0;) {   // a partial write (never for one page): drain it
                    const ssize_t r = ::read(m_fd[0], sink, size_t(qMin<ssize_t>(left, ssize_t(sizeof sink))));
                    if (r <= 0)
                        break;
                    left -= r;
                }
            }
        }
        const auto ins = m_pages.insert(p, buf);
        return ins->isEmpty() ? nullptr : &*ins;
    }
    int m_fd[2] = {-1, -1};
    int m_faults = 0, m_reads = 0;
    QHash<quint64, QByteArray> m_pages;   // empty = unreadable
};

// ---- loaded modules, from the loader's own list ---------------------------------------------------
// dl_iterate_phdr hands over each library's program headers under the loader's lock, so they cannot
// vanish while they are read. (It also means a GUI thread stalled inside dlopen keeps the watcher waiting
// for the module list until the dlopen ends; the first sample of that stall is already taken by then.)
struct Module
{
    quint64 lo = 0, hi = 0, bias = 0, exidx = 0;
    quint32 exidxCount = 0;
    struct Range { quint64 lo, hi; bool x; };
    QList<Range> ranges;   // readable PT_LOAD segments, whole pages
    QString name;          // the file name — for a library inside the APK the part after "!/lib/<abi>/"
};

int collectModule(dl_phdr_info *info, size_t, void *data)
{
    auto *mods = static_cast<QList<Module> *>(data);
    Module m;
    m.bias = info->dlpi_addr;
    m.lo = ~quint64(0);
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) &p = info->dlpi_phdr[i];
        if (p.p_type == PT_LOAD && (p.p_flags & PF_R)) {
            const quint64 lo = (m.bias + p.p_vaddr) & ~quint64(0xFFF);
            const quint64 hi = (m.bias + p.p_vaddr + p.p_memsz + 0xFFF) & ~quint64(0xFFF);
            m.ranges << Module::Range{lo, hi, (p.p_flags & PF_X) != 0};
            m.lo = qMin(m.lo, lo);
            m.hi = qMax(m.hi, hi);
        } else if (p.p_type == PT_ARM_EXIDX) {
            m.exidx = m.bias + p.p_vaddr;
            m.exidxCount = quint32(p.p_memsz / 8);
        }
    }
    if (m.ranges.isEmpty())
        return 0;
    const char *name = info->dlpi_name;
    if (name && *name) {
        const char *slash = strrchr(name, '/');
        m.name = QString::fromUtf8(slash ? slash + 1 : name);
    } else {
        m.name = QStringLiteral("[unnamed]");
    }
    mods->append(m);
    return 0;
}

class ModuleSet : public core::CodeMap
{
public:
    void load()
    {
        m_mods.clear();
        dl_iterate_phdr(collectModule, &m_mods);
        std::sort(m_mods.begin(), m_mods.end(), [](const Module &a, const Module &b) { return a.lo < b.lo; });
    }
    const Module *find(quint64 a) const
    {
        auto it = std::upper_bound(m_mods.cbegin(), m_mods.cend(), a,
                                   [](quint64 v, const Module &m) { return v < m.lo; });
        if (it == m_mods.cbegin())
            return nullptr;
        --it;
        return a < it->hi ? &*it : nullptr;
    }
    // Inside a library's readable segment: the only memory (besides the stack copy) the unwinder asks
    // SafePages for — no other mapping is ever read, not even through the kernel.
    bool readable(quint64 a, quint64 n) const
    {
        if (const Module *m = find(a))
            for (const Module::Range &r : m->ranges)
                if (a >= r.lo && a + n <= r.hi)
                    return true;
        return false;
    }
    bool isCode(quint64 a) const override
    {
        if (const Module *m = find(a))
            for (const Module::Range &r : m->ranges)
                if (r.x && a >= r.lo && a < r.hi)
                    return true;
        return false;
    }
    bool exidxFor(quint64 pc, quint64 *exidx, quint32 *count) const override
    {
        const Module *m = find(pc);
        if (!m || !m->exidx)
            return false;
        *exidx = m->exidx;
        *count = m->exidxCount;
        return true;
    }
    int size() const { return int(m_mods.size()); }
    const QList<Module> &modules() const { return m_mods; }

private:
    QList<Module> m_mods;
};

// Reads for the unwinder: the stack copy, else a library's bytes (code, .ARM.exidx/extab) via SafePages.
class CopyMemory : public core::Memory
{
public:
    CopyMemory(const quint8 *buf, quint64 base, size_t len, const ModuleSet &mods, SafePages &pages)
        : m_buf(buf), m_base(base), m_len(len), m_mods(mods), m_pages(pages) {}
    bool read32(quint64 a, quint32 *out) const override
    {
        if (m_buf && a >= m_base && a + 4 <= m_base + m_len) {
            memcpy(out, m_buf + (a - m_base), 4);
            return true;
        }
        return m_mods.readable(a, 4) && m_pages.read32(a, out);
    }

private:
    const quint8 *m_buf;
    quint64 m_base;
    size_t m_len;
    const ModuleSet &m_mods;
    SafePages &m_pages;
};

// A finished capture → lookup addresses, innermost first (see core::unwindArm for "lookup").
void framesOf(const Req &r, const ModuleSet &mods, SafePages &pages, QList<quint64> *frames, core::UnwindStats *st)
{
#if defined(__arm__)
    core::ArmRegs regs;
    for (int i = 0; i < 16; ++i)
        regs.r[i] = quint32(r.regs[i]);
    const CopyMemory mem(r.buf, r.sp, r.len, mods, pages);
    core::unwindArm(regs, r.regs[16] & 0x20, mods, mem, r.sp + r.len, kMaxFrames, frames, st);
#else
    // x86/x86_64 (the emulator) and arm64: no table interpreter for their DWARF CFI here, so a scan of
    // the copy for return addresses that a call instruction precedes. Noisier than the armv7 unwinder
    // (a stale return address in an uninitialised local passes too), but it reads nothing it can fault on.
    const CopyMemory mem(r.buf, r.sp, r.len, mods, pages);
#if defined(__aarch64__)
    core::scanStack(r.regs[0], r.sp, r.sp + r.len, 8, mods, mem, core::a64CallPrecedes, kMaxFrames, frames, st);
#else
    core::scanStack(r.regs[0], r.sp, r.sp + r.len, int(sizeof(void *)), mods, mem, core::x86CallPrecedes, kMaxFrames, frames, st);
#endif
#endif
}

QString demangle(const QByteArray &sym)
{
    int status = -1;
    char *d = abi::__cxa_demangle(sym.constData(), nullptr, nullptr, &status);
    const QString s = status == 0 && d ? QString::fromUtf8(d) : QString::fromUtf8(sym);
    free(d);
    return s;
}

// "module+0xoffset[ name]". dladdr only after the stall: it takes the linker's lock too. Bionic's
// dladdr returns a symbol only when the address is inside it, so a name is never a neighbour's. The
// name it points at lives in the library's string table: copied through SafePages like everything else.
QString frameText(quint64 a, const ModuleSet &mods, SafePages &pages, bool *isApp = nullptr)
{
    const Module *m = mods.find(a);
    if (isApp)
        *isApp = m && m->name == g_appModule;
    if (!m)
        return QStringLiteral("?+0x%1").arg(a, 0, 16);
    QString t = m->name + QStringLiteral("+0x") + QString::number(a - m->bias, 16);
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(uintptr_t(a)), &info) && info.dli_sname && info.dli_saddr) {
        const QByteArray sym = pages.cstring(info.dli_sname);
        if (!sym.isEmpty())
            t += QLatin1Char(' ') + core::shortName(demangle(sym)).replace(QLatin1Char('|'), QLatin1Char('/'));
    }
    return t;
}

// ---- Java -----------------------------------------------------------------------------------------
QString jstr(JNIEnv *env, jobject o)
{
    if (!o)
        return {};
    auto s = static_cast<jstring>(o);
    const jsize n = env->GetStringLength(s);
    const jchar *c = env->GetStringChars(s, nullptr);
    const QString r = c ? QString::fromUtf16(reinterpret_cast<const char16_t *>(c), n) : QString();
    if (c)
        env->ReleaseStringChars(s, c);
    env->DeleteLocalRef(o);
    return r;
}

// `thread`'s Java frames, innermost first, above Qt's own native entry into main() — empty when
// the thread is in native code. Raw JNI with IDs looked up at install(): QJniObject's method cache
// takes a lock that a GUI thread stalled inside a JNI call may be holding.
QStringList javaStack(JNIEnv *env, jobject thread, int maxFrames, bool skipSelf = false)
{
    QStringList out;
    if (!env || !thread || !g_jni.getStackTrace)
        return out;
    if (env->PushLocalFrame(64) != 0) {
        env->ExceptionClear();
        return out;
    }
    auto arr = static_cast<jobjectArray>(env->CallObjectMethod(thread, g_jni.getStackTrace));
    if (env->ExceptionCheck() || !arr) {
        env->ExceptionClear();
        env->PopLocalFrame(nullptr);
        return out;
    }
    const jsize len = env->GetArrayLength(arr);
    for (jsize i = 0; i < len && out.size() < maxFrames; ++i) {
        jobject el = env->GetObjectArrayElement(arr, i);
        const QString cls = jstr(env, env->CallObjectMethod(el, g_jni.className));
        const QString method = jstr(env, env->CallObjectMethod(el, g_jni.methodName));
        const bool native = env->CallBooleanMethod(el, g_jni.isNative);
        const int line = env->CallIntMethod(el, g_jni.lineNumber);
        env->DeleteLocalRef(el);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            break;
        }
        if (skipSelf && out.isEmpty() && (cls == QLatin1String("dalvik.system.VMStack")
                                          || (cls == QLatin1String("java.lang.Thread") && method == QLatin1String("getStackTrace"))))
            continue;
        if (native && cls.startsWith(QLatin1String("org.qtproject.qt.android.")))
            break;
        out << cls.mid(cls.lastIndexOf(QLatin1Char('.')) + 1) + QLatin1Char('.') + method
                   + (native ? QStringLiteral(" native") : line > 0 ? QLatin1Char(':') + QString::number(line) : QString());
    }
    env->PopLocalFrame(nullptr);
    return out;
}

void initJni()
{
    QJniEnvironment env;
    if (!env.isValid())
        return;
    jclass t = env->FindClass("java/lang/Thread");
    jclass e = env->FindClass("java/lang/StackTraceElement");
    if (env.checkAndClearExceptions() || !t || !e)
        return;
    g_jni.currentThread = env->GetStaticMethodID(t, "currentThread", "()Ljava/lang/Thread;");
    g_jni.getStackTrace = env->GetMethodID(t, "getStackTrace", "()[Ljava/lang/StackTraceElement;");
    g_jni.className = env->GetMethodID(e, "getClassName", "()Ljava/lang/String;");
    g_jni.methodName = env->GetMethodID(e, "getMethodName", "()Ljava/lang/String;");
    g_jni.lineNumber = env->GetMethodID(e, "getLineNumber", "()I");
    g_jni.isNative = env->GetMethodID(e, "isNativeMethod", "()Z");
    if (env.checkAndClearExceptions() || !g_jni.currentThread || !g_jni.getStackTrace || !g_jni.className
        || !g_jni.methodName || !g_jni.lineNumber || !g_jni.isNative) {
        g_jni.getStackTrace = nullptr;
        return;
    }
    g_jni.thread = static_cast<jclass>(env->NewGlobalRef(t));
    jobject cur = env->CallStaticObjectMethod(t, g_jni.currentThread);
    if (!env.checkAndClearExceptions() && cur)
        g_jni.guiThread = env->NewGlobalRef(cur);
    env->DeleteLocalRef(cur);
    env->DeleteLocalRef(t);
    env->DeleteLocalRef(e);
}

// ---- the watcher ------------------------------------------------------------------------------
struct Stall
{
    QList<QList<quint64>> samples;
    QList<QList<quint64>> render;   // Qt Quick's render thread, sampled right after each GUI sample
    QList<QStringList> java;
    core::UnwindStats unwind;
    qint64 guiUs = 0;      // handler time on the GUI thread (what sampling cost the stalled thread)
    qint64 watcherUs = 0;  // our own work: maps, unwinding, Java stacks
    qint64 mapsUs = 0, javaUs = 0;
    int attempts = 0;
};

// What a set of samples prints: "module+0xoff name xK | … | ...+N". `waits` = the GUI thread sat in a
// QWaitCondition — in a Qt Quick app almost always the render thread's sync, which makes the render
// thread's own stack the interesting one.
QString stackText(const QList<QList<quint64>> &samples, const ModuleSet &mods, SafePages &pages, bool *waits = nullptr)
{
    QList<int> counts;
    const QList<quint64> &frames = samples[core::representative(samples, &counts)];
    QStringList text;
    QList<bool> isApp;
    bool waiting = false;
    for (quint64 a : frames) {
        bool app = false;
        const QString t = frameText(a, mods, pages, &app);
        // main() is ours, but only as the place the event loop runs in — never the culprit.
        isApp << (app && !t.endsWith(QLatin1String(" main")));
        waiting = waiting || t.contains(QLatin1String("QWaitCondition::wait"));
        text << t;
    }
    if (waits)
        *waits = waiting;
    QStringList parts;
    for (int i : core::chooseFrames(isApp, counts, int(samples.size())))
        parts << (i < 0 ? QStringLiteral("...+%1").arg(-i) : text[i] + QStringLiteral(" x") + QString::number(counts[i]));
    return parts.join(QStringLiteral(" | "));
}

void report(qint64 stallMs, const Stall &s, const ModuleSet &mods, SafePages &pages)
{
    const qint64 t0 = monoUs();
    if (s.samples.isEmpty()) {
        UmpDebug::note(QStringLiteral("STALL STACK %1 ms (n=0; %2 tried): no sample").arg(stallMs).arg(s.attempts));
        return;
    }
    bool waits = false;
    const QString frames = stackText(s.samples, mods, pages, &waits);
    const qint64 ownUs = s.watcherUs + (monoUs() - t0);
    // The frames are appended, not .arg()ed: a %N inside a symbol would be substituted otherwise.
    UmpDebug::note(QStringLiteral("STALL STACK %1 ms (n=%2; gui %3 ms; watcher %4 ms, maps %5, java %6; unwind e%7 f%8 s%9): ")
                       .arg(stallMs).arg(s.samples.size())
                       .arg(double(s.guiUs) / 1000.0, 0, 'f', 2).arg(double(ownUs) / 1000.0, 0, 'f', 1)
                       .arg(double(s.mapsUs) / 1000.0, 0, 'f', 1).arg(double(s.javaUs) / 1000.0, 0, 'f', 1)
                       .arg(s.unwind.ehabi).arg(s.unwind.fp).arg(s.unwind.scan)
                   + frames);
    if (waits && !s.render.isEmpty())
        UmpDebug::note(QStringLiteral("STALL RENDER %1 ms (n=%2): ").arg(stallMs).arg(s.render.size())
                       + stackText(s.render, mods, pages));
    QHash<QString, int> javaCount;
    QString bestJava;
    for (const QStringList &j : s.java) {
        if (j.isEmpty())
            continue;
        const QString k = j.join(QStringLiteral(" | "));
        if (++javaCount[k] > javaCount.value(bestJava))
            bestJava = k;
    }
    if (!bestJava.isEmpty())
        UmpDebug::note(QStringLiteral("STALL JAVA %1 ms (%2/%3): ")
                           .arg(stallMs).arg(javaCount.value(bestJava)).arg(s.java.size()) + bestJava);
}

void watcherMain()
{
    prctl(PR_SET_NAME, "UmpStallWatch");
    setpriority(PRIO_PROCESS, 0, 10);   // this thread only: it must never compete with what it watches
    const int tick = qBound(10, g_every / 2, 50);
    Stall stall;
    ModuleSet mods;
    SafePages pages;
    int seqAtStart = g_stallSeq.load();
    int seqSeen = seqAtStart;
    qint64 stallBeat = 0, lastSample = 0;
    bool ready = false, modsLoaded = false;
    QJniEnvironment *jenv = nullptr;
    // How long to sleep: `tick` while a stall is being sampled; otherwise until the GUI thread would be
    // `g_after` late if no beat came meanwhile — ~5 wake-ups a second while all is well, not 20 (each
    // wake-up of a sleeping thread costs; measured 03.11.2026 on the emulator: 0.3 % of a core at 20/s).
    qint64 sleepMs = 200;
    for (;;) {
        sleepUs(long(sleepMs) * 1000L);
        sleepMs = tick;
        const qint64 beat = g_beatMs.load(std::memory_order_acquire);
        if (!beat) {
            sleepMs = 500;
            continue;   // DebugRelay's beat has not started yet
        }
        if (!ready) {
            // Once, outside any stall: attach this thread to the VM and reserve the stack-copy buffer
            // (address space only — its pages appear when a sample writes them).
            ready = true;
            if (g_jni.guiThread) {
                jenv = new QJniEnvironment;
                prctl(PR_SET_NAME, "UmpStallWatch");   // attaching renamed the thread "QtThread"
            }
            {
                void *p = mmap(nullptr, 2 * kStackCopy, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                g_buf = p == MAP_FAILED ? nullptr : static_cast<quint8 *>(p);
                g_renderBuf = g_buf ? g_buf + kStackCopy : nullptr;
            }
        }
        if (stall.attempts > 0 && beat != stallBeat) {   // the GUI thread beats again: it is over
            const int seq = g_stallSeq.load(std::memory_order_acquire);
            if (seq != seqAtStart)   // …and DebugRelay counted it as a UI STALL
                report(g_stallMs.load(std::memory_order_relaxed), stall, mods, pages);
            seqSeen = seq;
            stall = Stall();
            pages.clear();   // the libraries may change before the next stall
            modsLoaded = false;
            if (g_buf)
                madvise(g_buf, 2 * kStackCopy, MADV_DONTNEED);   // give the copied pages back
            continue;
        }
        if (stall.attempts == 0) {
            const int seq = g_stallSeq.load(std::memory_order_acquire);
            if (seq != seqSeen) {   // a UI STALL went by without one sample (we were not scheduled)
                seqSeen = seq;
                UmpDebug::note(QStringLiteral("STALL STACK %1 ms (n=0): no sample")
                                   .arg(g_stallMs.load(std::memory_order_relaxed)));
            }
        }
        if (!g_active.load(std::memory_order_relaxed)) {
            sleepMs = 500;   // in the background the beat stops on purpose
            continue;
        }
        if (stall.attempts >= kMaxSamples)
            continue;
        const qint64 now = monoMs();
        if (now - beat < g_after) {
            if (stall.attempts == 0)
                sleepMs = qMax<qint64>(tick, g_after - (now - beat));
            continue;
        }
        if (now - lastSample < g_every)
            continue;
        const qint64 t0 = monoUs();
        if (stall.attempts == 0) {
            stallBeat = beat;
            seqAtStart = g_stallSeq.load(std::memory_order_acquire);
        }
        ++stall.attempts;
        lastSample = now;
        g_gui.buf = g_buf;
        g_gui.cap = kStackCopy;
        if (capture(g_gui, g_gui.tid.load())) {
            // The module list only after the first copy is in hand: dl_iterate_phdr waits for the
            // loader's lock, and a GUI thread stalled inside dlopen holds it — this copy is that stall.
            if (!modsLoaded) {
                const qint64 tm = monoUs();
                mods.load();
                stall.mapsUs = monoUs() - tm;
                modsLoaded = true;
            }
            QList<quint64> frames;
            framesOf(g_gui, mods, pages, &frames, &stall.unwind);
            stall.guiUs += g_gui.handlerUs;
            if (!frames.isEmpty())
                stall.samples << frames;
            // The render thread right after: when the GUI thread waits in a sync, its stack says why.
            const pid_t rtid = g_render.tid.load(std::memory_order_acquire);
            if (rtid && rtid != g_gui.tid.load()) {
                g_render.buf = g_renderBuf;
                g_render.cap = kStackCopy;
                if (capture(g_render, rtid)) {
                    QList<quint64> rframes;
                    framesOf(g_render, mods, pages, &rframes, nullptr);
                    if (!rframes.isEmpty())
                        stall.render << rframes;
                }
            }
            if (jenv && stall.java.size() < 8) {
                const qint64 tj = monoUs();
                stall.java << javaStack(jenv->jniEnv(), g_jni.guiThread, 12);
                stall.javaUs += monoUs() - tj;
            }
        }
        stall.watcherUs += monoUs() - t0;
    }
}

int envInt(const char *name, int dflt, int lo, int hi)
{
    bool ok = false;
    const int v = qEnvironmentVariableIntValue(name, &ok);
    return ok ? qBound(lo, v, hi) : dflt;
}

// The name and build-id of the library holding `addr` (ours), read in dl_iterate_phdr's callback: under
// the loader's lock the library and its PT_NOTE segment are mapped for certain.
struct SelfInfo { quint64 addr = 0; QString name, buildId; };
int findSelf(dl_phdr_info *info, size_t, void *data)
{
    auto *self = static_cast<SelfInfo *>(data);
    bool inside = false;
    for (int i = 0; i < info->dlpi_phnum && !inside; ++i) {
        const ElfW(Phdr) &p = info->dlpi_phdr[i];
        inside = p.p_type == PT_LOAD && self->addr >= info->dlpi_addr + p.p_vaddr
                 && self->addr < info->dlpi_addr + p.p_vaddr + p.p_memsz;
    }
    if (!inside)
        return 0;
    if (const char *n = info->dlpi_name) {
        const char *slash = strrchr(n, '/');
        self->name = QString::fromUtf8(slash ? slash + 1 : n);
    }
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) &ph = info->dlpi_phdr[i];
        if (ph.p_type != PT_NOTE)
            continue;
        const char *p = reinterpret_cast<const char *>(uintptr_t(info->dlpi_addr + ph.p_vaddr));
        const char *end = p + ph.p_memsz;
        while (p + 12 <= end) {
            quint32 namesz, descsz, type;
            memcpy(&namesz, p, 4);
            memcpy(&descsz, p + 4, 4);
            memcpy(&type, p + 8, 4);
            const char *name = p + 12;
            const char *desc = name + ((namesz + 3) & ~3u);
            if (desc + descsz > end)
                break;
            if (type == 3 /* NT_GNU_BUILD_ID */ && namesz == 4 && memcmp(name, "GNU", 4) == 0)
                self->buildId = QString::fromLatin1(QByteArray(desc, int(descsz)).toHex());
            p = desc + ((descsz + 3) & ~3u);
        }
    }
    return 1;   // found: stop
}

bool threadStack(quint64 *lo, quint64 *hi)
{
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) != 0)
        return false;
    void *addr = nullptr;
    size_t size = 0;
    const bool ok = pthread_attr_getstack(&attr, &addr, &size) == 0;
    pthread_attr_destroy(&attr);
    if (!ok)
        return false;
    *lo = quint64(uintptr_t(addr));
    *hi = *lo + size;
    return true;
}

// UMP_STALL_SELFTEST=1 (verification hook, 03.11.2026): the module list and every read the watcher makes
// must survive memory that disappears under them. (1) A library file is mapped, seen in /proc/self/maps,
// unmapped — then read and "unwound" as if it were still a module. (2) 10 000 module-list loads, each
// followed by reads of module pages and of a mapping another thread keeps mapping and unmapping, while a
// third thread dlopen()s and dlclose()s a library. A fault anywhere here kills the app: surviving it,
// and the log line at the end, is the test.
void selfTest()
{
    const qint64 t0 = monoUs();
    SafePages pages;
    Dl_info di{};
    QByteArray path;
    if (dladdr(reinterpret_cast<void *>(static_cast<int (*)(const char *, const char *)>(&strcmp)), &di) && di.dli_fname)
        path = pages.cstring(di.dli_fname);   // libc.so: a library file every process can read
    const int fd = path.isEmpty() ? -1 : ::open(path.constData(), O_RDONLY | O_CLOEXEC);
    struct stat sb{};
    if (fd < 0 || fstat(fd, &sb) != 0 || sb.st_size < 65536) {
        UmpDebug::note(QStringLiteral("STALL SELFTEST: no library file to map (%1)").arg(QString::fromUtf8(path)));
        return;
    }
    const size_t len = size_t(sb.st_size) & ~size_t(0xFFF);

    // (1) listed, unmapped, then read.
    void *p = mmap(nullptr, len, PROT_READ, MAP_PRIVATE, fd, 0);
    const quint64 dead = quint64(uintptr_t(p));
    const QByteArray maps = [] {
        QByteArray out;
        const int m = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
        char buf[16384];
        for (ssize_t n; m >= 0 && (n = ::read(m, buf, sizeof buf)) > 0;)
            out.append(buf, int(n));
        if (m >= 0)
            ::close(m);
        return out;
    }();
    const bool listed = maps.contains(QByteArray::number(dead, 16) + '-');
    munmap(p, len);
    quint32 w = 0;
    const bool deadRead = pages.read32(dead + 0x40, &w);
    // A "module" over the dead range, with its "unwind table" in it: the unwinder must just give up.
    class DeadCode : public core::CodeMap
    {
    public:
        quint64 lo = 0, hi = 0;
        bool isCode(quint64 a) const override { return a >= lo && a < hi; }
        bool exidxFor(quint64 pc, quint64 *e, quint32 *c) const override
        {
            if (!isCode(pc))
                return false;
            *e = lo + 0x100;
            *c = 1000;
            return true;
        }
    } deadCode;
    deadCode.lo = dead;
    deadCode.hi = dead + len;
    class DeadMemory : public core::Memory   // the dead range only, and only through SafePages
    {
    public:
        SafePages *pages = nullptr;
        quint64 lo = 0, hi = 0;
        bool read32(quint64 a, quint32 *out) const override { return a >= lo && a + 4 <= hi && pages->read32(a, out); }
    } deadMem;
    deadMem.pages = &pages;
    deadMem.lo = dead;
    deadMem.hi = dead + len;
    core::ArmRegs regs;
    regs.r[15] = quint32(dead + 0x2001);
    regs.r[13] = quint32(dead + 0x1000);
    regs.r[7] = quint32(dead + 0x1010);
    QList<quint64> deadFrames;
    core::unwindArm(regs, true, deadCode, deadMem, dead + len, 64, &deadFrames);

    // (2) the race, 10 000 rounds.
    std::atomic<bool> stop{false};
    std::atomic<quint64> live{0};
    std::atomic<int> mapped{0}, opened{0};
    std::thread mapper([&] {
        while (!stop.load()) {
            void *q = mmap(nullptr, len, PROT_READ, MAP_PRIVATE, fd, 0);
            if (q == MAP_FAILED)
                continue;
            live.store(quint64(uintptr_t(q)));
            for (volatile int i = 0; i < 200; ++i) {}
            munmap(q, len);   // `live` still names it: the reader races this
            ++mapped;
        }
    });
    std::thread loader([&] {
        while (!stop.load()) {
            if (void *h = dlopen("libjnigraphics.so", RTLD_NOW | RTLD_LOCAL)) {
                dlclose(h);
                ++opened;
            }
        }
    });
    ModuleSet mods;
    int reads = 0, faults = 0, unwound = 0;
    for (int round = 0; round < 10000; ++round) {
        mods.load();
        pages.clear();   // really read again every round
        const QList<Module> &ms = mods.modules();
        if (ms.isEmpty())
            continue;
        const Module &m = ms[round % ms.size()];
        const CopyMemory mem(nullptr, 0, 0, mods, pages);
        quint32 v = 0;
        reads += 2;
        faults += !mem.read32(m.lo, &v);
        faults += !pages.read32(live.load() + quint64(round % 64) * 4096, &v);
        if (m.exidx) {   // armv7: one EHABI step from the middle of the module's code, through its table
            QByteArray ops;
            quint32 start = 0;
            if (core::ehabiOpcodes(mem, m.exidx, m.exidxCount, quint32(m.lo + (m.hi - m.lo) / 2), &ops, &start))
                ++unwound;
        }
    }
    stop.store(true);
    mapper.join();
    loader.join();
    ::close(fd);
    UmpDebug::note(QStringLiteral("STALL SELFTEST: listed %1, unmapped read %2, dead-module unwind %3 frame(s); "
                                  "10000 loads with %4 reads (%5 EFAULT), %6 EHABI lookups, racing %7 map/unmap "
                                  "and %8 dlopen/dlclose; %9 ms — passed (no fault)")
                       .arg(listed ? QStringLiteral("yes") : QStringLiteral("NO"))
                       .arg(deadRead ? QStringLiteral("SUCCEEDED?!") : QStringLiteral("EFAULT"))
                       .arg(deadFrames.size()).arg(reads).arg(faults + pages.faults()).arg(unwound)
                       .arg(mapped.load()).arg(opened.load()).arg((monoUs() - t0) / 1000));
}

} // namespace

void install()
{
    if (qgetenv("UMP_STALL_SAMPLER") == "0" || g_sig >= 0)
        return;
#if defined(__aarch64__)
    // arm64 has no copy-based unwinder yet (and no device to prove one on): off unless asked for.
    if (qgetenv("UMP_STALL_SAMPLER") != "1")
        return;
#endif
    // A real-time signal nobody has claimed. Bionic and ART reserve the first few above __SIGRTMIN
    // (backtraces, debuggerd, heapprofd, fdtrack…), and SIGRTMIN as an app sees it already skips them.
    for (int s = SIGRTMIN + 4; s <= SIGRTMAX - 2 && g_sig < 0; ++s) {
        struct sigaction old{};
        if (sigaction(s, nullptr, &old) == 0 && old.sa_handler == SIG_DFL && !(old.sa_flags & SA_SIGINFO))
            g_sig = s;
    }
    if (g_sig < 0)
        return;
    struct sigaction sa{};
    sa.sa_sigaction = onSignal;
    // SA_RESTART: a blocking call the sample lands in carries on instead of failing with EINTR.
    // SA_ONSTACK: run on ART's per-thread alternate stack when there is one, not below the stalled code.
    sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    if (sigaction(g_sig, &sa, nullptr) != 0) {
        g_sig = -1;
        return;
    }
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, g_sig);
    pthread_sigmask(SIG_UNBLOCK, &unblock, nullptr);
    g_gui.tid.store(gettid());
    threadStack(&g_gui.stackLo, &g_gui.stackHi);

    const int threshold = stallThresholdMs();
    g_after = envInt("UMP_STALL_SAMPLE_AFTER_MS", qMin(250, threshold * 6 / 10), 30, 5000);
    g_every = envInt("UMP_STALL_SAMPLE_EVERY_MS", 100, 10, 2000);
    SelfInfo self;
    self.addr = quint64(uintptr_t(reinterpret_cast<void *>(&install)));
    dl_iterate_phdr(findSelf, &self);
    g_appModule = self.name;
    const QString buildId = self.buildId;
    initJni();
    std::thread(watcherMain).detach();
    UmpDebug::note(QStringLiteral("STALL SAMPLER on: sig %1, sample after %2 ms every %3 ms (max %4), unwind %5, "
                                  "java %6, app %7 build-id %8 vc %9")
                       .arg(g_sig).arg(g_after).arg(g_every).arg(kMaxSamples)
#if defined(__arm__)
                       .arg(QStringLiteral("ehabi+fp"))
#else
                       .arg(QStringLiteral("scan"))
#endif
                       .arg(g_jni.guiThread ? QStringLiteral("on") : QStringLiteral("off"))
                       .arg(g_appModule, buildId.isEmpty() ? QStringLiteral("?") : buildId)
                       .arg(UMP_VERSION_CODE));

    // Verification hook: UMP_TEST_STALL_MS=700 blocks the GUI thread that long inside
    // ump_test_stall_outer → ump_test_stall_spin / _sleep, UMP_TEST_STALL_REPEAT times (3) every 6 s
    // from UMP_TEST_STALL_AT_S (20) on; UMP_TEST_STALL_KIND = spin | sleep | both (alternating).
    // Unset — every real install — it does nothing.
    const int testMs = envInt("UMP_TEST_STALL_MS", 0, 0, 20000);
    if (testMs > 0 && qApp) {
        const QByteArray kind = qgetenv("UMP_TEST_STALL_KIND");
        const int at = envInt("UMP_TEST_STALL_AT_S", 20, 1, 3600);
        const int repeat = envInt("UMP_TEST_STALL_REPEAT", 3, 1, 100);
        for (int i = 0; i < repeat; ++i)
            QTimer::singleShot((at + 6 * i) * 1000, qApp, [testMs, i, kind] {
                const bool sleep = kind == "sleep" || (kind != "spin" && (i % 2));
                UmpDebug::mark(QStringLiteral("test-stall %1 ms %2").arg(testMs).arg(sleep ? "sleep" : "spin"));
                ump_test_stall_outer(testMs, sleep ? 1 : 0);
            });
    }
    if (qgetenv("UMP_STALL_SELFTEST") == "1")
        std::thread(selfTest).detach();
    if (qgetenv("UMP_TEST_THREAD_WARNING") == "1" && qApp)
        QTimer::singleShot(envInt("UMP_TEST_STALL_AT_S", 20, 1, 3600) * 1000 - 3000, qApp, [] {
            QThreadPool::globalInstance()->start([] { ump_test_thread_warning(); });
        });
}

void setRenderThread()
{
    if (g_sig < 0 || gettid() == g_gui.tid.load())
        return;   // the basic render loop draws on the GUI thread itself: nothing else to sample
    threadStack(&g_render.stackLo, &g_render.stackHi);
    g_render.tid.store(gettid(), std::memory_order_release);
}

void beat(qint64 stallMs, bool active)
{
    if (g_sig < 0)
        return;
    g_active.store(active, std::memory_order_relaxed);
    if (stallMs > 0) {
        g_stallMs.store(stallMs, std::memory_order_relaxed);
        g_stallSeq.fetch_add(1, std::memory_order_release);
    }
    g_beatMs.store(monoMs(), std::memory_order_release);
}

void captureCurrentThread(const QString &why)
{
    // At most three per process: the warnings this is for repeat, their stacks would not.
    static std::atomic<int> budget{3};
    static std::atomic<bool> busy{false};
    thread_local bool inside = false;   // a warning from in here must not recurse
    if (g_sig < 0 || inside || budget.load() <= 0 || busy.exchange(true))
        return;
    inside = true;
    budget.fetch_sub(1);
    const qint64 t0 = monoUs();
    constexpr size_t kCopy = 128 * 1024;
    std::unique_ptr<quint8[]> buf(new quint8[kCopy]);
    g_self.buf = buf.get();
    g_self.cap = kCopy;
    g_self.stackLo = g_self.stackHi = 0;
    threadStack(&g_self.stackLo, &g_self.stackHi);
    const pid_t me = gettid();
    g_self.tid.store(me);
    const bool ok = capture(g_self, me);   // a signal to ourselves runs before tgkill returns
    g_self.tid.store(0);
    QList<quint64> frames;
    ModuleSet mods;
    SafePages pages;
    if (ok) {
        mods.load();
        framesOf(g_self, mods, pages, &frames, nullptr);
    }
    QStringList parts;
    for (quint64 a : std::as_const(frames).mid(0, 28))
        parts << frameText(a, mods, pages);
    if (frames.size() > 28)
        parts << QStringLiteral("...+%1").arg(frames.size() - 28);
    char tname[32] = {};
    prctl(PR_GET_NAME, tname);
    QStringList java;
    if (g_jni.thread) {
        QJniEnvironment env;   // attaches a native thread for this one call; Qt detaches it at exit
        if (env.isValid()) {
            jobject cur = env->CallStaticObjectMethod(g_jni.thread, g_jni.currentThread);
            env.checkAndClearExceptions();
            java = javaStack(env.jniEnv(), cur, 10, true);
            env->DeleteLocalRef(cur);
        }
    }
    UmpDebug::note(QStringLiteral("THREAD STACK (%1) tid %2 \"%3\" (%4 ms): ")
                       .arg(why).arg(me).arg(QString::fromUtf8(tname)).arg(double(monoUs() - t0) / 1000.0, 0, 'f', 1)
                   + (parts.isEmpty() ? QStringLiteral("no stack") : parts.join(QStringLiteral(" | ")))
                   + (java.isEmpty() ? QString() : QStringLiteral(" || java: ") + java.join(QStringLiteral(" | "))));
    busy.store(false);
    inside = false;
}

} // namespace StallSampler

#endif
