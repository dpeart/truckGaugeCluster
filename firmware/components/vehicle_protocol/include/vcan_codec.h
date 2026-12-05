#ifndef VCAN_CODEC_H
#define VCAN_CODEC_H

// Conversions between real-unit values and vCAN message fields.
//
// This is the only place that knows each signal's resolution and offset.
// Senders encode floats in real units (°F, psi, mph, V, %); receivers decode
// back to floats. A field holding J1939 "error" or "not available" decodes to
// NAN, so a gauge can tell missing data from a real value. Encoding NAN sends
// "not available"; a value outside the type's range sends "error", because it
// almost always means a failed sensor.

#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include "vcan_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

// J1939 reserved values: everything above *_MAX is error or not available.
#define VCAN_U8_MAX   0xFAu
#define VCAN_U8_ERR   0xFEu
#define VCAN_U8_NA    0xFFu
#define VCAN_U16_MAX  0xFAFFu
#define VCAN_U16_ERR  0xFE00u
#define VCAN_U16_NA   0xFFFFu
#define VCAN_U32_MAX  0xFAFFFFFFu
#define VCAN_U32_ERR  0xFE000000u
#define VCAN_U32_NA   0xFFFFFFFFu

// ---------------------------------------------------------------------------
// Generic scaled fields (value = raw * res + offset)
// ---------------------------------------------------------------------------
static inline uint8_t vcan_enc8(float v, float res, float off)
{
    if (isnan(v)) return VCAN_U8_NA;
    float raw = (v - off) / res;
    if (raw < -0.5f || raw > VCAN_U8_MAX + 0.49f) return VCAN_U8_ERR;
    return raw < 0.0f ? 0 : (uint8_t)lrintf(raw);
}
static inline float vcan_dec8(uint8_t raw, float res, float off)
{
    return raw > VCAN_U8_MAX ? NAN : raw * res + off;
}

static inline uint16_t vcan_enc16(float v, float res, float off)
{
    if (isnan(v)) return VCAN_U16_NA;
    float raw = (v - off) / res;
    if (raw < -0.5f || raw > VCAN_U16_MAX + 0.49f) return VCAN_U16_ERR;
    return raw < 0.0f ? 0 : (uint16_t)lrintf(raw);
}
static inline float vcan_dec16(uint16_t raw, float res, float off)
{
    return raw > VCAN_U16_MAX ? NAN : raw * res + off;
}

// 32-bit fields use double: lat/lon and odometer need more than float's ~7 digits.
static inline uint32_t vcan_enc32(double v, double res, double off)
{
    if (isnan(v)) return VCAN_U32_NA;
    double raw = (v - off) / res;
    if (raw < -0.5 || raw > VCAN_U32_MAX + 0.49) return VCAN_U32_ERR;
    return raw < 0.0 ? 0 : (uint32_t)llrint(raw);
}
static inline double vcan_dec32(uint32_t raw, double res, double off)
{
    return raw > VCAN_U32_MAX ? NAN : raw * res + off;
}

// ---------------------------------------------------------------------------
// Signal types. Each name matches the "type" noted on message fields.
// ---------------------------------------------------------------------------
// temp_f: 0.1 °F, offset -40 °F (range -40 .. 6385 °F; covers EGT)
static inline uint16_t vcan_enc_temp_f(float f)     { return vcan_enc16(f, 0.1f, -40.0f); }
static inline float    vcan_dec_temp_f(uint16_t r)  { return vcan_dec16(r, 0.1f, -40.0f); }

// psi: 0.01 psi, offset -15 psi (gauge pressure; vacuum down to -15 psi)
static inline uint16_t vcan_enc_psi(float psi)      { return vcan_enc16(psi, 0.01f, -15.0f); }
static inline float    vcan_dec_psi(uint16_t r)     { return vcan_dec16(r, 0.01f, -15.0f); }

// rpm: 0.125 rpm (J1939 engine speed resolution), 0 .. 8031 rpm
static inline uint16_t vcan_enc_rpm(float rpm)      { return vcan_enc16(rpm, 0.125f, 0.0f); }
static inline float    vcan_dec_rpm(uint16_t r)     { return vcan_dec16(r, 0.125f, 0.0f); }

// speed_mph: 1/256 mph, 0 .. 250.99 mph (fine enough for smooth needles)
static inline uint16_t vcan_enc_speed_mph(float mph){ return vcan_enc16(mph, 1.0f / 256.0f, 0.0f); }
static inline float    vcan_dec_speed_mph(uint16_t r){ return vcan_dec16(r, 1.0f / 256.0f, 0.0f); }

// volt: 1 mV, 0 .. 64.25 V
static inline uint16_t vcan_enc_volt(float v)       { return vcan_enc16(v, 0.001f, 0.0f); }
static inline float    vcan_dec_volt(uint16_t r)    { return vcan_dec16(r, 0.001f, 0.0f); }

// pct: 0.4 %, 0 .. 100 % (J1939 level resolution)
static inline uint8_t  vcan_enc_pct(float pct)      { return vcan_enc8(pct, 0.4f, 0.0f); }
static inline float    vcan_dec_pct(uint8_t r)      { return vcan_dec8(r, 0.4f, 0.0f); }

// heading: 1/128 degree, 0 .. 359.99
static inline uint16_t vcan_enc_heading(float deg)  { return vcan_enc16(deg, 1.0f / 128.0f, 0.0f); }
static inline float    vcan_dec_heading(uint16_t r) { return vcan_dec16(r, 1.0f / 128.0f, 0.0f); }

// alt_m: 0.125 m, offset -2500 m
static inline uint16_t vcan_enc_alt_m(float m)      { return vcan_enc16(m, 0.125f, -2500.0f); }
static inline float    vcan_dec_alt_m(uint16_t r)   { return vcan_dec16(r, 0.125f, -2500.0f); }

// hdop: 0.1
static inline uint8_t  vcan_enc_hdop(float h)       { return vcan_enc8(h, 0.1f, 0.0f); }
static inline float    vcan_dec_hdop(uint8_t r)     { return vcan_dec8(r, 0.1f, 0.0f); }

// accel_g: 0.001 g, offset -32 g
static inline uint16_t vcan_enc_accel_g(float g)    { return vcan_enc16(g, 0.001f, -32.0f); }
static inline float    vcan_dec_accel_g(uint16_t r) { return vcan_dec16(r, 0.001f, -32.0f); }

// latlon: 1e-7 degree, offset -210 degrees (J1939 position resolution)
static inline uint32_t vcan_enc_latlon(double deg)  { return vcan_enc32(deg, 1e-7, -210.0); }
static inline double   vcan_dec_latlon(uint32_t r)  { return vcan_dec32(r, 1e-7, -210.0); }

// dist_mi: 0.1 mile
static inline uint32_t vcan_enc_dist_mi(double mi)  { return vcan_enc32(mi, 0.1, 0.0); }
static inline double   vcan_dec_dist_mi(uint32_t r) { return vcan_dec32(r, 0.1, 0.0); }

// gear: offset -125 (J1939), so -1 = reverse, 0 = neutral, 1.. = forward gears.
#define VCAN_GEAR_REVERSE (-1)
#define VCAN_GEAR_NEUTRAL 0
static inline uint8_t vcan_enc_gear(int gear)
{
    int raw = gear + 125;
    return (raw < 0 || raw > (int)VCAN_U8_MAX) ? VCAN_U8_ERR : (uint8_t)raw;
}
// Returns false when the gear is not available or in error.
static inline bool vcan_dec_gear(uint8_t raw, int *gear)
{
    if (raw > VCAN_U8_MAX) return false;
    *gear = (int)raw - 125;
    return true;
}

// year: J1939 offset 1985
static inline uint8_t vcan_enc_year(int year)
{
    return (year < 1985 || year > 1985 + (int)VCAN_U8_MAX) ? VCAN_U8_NA : (uint8_t)(year - 1985);
}
static inline int vcan_dec_year(uint8_t raw) { return raw > VCAN_U8_MAX ? 0 : 1985 + raw; }

// ---------------------------------------------------------------------------
// 2-bit states, four per byte, slot 0 in the low bits (J1939 order).
// `idx` counts across bytes: slot 5 is byte 1, bits 2-3.
// ---------------------------------------------------------------------------
static inline uint8_t vcan_state_get(const uint8_t *bytes, unsigned idx)
{
    return (uint8_t)((bytes[idx / 4] >> ((idx % 4) * 2)) & 0x3u);
}
static inline void vcan_state_set(uint8_t *bytes, unsigned idx, uint8_t state)
{
    const unsigned shift = (idx % 4) * 2;
    bytes[idx / 4] = (uint8_t)((bytes[idx / 4] & ~(0x3u << shift)) | ((state & 0x3u) << shift));
}
static inline bool vcan_state_is_on(const uint8_t *bytes, unsigned idx)
{
    return vcan_state_get(bytes, idx) == VCAN_STATE_ON;
}
static inline uint8_t vcan_state_from_bool(bool on) { return on ? VCAN_STATE_ON : VCAN_STATE_OFF; }

#ifdef __cplusplus
}
#endif

#endif // VCAN_CODEC_H
