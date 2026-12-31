// A faster way to make the PlayStation's sound, for the 3DS. build.py includes this file in PsyZ's psyz_spu.c,
// just before Psyz_SpuPullSamples. It gives the same samples as spu_tick there, but does one voice after the
// other for a stretch of samples, instead of all voices for each sample.
//
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the MPL was
// not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/. (It builds on PsyZ, MPL 2.0.)
#include <stdbool.h>
#define STRETCH 64
#if defined(__ARM_FEATURE_DSP) || defined(__ARM_ARCH_6K__)
#include <arm_acle.h>
static inline int Two(const short* p) { int v; memcpy(&v, p, 4); return v; }
#define MUL2(a, b) ((int)__smuad(a, b))
#define MLA2(a, b, sum) ((int)__smlad(a, b, sum))
static inline int Clip(int v) { return __ssat(v, 16); }
#else
static inline int Two(const short* p) { int v; memcpy(&v, p, 4); return v; }
static inline int MUL2(int a, int b) { return (short)a * (short)b + (a >> 16) * (b >> 16); }
static inline int MLA2(int a, int b, int sum) { return (int)((unsigned)sum + (unsigned)MUL2(a, b)); }
static inline int Clip(int v) { return clamp16(v); }
#endif

static short gauss[1024] __attribute__((aligned(4)));
static struct {
    short window[PSYZ_SPU_NUM_VOICES][4 + ADPCM_BLOCK_SAMPLES]; // four samples from before, then the block
    short in[2][2][64], out[2][64];                             // echo: [side][odd or even], each twice in a row
    bool ready;
} fast;
static void SpuFastReset(void) { memset(&fast, 0, sizeof fast); }

static void NextBlock(int v, VoiceState* s) {
    short* w = fast.window[v];
    bool fresh = s->needs_decode; // just switched on: nothing came before
    if (fresh) memset(w, 0, 8); else memcpy(w, w + ADPCM_BLOCK_SAMPLES, 8);
    if (!fresh && (s->block_flags & 1)) s->cur_addr = s->repeat_addr;
    const u8* block = &spu.ram[s->cur_addr];
    u8 wrapped[ADPCM_BLOCK_BYTES];
    if (s->cur_addr > PSYZ_SPU_RAM_SIZE - ADPCM_BLOCK_BYTES) {
        for (int i = 0; i < ADPCM_BLOCK_BYTES; i++) wrapped[i] = spu.ram[(s->cur_addr + i) & (PSYZ_SPU_RAM_SIZE - 1)];
        block = wrapped;
    }
    spu_adpcm_decode_block(block, &s->hist1, &s->hist2, w + 4, &s->block_flags);
    if (s->block_flags & 4) s->repeat_addr = s->cur_addr;
    s->cur_addr = (s->cur_addr + ADPCM_BLOCK_BYTES) & (PSYZ_SPU_RAM_SIZE - 1);
    s->needs_decode = 0;
}

// Makes n samples with a steady volume. Returns how many came before the voice ended by itself.
static inline __attribute__((always_inline)) int VoiceRun(int v, VoiceState* s, int n, unsigned pitch, const short* fm, const short* noise, short* to) {
    const short* w = fast.window[v];
    unsigned pos = s->spos, idx = s->sample_idx, step = pitch << 4;
    int env = s->env_vol;
    bool ends = !s->needs_decode && (s->block_flags & 3) == 1 && !noise;
    for (int i = 0; i < n; i++) {
        if (fm) {
            unsigned p = (u16)(((short)pitch * (fm[i] + 32768)) >> 15);
            step = (p > 0x3FFF ? 0x3FFF : p) << 4;
        }
        idx += pos >> 16;
        pos &= 0xFFFF;
        while (__builtin_expect(idx > ADPCM_BLOCK_SAMPLES, 0) && !ends) {
            NextBlock(v, s);
            idx -= ADPCM_BLOCK_SAMPLES;
            ends = (s->block_flags & 3) == 1 && !noise;
        }
        if (__builtin_expect(ends, 0) && idx >= ADPCM_BLOCK_SAMPLES - 6) {
            s->spos = pos; s->sample_idx = (u8)idx; s->sinc = step;
            return i;
        }
        int one;
        if (noise) one = noise[i];
        else {
            const short *g = gauss + ((pos >> 6) & ~3u), *x = w + idx;
            one = Clip(MLA2(Two(g + 2), Two(x + 2), MUL2(Two(g), Two(x))) >> 15);
        }
        to[i] = (short)((one * env) >> 15);
        pos += step;
    }
    s->spos = pos; s->sample_idx = (u8)idx; s->sinc = step;
    return n;
}

// One voice, n samples. fm: the voice before it, when that one bends its pitch.
static void Voice(int v, int n, const short* fm, const short* noise, short* to, volatile unsigned short* shown_volume, SPU_VOICE_REG* reg) {
    VoiceState* s = &spu.voice[v];
    unsigned pitch = reg->pitch;
    int i = 0;
    if (!fm && pitch > 0x3FFF) pitch = 0x3FFF;
    while (i < n) {
        if (!s->active || s->delay_ticks || s->key_on_pending) { // rare: one at a time, as in spu_tick
            to[i] = 0;
            if (!s->active) {
                if (!s->key_on_pending) { memset(to + i, 0, (n - i) * 2); return; }
                spu_key_on_voice(v);
                i++;
                continue;
            }
            s->adsr_lo = reg->adsr[0];
            s->adsr_hi = reg->adsr[1];
            if (s->delay_ticks) {
                s->delay_ticks--;
                *shown_volume = 0;
                if (s->key_on_pending) spu_key_on_voice(v);
                i++;
                continue;
            }
        }
        s->adsr_lo = reg->adsr[0];
        s->adsr_hi = reg->adsr[1];
        s->noise_mode = noise != NULL;
        // The volume stays the same until its counter runs out.
        int run = n - i;
        unsigned rate = 0;
        if (s->key_off == 1 || s->key_on_pending) run = 1;
        else {
            rate = spu_voice_envelope_increment(s, spu_voice_envelope_rate(s));
            if (rate) {
                bool held = s->env_state == ADSR_SUSTAIN && s->env_counter % rate == 0 && ((s->adsr_hi & 0x4000) ? s->env_vol == 0 : s->env_vol == 0x7FFF);
                unsigned left = (0x8000 - s->env_counter + rate - 1) / rate;
                if (held) rate |= 0x80000000u;
                else if (left < (unsigned)run) run = (int)left;
            }
        }
        const short *f = fm ? fm + i : NULL, *z = noise ? noise + i : NULL;
        int made = f ? VoiceRun(v, s, run, pitch, f, z, to + i) : z ? VoiceRun(v, s, run, pitch, NULL, z, to + i) : VoiceRun(v, s, run, pitch, NULL, NULL, to + i);
        if (made < run) { // it ended by itself
            if (rate & 0x80000000u) s->env_counter = (s->env_counter + (rate & 0xFFFF) * (unsigned)made) & 0x7FFF;
            else s->env_counter += rate * (unsigned)made;
            s->env_vol = 0;
            s->env_state = ADSR_OFF;
            s->active = 0;
            i += made;
            to[i] = 0;
            spu_voice_envelope_step(s);
            *shown_volume = 0;
            if (s->key_on_pending) spu_key_on_voice(v);
            i++;
            continue;
        }
        if (rate & 0x80000000u) s->env_counter = (s->env_counter + (rate & 0xFFFF) * (unsigned)run) & 0x7FFF;
        else {
            s->env_counter += rate * (unsigned)(run - 1);
            spu_voice_envelope_step(s);
        }
        *shown_volume = (unsigned short)s->env_vol;
        i += run;
        if (s->key_on_pending) spu_key_on_voice(v);
    }
}

// ---- echo
static const short half_band[20] __attribute__((aligned(4))) = {-1, 2, -10, 35, -103, 266, -616, 1332, -2960, 10246, 10246, -2960, 1332, -616, 266, -103, 35, -10, 2, -1};
static inline int HalfBand(const short* x) { // 20 samples in a row
    int sum = 0;
    for (int i = 0; i < 20; i += 4) sum = MLA2(Two(half_band + i + 2), Two(x + i + 2), MLA2(Two(half_band + i), Two(x + i), sum));
    return sum;
}
static inline void Keep(short* a, unsigned at, int v) { a[at & 31] = a[(at & 31) + 32] = (short)v; }

typedef struct {
    unsigned same_from, other_from, same_to, other_to, comb[4], pass1, pass2, pass1_from, pass2_from;
    int in;
} EchoSide;
static struct { EchoSide side[2]; int wall, iir, iir_rest, comb[4], pass1, pass1_neg, pass2, pass2_neg; unsigned base; bool writes; } echo;

static inline unsigned EchoAt(unsigned offset) {
    unsigned a = (spu.reverb_cur + offset) & 0x7FFFF;
    if (a < echo.base) a += echo.base;
    return a & 0x7FFFF;
}
static inline int EchoRead(unsigned offset) { short v; memcpy(&v, &spu.ram[EchoAt(offset) & ~1u], 2); return v; }
static inline void EchoWrite(unsigned offset, int v) { short s = (short)v; if (echo.writes) memcpy(&spu.ram[EchoAt(offset) & ~1u], &s, 2); }

static void EchoStart(void) { // the settings cannot change within a stretch
    SPU_RXX* q = (SPU_RXX*)&_spu_RXX->rxx;
#define SIDE(i, L, R) echo.side[i] = (EchoSide){q->d##L##SAME * 8u, q->d##R##DIFF * 8u, q->m##L##SAME * 8u, q->m##L##DIFF * 8u, \
        {q->m##L##COMB1 * 8u, q->m##L##COMB2 * 8u, q->m##L##COMB3 * 8u, q->m##L##COMB4 * 8u}, q->m##L##APF1 * 8u, q->m##L##APF2 * 8u, \
        (u16)(q->m##L##APF1 - q->dAPF1) * 8u, (u16)(q->m##L##APF2 - q->dAPF2) * 8u, spu_s16(q->v##L##IN)}
    SIDE(0, L, R);
    SIDE(1, R, L);
#undef SIDE
    echo.wall = spu_s16(q->vWALL);
    echo.iir = spu_s16(q->vIIR);
    echo.iir_rest = 32768 - echo.iir;
    echo.comb[0] = spu_s16(q->vCOMB1); echo.comb[1] = spu_s16(q->vCOMB2); echo.comb[2] = spu_s16(q->vCOMB3); echo.comb[3] = spu_s16(q->vCOMB4);
    echo.pass1 = spu_s16(q->vAPF1); echo.pass2 = spu_s16(q->vAPF2);
    echo.pass1_neg = reverb_inverse_phase(q->vAPF1); echo.pass2_neg = reverb_inverse_phase(q->vAPF2);
    echo.base = ((unsigned)q->rev_work_addr << 3) & 0x7FFFF;
    echo.writes = (q->spucnt & SPU_CTRL_MASK_REVERB_MASTER_ENABLE) != 0;
}
static int EchoStep(int right, int sample) {
    const EchoSide* e = &echo.side[right];
    int in = (sample * e->in) >> 14;
    int a = Clip((((EchoRead(e->same_from) * echo.wall) >> 14) + in) >> 1);
    int b = Clip((((EchoRead(e->other_from) * echo.wall) >> 14) + in) >> 1);
    int was_a = EchoRead(e->same_to - 2), was_b = EchoRead(e->other_to - 2);
    if (echo.iir != -32768) { // 32768 - iir needs 17 bits
        a = Clip((((a * echo.iir) >> 14) + (int)(((int64_t)was_a * echo.iir_rest) >> 14)) >> 1);
        b = Clip((((b * echo.iir) >> 14) + (int)(((int64_t)was_b * echo.iir_rest) >> 14)) >> 1);
    } else {
        a = Clip((((a * echo.iir) >> 14) + reverb_iir_previous(was_a, echo.iir)) >> 1);
        b = Clip((((b * echo.iir) >> 14) + reverb_iir_previous(was_b, echo.iir)) >> 1);
    }
    EchoWrite(e->same_to, a);
    EchoWrite(e->other_to, b);
    int sum = 0;
    for (int i = 0; i < 4; i++) sum += (EchoRead(e->comb[i]) * echo.comb[i]) >> 14;
    int back1 = EchoRead(e->pass1_from), back2 = EchoRead(e->pass2_from);
    int mix1 = Clip((sum + ((back1 * echo.pass1_neg) >> 14)) >> 1);
    int mix2 = Clip(back1 + ((((mix1 * echo.pass1) >> 14) + ((back2 * echo.pass2_neg) >> 14)) >> 1));
    int out = Clip(back2 + ((mix2 * echo.pass2) >> 15));
    EchoWrite(e->pass1, mix1);
    EchoWrite(e->pass2, mix2);
    if (right) {
        SPU_RXX* q = (SPU_RXX*)&_spu_RXX->rxx;
        spu.reverb_cur = (spu.reverb_cur + 2) & 0x7FFFF;
        if (spu.reverb_cur < ((unsigned)q->rev_work_addr << 3)) spu.reverb_cur = (unsigned)q->rev_work_addr << 3;
    }
    return out;
}

static void SpuStretch(short* out, int n) {
    SPU_RXX* q = (SPU_RXX*)&_spu_RXX->rxx;
    unsigned control = q->spucnt;
    static int dry[2][STRETCH], wet[2][STRETCH];
    static short made[2][STRETCH], noise[STRETCH], cd[STRETCH][2], keep1[STRETCH], keep3[STRETCH], none[STRETCH];
    if (!fast.ready) {
        for (int i = 0; i < 1024; i++) gauss[i] = (short)spu_gauss_tbl[i];
        fast.ready = true;
    }
    memset(dry, 0, sizeof dry);
    memset(wet, 0, sizeof wet);

    // music from the disc
    bool more = true;
    for (int i = 0; i < n; i++) {
        if (more && spu.cd_ring_count < CD_RING_LOW_WATER) {
            size_t space = CD_RING_FRAMES - spu.cd_ring_count, at = (spu.cd_ring_read + spu.cd_ring_count) & CD_RING_MASK;
            size_t chunk = CD_RING_FRAMES - at;
            size_t got = Psyz_CdPullSamples(&spu.cd_ring[at * 2], chunk > space ? space : chunk);
            spu.cd_ring_count += got;
            more = got != 0; // nothing there: ask again in the next stretch
        }
        cd[i][0] = cd[i][1] = 0;
        if (spu.cd_ring_count > 0) {
            cd[i][0] = spu.cd_ring[spu.cd_ring_read * 2];
            cd[i][1] = spu.cd_ring[spu.cd_ring_read * 2 + 1];
            spu.cd_ring_read = (spu.cd_ring_read + 1) & CD_RING_MASK;
            spu.cd_ring_count--;
        }
    }
    int slower = 4 + ((control >> 8) & 3), period = 0x20000 >> ((control >> 10) & 15);
    for (int i = 0; i < n; i++) {
        spu.noise_timer -= slower;
        if (spu.noise_timer < 0) {
            unsigned level = spu.noise_level;
            spu.noise_level = (u16)((level << 1) | (((level >> 15) ^ (level >> 12) ^ (level >> 11) ^ (level >> 10) ^ 1) & 1));
            spu.noise_timer += period;
            if (spu.noise_timer < 0) spu.noise_timer += period;
        }
        noise[i] = (short)spu.noise_level;
    }

    const short *before = none, *one = none, *three = none;
    bool heard = (control & SPU_CTRL_MASK_MUTE_SPU) != 0;
    for (int v = 0; v < PSYZ_SPU_NUM_VOICES; v++) {
        VoiceState* s = &spu.voice[v];
        // A new volume counts from the second sample on.
        int left0 = s->volume_current[0], right0 = s->volume_current[1];
        int left = s->volume_current[0] = (short)voice_vol(q->voice[v].volume.left);
        int right = s->volume_current[1] = (short)voice_vol(q->voice[v].volume.right);
        if (!s->active && !s->key_on_pending) { before = none; continue; }
        unsigned word = (unsigned)v >> 4, bit = 1u << (v & 15);
        short* to = made[v & 1];
        Voice(v, n, v && (q->chan_fm[word] & bit) ? before : NULL, (q->noise_mode[word] & bit) ? noise : NULL, to, (volatile unsigned short*)&q->voice[v].volumex, &q->voice[v]);
        before = to;
        if (v == 1) { memcpy(keep1, to, n * 2); one = keep1; }
        if (v == 3) { memcpy(keep3, to, n * 2); three = keep3; }
        if (!heard || !(left | right | left0 | right0)) continue;
        int(*bus)[STRETCH] = (q->rev_mode[word] & bit) ? wet : dry;
        bus[0][0] += (to[0] * left0) >> 15;
        bus[1][0] += (to[0] * right0) >> 15;
        for (int i = 1; i < n; i++) {
            int x = to[i];
            bus[0][i] += (x * left) >> 15;
            bus[1][i] += (x * right) >> 15;
        }
    }

    EchoStart();
    int main_left = spu.main_volume[0], main_right = spu.main_volume[1];
    spu.main_volume[0] = (short)voice_vol(q->main_vol.left);
    spu.main_volume[1] = (short)voice_vol(q->main_vol.right);
    bool cd_on = (control & SPU_CTRL_MASK_CD_AUDIO_ENABLE) != 0;
    int echo_left = spu_s16(q->rev_vol.left), echo_right = spu_s16(q->rev_vol.right);
    for (int i = 0; i < n; i++) {
        unsigned c = spu.reverb_phase, half = c >> 1, odd = c & 1;
        Keep(fast.in[0][odd], half, Clip(wet[0][i]));
        Keep(fast.in[1][odd], half, Clip(wet[1][i]));
        int side = odd ? 0 : 1, last = ((c + 64 - 19) & 63) >> 1; // 19 samples ago, of the other kind
        int down = Clip((HalfBand(&fast.in[side][odd][half + 32 - 19]) + 16384 * fast.in[side][odd ^ 1][last]) >> 15);
        Keep(fast.out[side], half, EchoStep(side, down));
        int echoes[2];
        echoes[side] = Clip(HalfBand(&fast.out[side][half + 32 - 19]) >> 14);
        echoes[side ^ 1] = fast.out[side ^ 1][last];
        spu.reverb_phase = (c + 1) & 63;
        int l = dry[0][i] + wet[0][i] + ((echoes[0] * echo_left) >> 15), r = dry[1][i] + wet[1][i] + ((echoes[1] * echo_right) >> 15);
        if (cd_on) { l += (cd[i][0] * q->cd_vol.left) >> 15; r += (cd[i][1] * q->cd_vol.right) >> 15; }
        out[i * 2] = (short)((Clip(l) * main_left) >> 15);
        out[i * 2 + 1] = (short)((Clip(r) * main_right) >> 15);
        main_left = spu.main_volume[0];
        main_right = spu.main_volume[1];
        short* save = (short*)&spu.ram[spu.capture_pos];
        save[0] = cd[i][0];
        save[0x200] = cd[i][1];
        save[0x400] = one[i];
        save[0x600] = three[i];
        unsigned was = spu.capture_pos;
        spu.capture_pos = (was + 2) & 0x3FF;
        if ((was ^ spu.capture_pos) & 0x200) q->spustat ^= 1u << 11;
    }
}
