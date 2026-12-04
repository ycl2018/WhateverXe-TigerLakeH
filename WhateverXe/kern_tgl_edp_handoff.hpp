// Initial Tiger Lake RGB eDP handoff. Read only the active pipe and Combo DDI.
#ifndef KERN_TGL_EDP_HANDOFF_HPP
#define KERN_TGL_EDP_HANDOFF_HPP
#include "kern_display13_handoff.hpp"

namespace TGLEDPHandoff {
using Display13Handoff::Stream;
using Display13Handoff::Receiver;
using Display13FBMemory::field;

// Diagnostic only: the rejection point inside capture(), 0 when accepted. The
// caller mirrors this into TGLBootDepthCapture so one boot tells us which
// precondition this machine fails instead of a single opaque reason code.
inline unsigned &captureFail() { static unsigned value {}; return value; }

template<class Read> bool capture(Read read, unsigned pipe, Stream &s) {
    const auto fail = [](unsigned code) { captureFail() = code; return false; };
    if (pipe >= 4) return fail(1);
    const auto power = read(0x45404);
    // Tiger Lake pipe A belongs to PW1, pipes B/C/D to PW3/4/5.
    const unsigned well[] = {0, 2, 3, 4};
    if (power == UINT32_MAX || !(power & (1U << (2 * well[pipe])))) return fail(2);
    const unsigned bank = pipe * 0x1000;
    const auto conf = read(0x70008 + bank);
    if (conf == UINT32_MAX || (conf & 0xc0000000) != 0xc0000000) return fail(3);
    s.func = read(0x60400 + bank);
    const auto port = (s.func >> 27) & 15;
    if (port != 1 && port != 2) return fail(4);
    if ((s.func & 0x87008200) != 0x82000000) return fail(5);
    if (((s.func >> 20) & 7) > 2) return fail(6);
    if (read(0x60404 + bank) != 0) return fail(7);
    if (s.lanes() != 1 && s.lanes() != 2 && s.lanes() != 4) return fail(8);
    const unsigned ddi = port - 1;
    const auto buffer = read(0x64000 + ddi * 0x100);
    const auto clock = read(0x46140 + 4 * pipe);
    s.transport = read(0x60540 + bank);
    if ((buffer & 0x800000c0) != 0x80000000) return fail(9);
    if (((buffer >> 1) & 7) + 1 != s.lanes()) return fail(10);
    if ((clock >> 28) != port) return fail(11);
    if ((s.transport & ~0x40040U) != 0x80000300U) return fail(12);
    // A powered-down DSC domain cannot own a running compressor.
    if ((pipe || (power & 4)) && ((read(0x78000 + pipe * 0x200) & 0xf0300000) ||
                                  (read(0x78004 + pipe * 0x200) & 0x80008000))) return fail(13);
    const auto mux = read(0x164280);
    s.mux = (mux >> (2 * ddi)) & 3;
    if (mux & (1U << (10 + ddi))) return fail(14);
    if (s.mux > 1) return fail(15);
    s.pll = read(0x46010 + 4 * s.mux);
    const unsigned refs[] = {24000,19200,38400};
    const unsigned ref = read(0x51004) >> 29;
    if (ref >= 3) return fail(16);
    if (s.pll == UINT32_MAX || (s.pll & 0xcc000000) != 0xcc000000) return fail(17);
    s.symbolKHz = Display13Handoff::comboRate(refs[ref], read(0x164284 + 8 * s.mux), read(0x164288 + 8 * s.mux));
    for (unsigned i = 0; i < 6; ++i) {
        s.timings[i] = read(0x60000 + bank + 4 * i);
        if (s.timings[i] == UINT32_MAX) return fail(18);
    }
    s.source = read(0x6001c + bank);
    s.dataM = read(0x60030 + bank); s.dataN = read(0x60034 + bank);
    s.linkM = read(0x60040 + bank); s.linkN = read(0x60044 + bank);
    s.pipeMisc = read(0x70030 + bank) & 0x080008fc;
    if (!s.symbolKHz) return fail(19);
    if (s.pipeMisc & 0x08000800) return fail(20);
    if (s.source == UINT32_MAX) return fail(21);
    if (!s.dataM || (s.dataM & 0x81000000) || !(s.dataM & 0xffffff) || (s.dataM & 0xffffff) > s.dataN) return fail(22);
    if (!s.dataN || (s.dataN & 0xff000000)) return fail(23);
    if (!s.linkM || (s.linkM & 0xff000000)) return fail(24);
    if (!s.linkN || (s.linkN & 0xff000000)) return fail(25);
    return true;
}

// Restrict the alternative to the same SDR mode, same lane count and port,
// and a depth promotion. The original timing and the full-mode plan remain
// owned by the donor. It gets the last word on the normalized partial plan.
inline bool propose(const Stream &stream, const Receiver &sink, const void *timing, uint32_t *plan) {
    const unsigned depth = (stream.func >> 20) & 7, desired = (plan[1] >> 20) & 7;
    const unsigned bpc[] = {8,10,6}, enc[] = {2,4,1}, msa[] = {0x20,0x40,0};
    if (depth > 2 || desired > 2 || bpc[depth] >= bpc[desired] ||
        ((stream.func ^ plan[1]) & ~0x700000U) || field<uint16_t>(timing,0x88) != 1 ||
        field<uint16_t>(timing,0x8a) != enc[desired] || field<uint16_t>(timing,0x8e) > 1 ||
        field<uint32_t>(timing,0x84) || field<uint16_t>(timing,0x90) || (plan[3] & 0xc006) ||
        (plan[12] & 0x08000800)) return false;
    plan[1] = stream.func;
    plan[3] = (plan[3] & ~0xe0U) | msa[depth];
    plan[12] = (plan[12] & ~0xfcU) | (stream.pipeMisc & 0xfc);
    IODetailedTimingInformationV2 retainedTiming;
    memcpy(&retainedTiming, timing, sizeof(retainedTiming));
    retainedTiming.bitsPerColorComponent = enc[depth];
    // The same raster at a different refresh is a new mode, even when
    // the panel advertises a wider range of legal clocks.
    if ((retainedTiming.minPixelClock && retainedTiming.minPixelClock > retainedTiming.pixelClock) ||
        (retainedTiming.maxPixelClock && retainedTiming.maxPixelClock < retainedTiming.pixelClock)) return false;
    retainedTiming.minPixelClock = retainedTiming.maxPixelClock = retainedTiming.pixelClock;
    Stream measured = stream;
    // PIPE_MISC BPC is unused on TGL when dithering is off.
    if (!(measured.pipeMisc & 0x10)) measured.pipeMisc = (measured.pipeMisc & ~0xe0U) | (depth << 5);
    return Display13Handoff::normalize(measured,sink,&retainedTiming,plan);
}

// Preserve the earlier Tiger Lake Pipe A/DDI A positive contract when the
// donor asks for a full modeset although the running RGB stream already has
// the requested active size. Normalize mutable donor parameters to the live
// firmware stream before asking the donor to approve a partial mode. The caller
// separately proves that this stream still matches the boot capture; a different
// active image, physical output, HDR/DSC/VSC request or forced mode stays native.
inline bool preserveLive(const Stream &stream, const void *timing, uint32_t *plan, unsigned ddi,
                         IODetailedTimingInformationV2 &retainedTiming) {
    Display13Handoff::RGBStreamDepth requested {};
    const unsigned enc[] = {2,4,1};
    if (!timing || !plan || ddi != 0 || ((stream.func >> 27) & 15) != 1 ||
        !Display13Handoff::RGBStreamDepth::requested(plan,ddi,requested) || requested.code >= 3 ||
        (stream.timings[0] & 0x3fffU) != (plan[4] & 0x3fffU) ||
        (stream.timings[3] & 0x1fffU) != (plan[7] & 0x1fffU) ||
        field<uint16_t>(timing,0x88) != 1 || field<uint16_t>(timing,0x8a) != enc[requested.code] ||
        field<uint16_t>(timing,0x8e) > 1 ||
        field<uint32_t>(timing,0x84) || field<uint16_t>(timing,0x90) ||
        (plan[3] & 0xc006) || (plan[12] & 0x08000800)) return false;
    uint32_t retained[0xf0/4];
    memcpy(retained,plan,sizeof(retained));
    retained[1]=stream.func;
    memcpy(retained+4,stream.timings,sizeof(stream.timings));
    retained[10]=stream.source;
    retained[12]=(retained[12]&~0xfcU)|(stream.pipeMisc&0xfcU);
    Display13Handoff::RGBStreamDepth depth {};
    if (!Display13Handoff::RGBStreamDepth::requested(retained,ddi,depth) || depth.code >= 3) return false;
    retained[3]=depth.notification(retained[3]);
    memcpy(&retainedTiming,timing,sizeof(retainedTiming));
    retainedTiming.bitsPerColorComponent=enc[depth.code];
    if ((retainedTiming.minPixelClock && retainedTiming.minPixelClock > retainedTiming.pixelClock) ||
        (retainedTiming.maxPixelClock && retainedTiming.maxPixelClock < retainedTiming.pixelClock)) return false;
    retainedTiming.minPixelClock=retainedTiming.maxPixelClock=retainedTiming.pixelClock;
    const Receiver sink {stream.symbolKHz,stream.lanes(),
        bool(stream.transport&(1U<<18)),bool(stream.transport&(1U<<6))};
    Stream measured=stream;
    if (!(measured.pipeMisc&0x10))
        measured.pipeMisc=(measured.pipeMisc&~0xe0U)|(depth.code<<5);
    if (!Display13Handoff::normalize(measured,sink,&retainedTiming,retained)) return false;
    memcpy(plan,retained,sizeof(retained));
    return true;
}
}
#endif
