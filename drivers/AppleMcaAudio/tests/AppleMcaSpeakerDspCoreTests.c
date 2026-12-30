/* SPDX-License-Identifier: MIT */
/*
 * Host tests for AppleMcaSpeakerDspCore: board profile dispatch, calibrated
 * acoustic frequency response (J314/J316/J415 + generic LR4 fallback),
 * tweeter low-frequency safety rejection, Bankstown psychoacoustic harmonic
 * generation, multiband bass compression / non-clipping limiters, channel
 * isolation, and silence/limit-cycle stability.
 */

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../AppleMcaSpeakerDspCore.h"

static int g_failures;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

#define TWO_PI 6.28318530717958647692

static void test_profile_dispatch(void)
{
    CHECK(ntasi_mca_dsp_profile_for_board("j314s") == NTASI_MCA_DSP_PROFILE_J314,
          "j314s selects 14-inch MBP profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j414c") == NTASI_MCA_DSP_PROFILE_J314,
          "j414c selects 14-inch MBP profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j504") == NTASI_MCA_DSP_PROFILE_J314,
          "j504 selects 14-inch MBP profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j514s") == NTASI_MCA_DSP_PROFILE_J314,
          "j514s selects 14-inch MBP profile");
    CHECK(ntasi_mca_dsp_profile_for_board("J514S") == NTASI_MCA_DSP_PROFILE_J314,
          "board matching is case-insensitive");
    CHECK(ntasi_mca_dsp_profile_for_board("j614s") == NTASI_MCA_DSP_PROFILE_J314,
          "j614s selects 14-inch MBP profile");

    CHECK(ntasi_mca_dsp_profile_for_board("j316s") == NTASI_MCA_DSP_PROFILE_J316,
          "j316s selects 16-inch MBP profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j416c") == NTASI_MCA_DSP_PROFILE_J316,
          "j416c selects 16-inch MBP profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j516c") == NTASI_MCA_DSP_PROFILE_J316,
          "j516c selects 16-inch MBP profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j616s") == NTASI_MCA_DSP_PROFILE_J316,
          "j616s selects 16-inch MBP profile");

    CHECK(ntasi_mca_dsp_profile_for_board("j415") == NTASI_MCA_DSP_PROFILE_J415,
          "j415 selects 15-inch MBA profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j615") == NTASI_MCA_DSP_PROFILE_J415,
          "j615 selects 15-inch MBA profile");
    CHECK(ntasi_mca_dsp_profile_for_board("j715") == NTASI_MCA_DSP_PROFILE_J415,
          "j715 selects 15-inch MBA profile");

    CHECK(ntasi_mca_dsp_profile_for_board(NULL) == NTASI_MCA_DSP_PROFILE_GENERIC_LR4,
          "NULL board falls back to generic LR4");
    CHECK(ntasi_mca_dsp_profile_for_board("") == NTASI_MCA_DSP_PROFILE_GENERIC_LR4,
          "empty board falls back to generic LR4");
    CHECK(ntasi_mca_dsp_profile_for_board("j413") == NTASI_MCA_DSP_PROFILE_GENERIC_LR4,
          "4-amp j413 falls back to generic LR4");
    CHECK(ntasi_mca_dsp_profile_for_board("j313") == NTASI_MCA_DSP_PROFILE_GENERIC_LR4,
          "j313 falls back to generic LR4");
}

static void test_argument_checks(void)
{
    struct ntasi_mca_dsp_state st;
    int32_t in[4] = { 0 };
    int32_t out[12] = { 0 };

    ntasi_mca_dsp_init(&st, NTASI_MCA_DSP_PROFILE_J314);
    CHECK(ntasi_mca_dsp_process_6amp(NULL, in, 1u, out, 6u) ==
              NTASI_MCA_RENDER_ERR_ARGUMENT,
          "NULL state rejected");
    CHECK(ntasi_mca_dsp_process_6amp(&st, NULL, 1u, out, 6u) ==
              NTASI_MCA_RENDER_ERR_ARGUMENT,
          "NULL input rejected");
    CHECK(ntasi_mca_dsp_process_6amp(&st, in, 1u, NULL, 6u) ==
              NTASI_MCA_RENDER_ERR_ARGUMENT,
          "NULL output rejected");
    CHECK(ntasi_mca_dsp_process_6amp(&st, in, 2u, out, 11u) ==
              NTASI_MCA_RENDER_ERR_CAPACITY,
          "short output buffer rejected");
    CHECK(ntasi_mca_dsp_process_6amp(&st, in, (size_t)-1, out, 12u) ==
              NTASI_MCA_RENDER_ERR_GEOMETRY,
          "overflow frame count rejected");
    CHECK(ntasi_mca_dsp_process_6amp(&st, in, 0u, out, 0u) == NTASI_MCA_RENDER_OK,
          "zero frames succeeds");
}

/* Measure single-tone RMS gain (dB) on woofer and tweeter at a given level. */
static void measure_tone(enum ntasi_mca_dsp_profile profile, double freq_hz,
                         double level_fs, double *out_w_db, double *out_t_db,
                         double *out_sum_db)
{
    static int32_t in[9600 * 2];
    static int32_t out[9600 * 6];
    struct ntasi_mca_dsp_state st;
    const size_t n = 9600u;
    const double amp = level_fs * (double)0x7FFFFFFF;
    double s_in = 0.0;
    double s_w = 0.0;
    double s_t = 0.0;
    double s_sum = 0.0;
    size_t i;

    ntasi_mca_dsp_init(&st, profile);
    for (i = 0; i < n; i++) {
        in[i * 2u + 0u] = (int32_t)(amp * sin(TWO_PI * freq_hz * (double)i / 48000.0));
        in[i * 2u + 1u] = 0;
    }

    CHECK(ntasi_mca_dsp_process_6amp(&st, in, n, out, n * 6u) == NTASI_MCA_RENDER_OK,
          "dsp process at %.0f Hz must succeed", freq_hz);

    for (i = n / 2u; i < n; i++) {
        double x = (double)in[i * 2u];
        double w = (double)out[i * 6u + NTASI_SPKSAFE_LEFT_WOOFER_1];
        double t = (double)out[i * 6u + NTASI_SPKSAFE_LEFT_TWEETER];

        CHECK(out[i * 6u + NTASI_SPKSAFE_LEFT_WOOFER_1] ==
                  out[i * 6u + NTASI_SPKSAFE_LEFT_WOOFER_2],
              "LW1 and LW2 must be identical");
        CHECK(out[i * 6u + NTASI_SPKSAFE_RIGHT_WOOFER_1] == 0 &&
                  out[i * 6u + NTASI_SPKSAFE_RIGHT_TWEETER] == 0 &&
                  out[i * 6u + NTASI_SPKSAFE_RIGHT_WOOFER_2] == 0,
              "silent right channel must remain strictly zero");
        s_in += x * x;
        s_w += w * w;
        s_t += t * t;
        s_sum += (w + t) * (w + t);
    }

    *out_w_db = 10.0 * log10(fmax(s_w / s_in, 1e-18));
    *out_t_db = 10.0 * log10(fmax(s_t / s_in, 1e-18));
    if (out_sum_db != NULL) {
        *out_sum_db = 10.0 * log10(fmax(s_sum / s_in, 1e-18));
    }
}

static void check_band(enum ntasi_mca_dsp_profile profile, double freq_hz,
                       double level_fs, double min_w, double max_w,
                       double min_t, double max_t, bool check_flat_sum)
{
    double dw = 0.0;
    double dt = 0.0;
    double ds = 0.0;

    measure_tone(profile, freq_hz, level_fs, &dw, &dt, &ds);
    CHECK(dw >= min_w && dw <= max_w,
          "[%s] %.0f Hz woofer %.2f dB outside [%.1f, %.1f]",
          ntasi_mca_dsp_profile_name(profile), freq_hz, dw, min_w, max_w);
    CHECK(dt >= min_t && dt <= max_t,
          "[%s] %.0f Hz tweeter %.2f dB outside [%.1f, %.1f]",
          ntasi_mca_dsp_profile_name(profile), freq_hz, dt, min_t, max_t);
    if (check_flat_sum) {
        CHECK(ds >= -0.25 && ds <= 0.25,
              "[%s] %.0f Hz LR4 sum %.2f dB must be flat",
              ntasi_mca_dsp_profile_name(profile), freq_hz, ds);
    }
}

static void test_generic_lr4_fallback(void)
{
    check_band(NTASI_MCA_DSP_PROFILE_GENERIC_LR4, 20.0, 0.25, -55.0, -45.0, -180.0, -120.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_GENERIC_LR4, 80.0, 0.25, -7.0, -5.0, -130.0, -95.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_GENERIC_LR4, 200.0, 0.25, -1.0, 0.5, -90.0, -75.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_GENERIC_LR4, 500.0, 0.25, -0.5, 0.5, -52.0, -45.0, true);
    check_band(NTASI_MCA_DSP_PROFILE_GENERIC_LR4, 2000.0, 0.25, -6.5, -5.5, -6.5, -5.5, true);
    check_band(NTASI_MCA_DSP_PROFILE_GENERIC_LR4, 8000.0, 0.25, -55.0, -48.0, -0.5, 0.5, true);
}

static void test_j314_calibrated_response(void)
{
    /* Test in the linear region (-20 dBFS = 0.10 FS) below dynamics knee.
     * End-to-end response includes Bankstown psychoacoustic bass (which adds
     * ~+6.5 dB warmth around 150-200 Hz and harmonics) + J314 voicing cascades
     * + 30 Hz subsonic woofer protection HPF. */
    check_band(NTASI_MCA_DSP_PROFILE_J314, 20.0, 0.10, -1.0, 3.0, -100.0, -70.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J314, 60.0, 0.10, 5.5, 8.5, -65.0, -50.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J314, 200.0, 0.10, 10.0, 13.0, -33.0, -27.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J314, 800.0, 0.10, -10.5, -5.5, -15.0, -10.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J314, 2500.0, 0.10, -50.0, -38.0, 4.5, 8.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J314, 8000.0, 0.10, -130.0, -90.0, -1.5, 1.5, false);
    check_band(NTASI_MCA_DSP_PROFILE_J314, 16000.0, 0.10, -200.0, -100.0, -1.0, 3.0, false);
}

static void test_j316_and_j415_profiles(void)
{
    /* J316 (16" MBP): steep sub-80 Hz HPF, strong 200 Hz bass, ~1 kHz xover. */
    check_band(NTASI_MCA_DSP_PROFILE_J316, 20.0, 0.10, -90.0, -60.0, -90.0, -60.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J316, 200.0, 0.10, 10.0, 14.5, -35.0, -24.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J316, 8000.0, 0.10, -45.0, -24.0, -1.0, 3.0, false);

    /* J415 (15" MBA): ~4 kHz crossover, deep tweeter low-frequency rejection
     * (>100 dB below 200 Hz), Bankstown + EQ bass warmth at 150 Hz. */
    check_band(NTASI_MCA_DSP_PROFILE_J415, 20.0, 0.10, -35.0, -18.0, -160.0, -100.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J415, 150.0, 0.10, 8.5, 12.5, -160.0, -100.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J415, 1000.0, 0.10, -7.0, -2.0, -160.0, -80.0, false);
    check_band(NTASI_MCA_DSP_PROFILE_J415, 5000.0, 0.10, -35.0, -18.0, 6.0, 12.0, false);
}

/* Measure single DFT bin magnitude at target_hz over [start, end). */
static double dft_mag(const int32_t *samples, size_t stride, size_t offset,
                      size_t start, size_t end, double target_hz)
{
    double re = 0.0;
    double im = 0.0;
    size_t i;

    for (i = start; i < end; i++) {
        double v = (double)samples[i * stride + offset];
        double ang = TWO_PI * target_hz * (double)i / 48000.0;
        re += v * cos(ang);
        im -= v * sin(ang);
    }
    return sqrt(re * re + im * im) / (double)(end - start);
}

static void test_bankstown_harmonics(void)
{
    static int32_t in[9600 * 2];
    static int32_t out_j314[9600 * 6];
    static int32_t out_gen[9600 * 6];
    struct ntasi_mca_dsp_state st;
    const size_t n = 9600u;
    const double f0 = 80.0;
    const double amp = 0.35 * (double)0x7FFFFFFF;
    double m1, m2, m3;
    double g1, g3;
    size_t i;

    for (i = 0; i < n; i++) {
        int32_t s = (int32_t)(amp * sin(TWO_PI * f0 * (double)i / 48000.0));
        in[i * 2u + 0u] = s;
        in[i * 2u + 1u] = s;
    }

    ntasi_mca_dsp_init(&st, NTASI_MCA_DSP_PROFILE_J314);
    CHECK(ntasi_mca_dsp_process_6amp(&st, in, n, out_j314, n * 6u) == NTASI_MCA_RENDER_OK,
          "j314 bankstown run must succeed");
    ntasi_mca_dsp_init(&st, NTASI_MCA_DSP_PROFILE_GENERIC_LR4);
    CHECK(ntasi_mca_dsp_process_6amp(&st, in, n, out_gen, n * 6u) == NTASI_MCA_RENDER_OK,
          "generic bankstown baseline run must succeed");

    /* Use exact integer number of 80 Hz cycles (4800 samples = 8 cycles). */
    m1 = dft_mag(out_j314, 6u, NTASI_SPKSAFE_LEFT_WOOFER_1, 4800u, 9600u, 80.0);
    m2 = dft_mag(out_j314, 6u, NTASI_SPKSAFE_LEFT_WOOFER_1, 4800u, 9600u, 160.0);
    m3 = dft_mag(out_j314, 6u, NTASI_SPKSAFE_LEFT_WOOFER_1, 4800u, 9600u, 240.0);

    g1 = dft_mag(out_gen, 6u, NTASI_SPKSAFE_LEFT_WOOFER_1, 4800u, 9600u, 80.0);
    g3 = dft_mag(out_gen, 6u, NTASI_SPKSAFE_LEFT_WOOFER_1, 4800u, 9600u, 240.0);

    CHECK(20.0 * log10(fmax(m2 / m1, 1e-12)) > -35.0,
          "Bankstown must synthesize 2nd harmonic (160 Hz), got %.1f dBc",
          20.0 * log10(fmax(m2 / m1, 1e-12)));
    CHECK(20.0 * log10(fmax(m3 / m1, 1e-12)) > -30.0,
          "Bankstown must synthesize 3rd harmonic (240 Hz), got %.1f dBc",
          20.0 * log10(fmax(m3 / m1, 1e-12)));
    CHECK(20.0 * log10(fmax(g3 / g1, 1e-12)) < -80.0,
          "Generic LR4 must remain linear (3rd harmonic %.1f dBc)",
          20.0 * log10(fmax(g3 / g1, 1e-12)));
}

static void test_dynamics_and_limiting(void)
{
    double dw_low = 0.0, dt_low = 0.0;
    double dw_hi = 0.0, dt_hi = 0.0;
    double dw_t_low = 0.0, dt_t_low = 0.0;
    double dw_t_hi = 0.0, dt_t_hi = 0.0;

    /* At 80 Hz (+8.4 dB woofer boost), 0.05 FS stays uncompressed while 0.95 FS
     * must engage woofer_bp + woofer_lim to reduce effective gain cleanly. */
    measure_tone(NTASI_MCA_DSP_PROFILE_J314, 80.0, 0.05, &dw_low, &dt_low, NULL);
    measure_tone(NTASI_MCA_DSP_PROFILE_J314, 80.0, 0.95, &dw_hi, &dt_hi, NULL);
    CHECK(dw_low - dw_hi >= 5.0,
          "woofer bass compression+limiter must engage at 0.95 FS (low=%.2f dB, hi=%.2f dB)",
          dw_low, dw_hi);
    CHECK(dw_hi <= 1.0,
          "woofer full-scale gain %.2f dB must stay safely bounded", dw_hi);

    /* At 2500 Hz (+6.2 dB tweeter boost), 0.95 FS must engage tweeter_lim. */
    measure_tone(NTASI_MCA_DSP_PROFILE_J314, 2500.0, 0.05, &dw_t_low, &dt_t_low, NULL);
    measure_tone(NTASI_MCA_DSP_PROFILE_J314, 2500.0, 0.95, &dw_t_hi, &dt_t_hi, NULL);
    CHECK(dt_t_low - dt_t_hi >= 4.0,
          "tweeter limiter must engage at 2500 Hz 0.95 FS (low=%.2f dB, hi=%.2f dB)",
          dt_t_low, dt_t_hi);
}

static void test_silence_stability_and_fullscale_stress(void)
{
    static int32_t in[19200 * 2];
    static int32_t out[19200 * 6];
    const enum ntasi_mca_dsp_profile profiles[4] = {
        NTASI_MCA_DSP_PROFILE_GENERIC_LR4,
        NTASI_MCA_DSP_PROFILE_J314,
        NTASI_MCA_DSP_PROFILE_J316,
        NTASI_MCA_DSP_PROFILE_J415,
    };
    size_t p;

    for (p = 0; p < 4u; p++) {
        struct ntasi_mca_dsp_state st;
        int32_t max_tail = 0;
        size_t i;

        /* 1. Burst of full-scale 80 Hz + 2500 Hz followed by 380 ms silence. */
        memset(in, 0, sizeof(in));
        for (i = 0; i < 960u; i++) {
            double v = 0.5 * sin(TWO_PI * 80.0 * (double)i / 48000.0) +
                       0.5 * sin(TWO_PI * 2500.0 * (double)i / 48000.0);
            int32_t s = (int32_t)(v * (double)0x7FFFFFFF);
            in[i * 2u + 0u] = s;
            in[i * 2u + 1u] = -s;
        }
        ntasi_mca_dsp_init(&st, profiles[p]);
        CHECK(ntasi_mca_dsp_process_6amp(&st, in, 19200u, out, 19200u * 6u) ==
                  NTASI_MCA_RENDER_OK,
              "[%s] burst+silence run must succeed",
              ntasi_mca_dsp_profile_name(profiles[p]));

        for (i = 18240u * 6u; i < 19200u * 6u; i++) {
            int64_t a = (out[i] < 0) ? -(int64_t)out[i] : (int64_t)out[i];
            if (a > (int64_t)max_tail) {
                max_tail = (int32_t)a;
            }
        }
        CHECK(max_tail < 21475, /* < -100 dBFS */
              "[%s] silence tail peak %d must decay below -100 dBFS",
              ntasi_mca_dsp_profile_name(profiles[p]), max_tail);

        /* 2. Full-scale INT32_MIN / INT32_MAX alternating square wave stress. */
        for (i = 0; i < 960u; i++) {
            int32_t v = (((i / 8u) & 1u) != 0u) ? INT32_MAX : INT32_MIN;
            in[i * 2u + 0u] = v;
            in[i * 2u + 1u] = (v == INT32_MAX) ? INT32_MIN : INT32_MAX;
        }
        ntasi_mca_dsp_reset(&st);
        CHECK(ntasi_mca_dsp_process_6amp(&st, in, 960u, out, 960u * 6u) ==
                  NTASI_MCA_RENDER_OK,
              "[%s] full-scale square-wave stress must succeed without UB",
              ntasi_mca_dsp_profile_name(profiles[p]));
    }
}

int main(void)
{
    test_profile_dispatch();
    test_argument_checks();
    test_generic_lr4_fallback();
    test_j314_calibrated_response();
    test_j316_and_j415_profiles();
    test_bankstown_harmonics();
    test_dynamics_and_limiting();
    test_silence_stability_and_fullscale_stress();

    if (g_failures != 0) {
        printf("apple-mca-speaker-dsp: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple-mca-speaker-dsp: calibrated DSP profiles, dynamics and safety passed\n");
    return 0;
}
