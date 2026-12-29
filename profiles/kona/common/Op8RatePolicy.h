/* SPDX-License-Identifier: MIT
 *  Model for the VCM-owned decoder. Rates are MHz.
 * A single session requests a downshift immediately. Rising again requires
 * sustained cool samples to avoid oscillating near the trip points.
 */
#pragma once
static inline unsigned Op8CodecTarget(unsigned width,unsigned height,unsigned cap,
                                      int heat,unsigned veto,int dark)
{
    if (!width || !height || width>4096 || height>4096 || width*height>4096u*2304u ||
        (cap!=338 && cap!=366 && cap!=444) || heat<=-300 || heat>=650 || veto || dark)
        return 240;
    unsigned n=width*height;
    unsigned desired=n>2560*1440?444:n>1920*1080?366:n>1280*720?338:240;
    /* The mobile VCM decoder can use
     * the board's selected OPP without imposing another 338 MHz cap
     * from a single 60 C sample. The TSENS veto and 65 C fallback above
     * still override every request, including an already active lease. */
    return desired<cap?desired:cap;
}
enum { Op8CodecRiseSamples = 12 };
static inline unsigned Op8CodecPlan(unsigned current,unsigned target,int heat,unsigned *cool,
                                    int running)
{
    if (!running || target<=current) { *cool=0; return target; }
    if (heat>=(current==240?620:570)) { *cool=0; return current; }
    if (++*cool<Op8CodecRiseSamples) return current;
    *cool=0;
    return target;
}
