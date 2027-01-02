/* MARCO POLO: a two-way signal test between two radios that both have this app open.
 *
 * MENU sends one MARCO. The other radio measures it and answers POLO by itself, with what it measured; this radio
 * measures the POLO too, so one press gives both directions.
 *
 *   DBM   the receive level while the packet came in (S9 = -93 dBm, 6 dB an S-unit)
 *   SNR   that level over the same radio's own background, in dB: an estimate, not a lab figure
 *
 * 1 and 2 make five calls each for antenna A and antenna B, and 3 shows the averages side by side. They are kept in the
 * flash, so the radio can be switched off to change the antenna.
 *
 * A page on the phone (web/) can ask for five calls too. They are counted on their own and never touch A and B.
 *
 * - A MARCO is sent once and never repeated, so a miss is counted as a miss.
 * - Only a MARCO is ever answered, never a POLO: two radios can't answer each other for ever.
 * - The radio's name (MENU, SYSTEM, RADIO NAME) is in every packet, in clear. Any name will do; both may have the same.
 * - Simplex only. Which bands may be used is the radio's TX lock's business; every transmit check of the radio applies.
 *
 * The modem's set-up, the sending, the receiving and the noise floor follow textcore.c of the TEXT app of
 * Open-UV5R-Mini (https://github.com/MegaTheLEGEND/UV-5R-Mini-Apps, MIT with the Commons Clause: credit the project,
 * link to it, don't sell it). TEXT's packets and these ignore each other. */
#include "app/userapp.h"
#include "app/monitor.h"
#include "driver/bk4819.h"
#include "app/appdata.h"
#include "module/feature.h"
#include "store/calib.h"
#include "store/name.h"

#define APP_VERSION "0.5"
#define APP_SYSTEM  "1.0.26"
#define APP_NEEDS   "BK4819_SetFrequency"
#define APP_WARN    "Experimental. While it is open it answers other radios with this app by itself: it transmits."

/* ------------------------------------------------------------------ the packet: 32 bytes, scrambled as TEXT's are
 *  0      0xD7
 *  1      version 2 << 4 | what: 1 MARCO, 2 POLO
 *  2      the MARCO's number; a POLO has the one it answers
 *  3-14   the name of who sends it, zeros after it
 * 15-26   POLO: whose MARCO it answers. MARCO: zeros
 * 27      POLO: the level the MARCO came in with, as -dBm
 * 28      POLO: the background there, as -dBm; 255: not known yet
 * 29-30   CRC-16 (CCITT, from 0xFFFF) of bytes 0-28, high byte first
 * 31      0x55, not checked: the end of a packet is where the signal goes away */
#define PKT_LEN   32u
#define PKT_MAGIC 0xD7u
#define PKT_VER   2u
#define MARCO     1u
#define POLO      2u
#define CALL_MAX  NAME_LEN               /* 12 */
#define CRC_AT    29u
#define UNKNOWN   255u

typedef struct {
	uint8_t what, num, level, noise;     /* level, noise: -dBm */
	char    from[CALL_MAX + 1u], to[CALL_MAX + 1u];
} Pkt_t;

static void scramble(uint8_t *p)         /* and back */
{
	uint8_t l = 0xA5;

	for (unsigned i = 0; i < PKT_LEN; i++) {
		p[i] ^= l;
		l = (uint8_t)((l << 1) ^ ((l & 0x80u) ? 0x1Du : 0u));
	}
}

static uint16_t crc16(const uint8_t *p, unsigned n)
{
	uint16_t c = 0xFFFF;

	while (n--) {
		c = (uint16_t)(c ^ (*p++ << 8));
		for (unsigned i = 0; i < 8u; i++)
			c = (uint16_t)(c << 1 ^ (c & 0x8000u ? 0x1021 : 0));
	}
	return c;
}

static void seal(const Pkt_t *k, uint8_t *p)
{
	uint16_t c;

	memset(p, 0, PKT_LEN);
	p[0] = PKT_MAGIC;
	p[1] = (uint8_t)(PKT_VER << 4 | k->what);
	p[2] = k->num;
	for (unsigned i = 0; i < CALL_MAX && k->from[i]; i++)
		p[3u + i] = (uint8_t)k->from[i];
	if (k->what == POLO) {
		for (unsigned i = 0; i < CALL_MAX && k->to[i]; i++)
			p[15u + i] = (uint8_t)k->to[i];
		p[27] = k->level;
		p[28] = k->noise;
	}
	c = crc16(p, CRC_AT);
	p[CRC_AT] = (uint8_t)(c >> 8);
	p[CRC_AT + 1u] = (uint8_t)c;
	p[31] = 0x55;
	scramble(p);
}

static void take_call(char *to, const uint8_t *p)
{
	unsigned i = 0;

	for (; i < CALL_MAX && p[i]; i++)
		to[i] = p[i] < 0x20u || p[i] > 0x7Eu ? '?' : (char)p[i];
	to[i] = 0;
}

static bool unseal(const uint8_t *in, Pkt_t *k)
{
	uint8_t p[PKT_LEN];

	memcpy(p, in, PKT_LEN);
	scramble(p);
	if (p[0] != PKT_MAGIC || crc16(p, CRC_AT) != (uint16_t)(p[CRC_AT] << 8 | p[CRC_AT + 1u]) || p[1] >> 4 != PKT_VER)
		return false;
	k->what = p[1] & 15u;
	k->num = p[2];
	k->level = p[27];
	k->noise = p[28];
	take_call(k->from, &p[3]);
	take_call(k->to, &p[15]);
	return k->what == MARCO || k->what == POLO;
}

static bool same(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return *a == *b;
}

/* ------------------------------------------------------------------ what the app knows */
#define WAIT_MS   2250u                  /* for the POLO, from the end of the MARCO. The first tick after sending counts 250 at most */
#define REPLY_MS  250u
#define REPLY_RND 150u
#define QUIET_MS  150u
#define HOLD_MS   600u                   /* a POLO waits this long for a quiet channel, then goes anyway (as TEXT's replies) */
#define SETTLE_MS 300u                   /* after sending: the receiver is not read for the background yet */
#define NOISE_MS  20u
#define NOISE_MIN 25u                    /* half a second of background before SNR is given */
#define COUNT_MAX 999u

typedef struct { bool ok; uint8_t level, noise; } Reading_t;

static const char *s_say;                /* the status line */
static char      s_say_buf[24];
static uint16_t  s_say_color;
static bool      s_redraw;
static Reading_t s_they, s_we;           /* they heard you, you heard them */
static uint16_t  s_sent, s_back;

static uint8_t   s_num;                  /* the last MARCO's number, */
static char      s_me[CALL_MAX + 1u];    /* and the name it went out with */
static bool      s_waiting;
static uint16_t  s_wait_ms;

static bool      s_owe;                  /* a POLO to send */
static uint16_t  s_owe_ms, s_hold_ms;
static Pkt_t     s_reply;

static uint16_t  s_rx[PKT_LEN / 2u];
static uint8_t   s_rx_n;
static bool      s_rx_on;
static uint16_t  s_rx_ms;
static uint32_t  s_lev_sum;              /* the level while a packet comes in */
static uint16_t  s_lev_n;

static uint32_t  s_noise16;              /* the background, raw x 16, averaged */
static uint8_t   s_noise_n;
static uint16_t  s_noise_ms, s_settle_ms;

/* The A/B test: 1 and 2 make RUN_CALLS calls each for one antenna, added to what it has. Kept in the app's own bytes of the
 * flash, since the radio is switched off to change the antenna. */
#define RUN_CALLS   5u
#define AB_MAX      99u                  /* calls for one antenna: what the results page has room for */
#define GAP_MS      1500u                /* from the end of one call to the next */
#define BUSY_MS     500u                 /* a busy channel: tried again after this, */
#define BUSY_TRIES  20u                  /* this many times */
#define SAVE_MS     500u                 /* the radio takes one save every 5 s: tried again after this, */
#define SAVE_TRIES  24u                  /* this many times */
#define AB_KEY      0x3342504Du          /* "MPB3" */

typedef struct {
	uint16_t sent, back, strong, spare;  /* strong: came back, too strong to measure */
	uint32_t they, we;                   /* sums of -dBm */
} Side_t;

static Side_t      s_ab[2];
static uint8_t     s_run;                /* 0, or 1: A, 2: B, RUN_PAGE: the phone's */
static uint8_t     s_for;                /* whose call is under way, as s_run */
static uint8_t     s_left, s_busy_n, s_save_n;
static bool        s_dirty, s_results, s_full;
static uint16_t    s_gap_ms, s_save_ms;
static const char *s_done;               /* what "SAVED" is put after; 0: nothing is said */
static char        s_done_buf[12];

/* The phone page's run. The radio keeps the last one, so a page that lost the link can ask for what it missed. */
#define RUN_PAGE 3u
typedef enum { C_NONE, C_SENT, C_BACK, C_MISSED, C_VOID } CallState_t;   /* C_VOID: talked over, neither back nor missed */
typedef struct { uint8_t state, they, they_noise, we, we_noise; } PageCall_t;   /* levels: -dBm */

static uint16_t    s_pg_id;              /* the run's number, made by the page; 0: none yet */
static uint8_t     s_pg_n;               /* calls made */
static bool        s_pg_want, s_pg_stop; /* asked for, not done yet: the page's line is only noted, tick() acts on it */
static const char *s_pg_end;             /* why it is over; 0: it is not */
static PageCall_t  s_pg[RUN_CALLS];
static char        s_pg_name[CALL_MAX + 1u];   /* who answered */

static void say(const char *what, uint16_t color)
{
	s_say = what;
	s_say_color = color;
	s_redraw = true;
}

static void say_call(const char *what, const char *call, uint16_t color)
{
	Put(Put(s_say_buf, what), call);
	say(s_say_buf, color);
}

static uint8_t minus_dbm(uint32_t raw)   /* dBm = raw / 2 - 160, as a positive number */
{
	int d = 160 - (int)(raw / 2u);

	return (uint8_t)(d < 0 ? 0 : d > 160 ? 160 : d);
}

static uint8_t s_units(uint8_t minus)
{
	int s = minus <= 93u ? 9 : 9 - ((int)minus - 93 + 5) / 6;

	return (uint8_t)(s < 1 ? 1 : s);
}

static uint8_t noise_now(void)
{
	return s_noise_n < NOISE_MIN ? UNKNOWN : minus_dbm((s_noise16 + 8u) / 16u);
}

/* ------------------------------------------------------------------ why it would not send, or 0 */
static const char *refusal(void)
{
	if (gVfo.tx_freq && gVfo.tx_freq != gVfo.freq)
		return "NO REPEATERS: SIMPLEX";
	return RADIO_TxRefusal();
}

/* ------------------------------------------------------------------ the modem (after TEXT's textcore.c)
 * The chip's FSK modem at 450 baud, 4 sync bytes, no CRC of its own. Two of these radios hear each other with the
 * receiver some 550 Hz low. */
#define REG_2B    0x2Bu
#define REG_40    0x40u
#define FLAG_SYNC (1u << 1)
#define FLAG_FULL (1u << 12)
#define FLAG_DONE (1u << 13)
#define RX_FLAGS  (FLAG_SYNC | FLAG_FULL | FLAG_DONE)
#define TX_DONE   (1u << 15)
#define MIC_BITS  0x3Fu
#define WORDS     (PKT_LEN / 2u)
#define WORD_MS   700u                   /* no word this long: the packet is over */
#define R59_TX    0x00F8u
#define R59_RX    0x0008u
#define TX_ON     0x0800u
#define RX_ON     0x1000u
#define RX_LOW    55u                    /* 550 Hz, in 10 Hz */
#define BUSY_RAW  120u                   /* -100 dBm: busy is never below this */
#define BUSY_OVER 20u                    /* busy is this far (10 dB) above the radio's own noise floor */

static void modem_set(bool tx)
{
	BK4819_WriteRegister(0x70, 0x00E0);
	BK4819_WriteRegister(0x72, 4646);
	BK4819_WriteRegister(0x58, 0x0301);
	BK4819_WriteRegister(0x5A, 0x3072);
	BK4819_WriteRegister(0x5B, 0x576C);
	BK4819_WriteRegister(0x5C, 0x5625);
	BK4819_WriteRegister(0x5D, (uint16_t)((tx ? 32u : 34u) << 8));
	BK4819_WriteRegister(0x5E, 64u << 3 | 1u);
}

static void rx_restart(void)
{
	BK4819_WriteRegister(0x59, 0x4000u | R59_RX);
	BK4819_WriteRegister(0x59, R59_RX);
	(void)BK4819_TakeFlags(RX_FLAGS);
	BK4819_WriteRegister(0x59, RX_ON | R59_RX);
	s_rx_on = false;
	s_rx_n = 0;
}

static uint32_t s_tuned;                 /* asked for last, and the registers after the system applied its trim */
static uint16_t s_r38, s_r39;

static void rx_arm(void)
{
	uint32_t f = gVfo.freq - RX_LOW;

	if (f != s_tuned || BK4819_ReadRegister(0x38) != s_r38 || BK4819_ReadRegister(0x39) != s_r39) {
		BK4819_SetFrequency(f);
		s_tuned = f;
		s_r38 = BK4819_ReadRegister(0x38);
		s_r39 = BK4819_ReadRegister(0x39);
		BK4819_WriteRegister(0x30, 0x0000);
		BK4819_WriteRegister(0x30, 0xBFF1);
	}
	modem_set(false);
	BK4819_WriteRegister(0x3F, (uint16_t)(BK4819_ReadRegister(0x3F) | RX_FLAGS));
	rx_restart();
}

/* the system writes these registers too (after PTT, for one): then the receiver has to be set again */
static bool rx_armed(void)
{
	return (BK4819_ReadRegister(0x3F) & RX_FLAGS) == RX_FLAGS && BK4819_ReadRegister(0x58) == 0x0301;
}

static void modem_off(void)
{
	BK4819_WriteRegister(0x59, 0x4000);
	BK4819_WriteRegister(0x58, 0);
	BK4819_WriteRegister(0x70, 0);
	BK4819_WriteRegister(0x3F, (uint16_t)(BK4819_ReadRegister(0x3F) & ~RX_FLAGS));
	(void)BK4819_TakeFlags(RX_FLAGS);
}

static bool tx_wait(void)                /* 1.5 s at most */
{
	for (unsigned i = 0; i < 300u; i++) {
		SYSTEM_WatchdogClear();
		SYSTEM_DelayMs(5);
		if (BK4819_ReadRegister(0x0C) & 1u) {
			BK4819_WriteRegister(0x02, 0);
			if (BK4819_ReadRegister(0x02) & TX_DONE)
				return true;
		}
	}
	return false;
}

/* one packet, in one go (about a second); 0: sent, or why not */
static const char *transmit(const Pkt_t *k)
{
	uint8_t  b[PKT_LEN];
	uint16_t tone, r40, r2b, r7d;
	const char *why = refusal();
	bool ok;

	if (why)
		return why;
	seal(k, b);
	modem_off();
	APP_OwnSide();
	tone = gVfo.tx_tone;
	r7d = BK4819_ReadRegister(0x7D);
	gVfo.tx_tone = 0;
	ok = RADIO_StartTx();
	gVfo.tx_tone = tone;
	if (!ok) {
		why = RADIO_TxRefusal();
		rx_arm();
		return why ? why : "TX REFUSED";
	}
	BK4819_WriteRegister(0x7D, (uint16_t)(r7d & ~MIC_BITS));   /* the microphone off */
	r40 = BK4819_ReadRegister(REG_40);
	r2b = BK4819_ReadRegister(REG_2B);
	BK4819_WriteRegister(REG_40, (uint16_t)((r40 & 0xF000u) | (gVfo.narrow ? 1200u : 1300u)));
	BK4819_WriteRegister(REG_2B, 5);
	modem_set(true);
	SYSTEM_DelayMs(30);
	BK4819_WriteRegister(0x59, 0x8000u | 0x4000u | R59_TX);
	BK4819_WriteRegister(0x59, R59_TX);
	BK4819_WriteRegister(0x02, 0);
	BK4819_WriteRegister(0x3F, TX_DONE);
	SYSTEM_DelayMs(20);
	for (unsigned i = 0; i < PKT_LEN; i += 2)
		BK4819_WriteRegister(0x5F, (uint16_t)(b[i + 1u] << 8 | b[i]));
	BK4819_WriteRegister(0x59, TX_ON | R59_TX);
	if (!tx_wait())
		why = "NO ANSWER: THE CHIP";
	BK4819_WriteRegister(0x59, R59_TX);
	BK4819_WriteRegister(0x02, 0);
	SYSTEM_DelayMs(20);
	BK4819_WriteRegister(REG_40, r40);
	BK4819_WriteRegister(REG_2B, r2b);
	BK4819_WriteRegister(0x3F, 0);
	RADIO_EndTx();
	BK4819_WriteRegister(0x7D, r7d);
	rx_arm();
	s_settle_ms = SETTLE_MS;
	return why;
}

static void level_take(void)
{
	s_lev_sum += BK4819_GetRSSI();
	s_lev_n++;
}

/* true: a whole packet is in s_rx, and s_lev_* has the level it came with */
static bool rx_poll(void)
{
	uint16_t f;
	unsigned n;

	if (!rx_armed()) {
		rx_arm();
		return false;
	}
	f = BK4819_TakeFlags(RX_FLAGS);
	if (f & FLAG_SYNC) {
		s_rx_on = true;
		s_rx_n = 0;
		s_rx_ms = WORD_MS;
		s_lev_sum = s_lev_n = 0;
	}
	if (f & (FLAG_FULL | FLAG_DONE)) {
		n = f & FLAG_DONE ? WORDS : 1u;
		while (n-- && s_rx_n < WORDS)
			s_rx[s_rx_n++] = BK4819_ReadRegister(0x5F);
		s_rx_ms = WORD_MS;
		if (!s_rx_on) {                  /* words without their sync word: the level starts here */
			s_rx_on = true;
			s_lev_sum = s_lev_n = 0;
		}
		if (s_rx_n >= WORDS) {
			if (!s_lev_n)
				level_take();
			rx_restart();
			return true;
		}
	}
	if (s_rx_on) {
		level_take();
		if (s_rx_ms <= APP_TICK_MS)
			rx_restart();
		else
			s_rx_ms = (uint16_t)(s_rx_ms - APP_TICK_MS);
	}
	return false;
}

/* This radio's noise floor, in RSSI x 64, as TEXT learns it (textcore.c has the why of each number): a quieter reading pulls it
 * down by a quarter of the gap, it climbs by 1 raw every 3 s, readings 10 dB above it are a signal and are left out
 * unless they last 20 s, and it never goes above -85 dBm. True: this reading was a signal. */
#define FLOOR_RISE_MS   3000u
#define FLOOR_RESEED_MS 20000u
#define FLOOR_LOW_MS    1000u
#define FLOOR_MAX       150u
static uint16_t s_floor, s_up_ms, s_over_ms, s_over_min, s_low_ms;

static bool floor_learn(uint16_t rssi)
{
	uint16_t r = (uint16_t)(rssi * 64u);
	bool over;

	if (!s_floor) {
		s_floor = r > FLOOR_MAX * 64u ? (uint16_t)(FLOOR_MAX * 64u) : r;
		return r >= s_floor + BUSY_OVER * 64u;
	}
	over = r >= s_floor + BUSY_OVER * 64u;
	if (!over) {
		s_up_ms = (uint16_t)(s_up_ms + APP_TICK_MS);
		if (s_up_ms >= FLOOR_RISE_MS) {
			s_up_ms = (uint16_t)(s_up_ms - FLOOR_RISE_MS);
			if (s_floor + 64u <= FLOOR_MAX * 64u)
				s_floor = (uint16_t)(s_floor + 64u);
		}
		s_low_ms = s_low_ms < FLOOR_LOW_MS ? (uint16_t)(s_low_ms + APP_TICK_MS) : s_low_ms;
		if (s_low_ms >= FLOOR_LOW_MS)
			s_over_ms = 0;
		if (r < s_floor)
			s_floor = (uint16_t)(s_floor - (s_floor - r + 3u) / 4u);
	} else {
		s_low_ms = 0;
		if (!s_over_ms || r < s_over_min)
			s_over_min = r;
	}
	if (over || s_over_ms) {
		s_over_ms = (uint16_t)(s_over_ms + APP_TICK_MS);
		if (s_over_ms >= FLOOR_RESEED_MS) {
			if (s_over_min > FLOOR_MAX * 64u)
				s_over_min = (uint16_t)(FLOOR_MAX * 64u);
			if (s_over_min > s_floor)
				s_floor = s_over_min;
			s_over_ms = 0;
		}
	}
	return over;
}

static bool busy_air(void)
{
	uint16_t lim = (uint16_t)(s_floor / 64u + BUSY_OVER);

	return BK4819_GetRSSI() >= (lim > BUSY_RAW ? lim : BUSY_RAW);
}

/* the background for SNR: the average of about the last 64 quiet readings, 1.3 s */
static void background(void)
{
	uint16_t r = BK4819_GetRSSI();
	bool signal;

	if (s_settle_ms) {
		s_settle_ms = s_settle_ms > APP_TICK_MS ? (uint16_t)(s_settle_ms - APP_TICK_MS) : 0;
		return;
	}
	signal = floor_learn(r);
	if ((s_noise_ms = (uint16_t)(s_noise_ms + APP_TICK_MS)) < NOISE_MS)
		return;
	s_noise_ms = 0;
	if (signal)
		return;
	s_noise16 = s_noise_n ? (s_noise16 * 63u + r * 16u + 32u) / 64u : r * 16u;
	if (s_noise_n < NOISE_MIN)
		s_noise_n++;
}

/* ------------------------------------------------------------------ the phone page (web/main.js)
 * From the page: "run ID", "stop", "state". Each is answered at once (never "@ok": that is the link's own last line).
 * To the page, as answers to "state" and as they happen:
 *   R ID FREQ CALLS END            END: RUNNING, DONE, STOPPED, or why it ended; FREQ in 10 Hz
 *   C ID N STATE THEY NOISE WE NOISE NAME    levels as -dBm, noise 255: not known; STATE as CallState_t */
static char *put_num(char *o, unsigned v)
{
	*o++ = ' ';
	return PutInt(o, (int)v);
}

static void pg_line(char *b, unsigned n) /* n: 0 the run, else a call */
{
	char *o;

	if (!n) {
		o = put_num(Put(b, "R"), s_pg_id);
		o = put_num(o, gVfo.freq);
		o = put_num(o, s_pg_n);
		*o++ = ' ';
		Put(o, s_pg_end ? s_pg_end : s_pg_id ? "RUNNING" : "NONE");
		return;
	}
	const PageCall_t *c = &s_pg[n - 1u];

	o = put_num(Put(b, "C"), s_pg_id);
	o = put_num(o, n);
	o = put_num(o, c->state);
	o = put_num(o, c->they);
	o = put_num(o, c->they_noise);
	o = put_num(o, c->we);
	o = put_num(o, c->we_noise);
	*o++ = ' ';
	Put(o, s_pg_name);
}

static void pg_event(unsigned n)
{
	char b[80];

	pg_line(b, n);
	MON_Event("msg", b);
}

static void pg_call(CallState_t state)   /* the call under way, or the one just sent */
{
	if (!s_pg_n)
		return;
	s_pg[s_pg_n - 1u].state = (uint8_t)state;
	pg_event(s_pg_n);
}

static void pg_over(const char *why)
{
	s_pg_end = why;
	pg_event(0);
}

static bool from_page(const char *a)
{
	char b[80];
	unsigned id = 0;

	if (same(a, "state")) {
		b[0] = '@';
		for (unsigned n = 0; n <= s_pg_n; n++) {
			pg_line(b + 1, n);
			MON_Line(b);
		}
		return true;
	}
	if (same(a, "stop")) {
		s_pg_stop = true;
		MON_Line("@taken");
		return true;
	}
	if (a[0] != 'r' || a[1] != 'u' || a[2] != 'n' || a[3] != ' ')
		return false;
	for (a += 4; *a >= '0' && *a <= '9' && id < 10000u; a++)
		id = id * 10u + (unsigned)(*a - '0');
	if (*a || !id || id > 9999u)
		return false;
	if (id == s_pg_id) {                 /* asked twice: its answer was lost. Never five calls more */
		MON_Line("@taken");
		return true;
	}
	if (s_run || s_waiting || s_owe || s_pg_want) {
		MON_Line("@busy");
		return true;
	}
	s_pg_id = (uint16_t)id;
	s_pg_n = 0;
	s_pg_end = 0;
	s_pg_name[0] = 0;
	memset(s_pg, 0, sizeof s_pg);
	s_pg_stop = false;
	s_pg_want = true;
	MON_Line("@taken");
	return true;
}

/* ------------------------------------------------------------------ the screen */
static void draw_reading(int row, const char *what, const Reading_t *r)
{
	char b[24], *o;
	uint8_t y = (uint8_t)(16 + 11 * (row + 1));

	Print(row, what, COLOR_INFO);
	ST7735S_FillRect(0, y, LCD_WIDTH, 22, COLOR_BG);   /* the large digits reach between the text rows */
	if (!r->ok) {
		UI_PrintString("---", 4, (uint8_t)(y + 2u), COLOR_DIM, COLOR_BG, 2);
		return;
	}
	if (!r->level) {                     /* 0 dBm or more: past what a packet can say, and what the receiver can be trusted with */
		UI_PrintString("TOO STRONG", 4, (uint8_t)(y + 2u), COLOR_WARN, COLOR_BG, 2);
		return;
	}
	PutInt(b, -(int)r->level);
	UI_PrintString(b, 4, (uint8_t)(y + 2u), COLOR_ACCENT, COLOR_BG, 2);
	PutInt(Put(b, "DBM  S"), s_units(r->level));
	UI_PrintString(b, 60, y, COLOR_TEXT, COLOR_BG, 1);
	if (r->noise == UNKNOWN)
		Put(b, "SNR ?");
	else {
		o = PutInt(b, r->noise > r->level ? r->noise - r->level : 0);
		Put(o, " DB SNR");
	}
	UI_PrintString(b, 60, (uint8_t)(y + 11u), COLOR_TEXT, COLOR_BG, 1);
}

/* v in w places, from the right */
static char *right(char *o, const char *v, unsigned w)
{
	unsigned n = 0;

	while (v[n])
		n++;
	while (w-- > n)
		*o++ = ' ';
	return Put(o, v);
}

static void ab_row(int row, const char *what, unsigned kind)
{
	char b[32], v[12], *o = Put(b, what), *p;

	for (unsigned i = 0; i < 2u; i++) {
		const Side_t *a = &s_ab[i];

		if (i)
			*o++ = ' ';
		p = Put(v, "---");
		if (kind == 2u && a->sent) {
			p = PutInt(v, a->back);
			*p++ = '/';
			p = PutInt(p, a->sent);
		} else if (kind < 2u && a->back)
			p = PutInt(v, -(int)(((kind ? a->we : a->they) + a->back / 2u) / a->back));
		*p = 0;
		o = right(o, v, 5);
	}
	Print(row, b, COLOR_TEXT);
}

/* the result line: how much better, never whether it matters */
static void verdict(char *b)
{
	const Side_t *a = &s_ab[0], *c = &s_ab[1];
	int num, den, db;
	char *o;

	if (!a->sent || !c->sent)
		Put(b, a->sent ? "NOW PRESS 2 FOR B" : c->sent ? "NOW PRESS 1 FOR A" : "PRESS 1 FOR A");
	else if (!a->back || !c->back)
		Put(b, a->back ? "ONLY A CAME BACK" : c->back ? "ONLY B CAME BACK" : "NEITHER CAME BACK");
	else if (a->strong || c->strong)
		Put(b, "TOO STRONG: MOVE AWAY");
	else {                               /* the mean of both directions, A's lead over B */
		num = (int)(c->they + c->we) * a->back - (int)(a->they + a->we) * c->back;
		den = 2 * a->back * c->back;
		db = ((num < 0 ? -num : num) + den / 2) / den;
		if (!db)
			Put(b, "0 DB DIFFERENCE");
		else {
			o = PutInt(Put(b, num > 0 ? "A BETTER BY " : "B BETTER BY "), db);
			Put(o, " DB");
		}
	}
}

static void draw_results(bool full)
{
	char b[32];
	unsigned ma = (unsigned)(s_ab[0].sent - s_ab[0].back) * s_ab[1].sent, mb = (unsigned)(s_ab[1].sent - s_ab[1].back) * s_ab[0].sent;

	if (full)
		Clear("A/B RESULT", "");
	Print(0, s_say, s_say_color);
	Print(1, "              A     B", COLOR_INFO);
	ab_row(2, "THEY HEARD", 0);
	ab_row(3, "YOU HEARD ", 1);
	ab_row(4, "CAME BACK ", 2);
	Print(6, ma > mb ? "A MISSED MORE CALLS" : mb > ma ? "B MISSED MORE CALLS" : "", COLOR_WARN);
	verdict(b);
	Print(7, b, COLOR_ACCENT);
	Print(9, "1 RUN A 2 RUN B 0 CLR", COLOR_DIM);
}

static void draw(bool full)
{
	char b[32], *o;

	full |= s_full;
	s_full = false;
	if (s_results) {
		draw_results(full);
		return;
	}
	if (full)
		Clear("MARCO POLO", "");
	APPS_FormatMhz(b, gVfo.freq);
	for (o = b; *o; o++)
		;
	o = Put(o, gVfo.power == POWER_LOW ? " LO " : " HI ");
	for (unsigned i = 0; i < 10u && gRadioName[i]; i++)   /* 10: what the line has room for */
		*o++ = gRadioName[i];
	*o = 0;
	Print(0, b, COLOR_DIM);
	Print(1, s_say, s_say_color);
	draw_reading(2, "THEY HEARD YOU", &s_they);
	draw_reading(5, "YOU HEARD THEM", &s_we);
	o = PutInt(Put(b, "CAME BACK "), s_back);
	PutInt(Put(o, " OF "), s_sent);
	Print(8, b, COLOR_TEXT);
	if (s_run) {
		o = PutInt(Put(b, s_run == 1u ? "RUN A " : s_run == 2u ? "RUN B " : "TEST "), (int)(RUN_CALLS - s_left));
		Put(PutInt(Put(o, " OF "), (int)RUN_CALLS), " KEY=STOP");
		Print(9, b, COLOR_INFO);
	} else
		Print(9, "MENU 1:A 2:B 3:RESULT", COLOR_DIM);
}

/* ------------------------------------------------------------------ the game */
static void ready(void)
{
	const char *why = refusal();

	if (why)
		say(why, COLOR_WARN);
	else
		say("READY: PRESS MENU", COLOR_TEXT);
}

static void page(bool results)
{
	s_results = results;
	s_full = s_redraw = true;
}

typedef enum { SENT, BUSY, REFUSED } Call_t;

static Call_t call(void)
{
	const char *why;
	Pkt_t k;

	if (s_waiting || s_owe)              /* one thing at a time */
		return BUSY;
	if ((why = refusal()) != 0) {
		say(why, COLOR_WARN);
		return REFUSED;
	}
	if (s_rx_on || busy_air()) {         /* not counted: nothing was sent */
		say("CHANNEL IS BUSY", COLOR_WARN);
		return BUSY;
	}
	memset(&k, 0, sizeof k);
	k.what = MARCO;
	k.num = ++s_num;
	take_call(k.from, (const uint8_t *)gRadioName);
	Put(s_me, k.from);
	s_they.ok = s_we.ok = false;         /* an old reading never stands beside a new call */
	say("MARCO...", COLOR_TX);
	draw(false);                         /* sending takes a second and nothing is drawn meanwhile */
	if ((why = transmit(&k)) != 0) {
		say(why, COLOR_WARN);
		return REFUSED;
	}
	if (s_sent >= COUNT_MAX)
		s_sent = s_back = 0;
	s_sent++;
	s_waiting = true;
	s_wait_ms = WAIT_MS;
	s_for = s_run;
	if (s_for == RUN_PAGE) {
		s_pg_n++;
		pg_call(C_SENT);
	} else if (s_for) {
		s_ab[s_for - 1u].sent++;
		s_dirty = true;
	}
	say("LISTENING...", COLOR_TEXT);
	return SENT;
}

/* a call talked over, or left: neither an answer nor a miss */
static void call_void(void)
{
	if (!s_waiting)
		return;
	s_waiting = false;
	s_sent--;
	if (s_for == RUN_PAGE)
		pg_call(C_VOID);
	else if (s_for)
		s_ab[s_for - 1u].sent--;
}

/* ------------------------------------------------------------------ the A/B test */
static const StorageFeature_t *store(void)
{
	return (const StorageFeature_t *)SYS_Feature(SYS_FEATURE_STORE, 1);
}

static bool save(void)
{
	const StorageFeature_t *f = store();

	return f && f->save(AB_KEY, s_ab, sizeof s_ab) == sizeof s_ab;
}

static void ab_load(void)
{
	const StorageFeature_t *f = store();

	if (s_dirty)                         /* not saved yet: what is here is newer */
		return;
	if (f && f->load(AB_KEY, s_ab, sizeof s_ab) == sizeof s_ab) {
		const Side_t *a = s_ab;

		if (a[0].back <= a[0].sent && a[1].back <= a[1].sent && a[0].sent <= AB_MAX && a[1].sent <= AB_MAX)
			return;
	}
	memset(s_ab, 0, sizeof s_ab);
}

static void save_soon(const char *done)
{
	s_done = done;
	s_save_ms = 0;
	s_save_n = SAVE_TRIES;
}

static void save_step(void)
{
	bool ok;

	if (!s_save_n)
		return;
	if (s_save_ms > APP_TICK_MS) {
		s_save_ms = (uint16_t)(s_save_ms - APP_TICK_MS);
		return;
	}
	s_save_ms = SAVE_MS;
	ok = save();
	if (!ok && --s_save_n)
		return;
	s_save_n = 0;
	s_dirty = !ok;
	if (s_done)
		say_call(s_done, ok ? "SAVED" : "NOT SAVED", ok ? COLOR_RX : COLOR_WARN);
	else if (!ok)
		say("CLEAR NOT SAVED", COLOR_WARN);
}

static void run_start(uint8_t side)
{
	if (s_waiting || s_owe)
		return;
	if (s_ab[side - 1u].sent + RUN_CALLS > AB_MAX) {
		say(side == 1u ? "A IS FULL: 0 CLEARS" : "B IS FULL: 0 CLEARS", COLOR_WARN);
		return;
	}
	page(false);
	s_run = side;
	s_left = RUN_CALLS;
	s_gap_ms = 0;
	s_busy_n = 0;
	s_save_n = 0;                        /* one that is not done yet goes with this run's */
}

static void pg_start(void)               /* from tick(): a run the page asked for */
{
	if (!s_pg_want || s_waiting || s_owe || s_run)
		return;
	s_pg_want = false;
	if (s_pg_stop) {
		s_pg_stop = false;
		pg_over("STOPPED");
		return;
	}
	page(false);
	s_run = RUN_PAGE;
	s_left = RUN_CALLS;
	s_gap_ms = 0;
	s_busy_n = 0;
}

static void run_end(bool shown)          /* shown: the status line has the reason */
{
	if (s_run == RUN_PAGE) {
		if (!shown)
			say(s_busy_n == 255u ? "TEST STOPPED" : "TEST DONE", COLOR_RX);
		s_run = 0;
		pg_over(shown ? s_say : s_busy_n == 255u ? "STOPPED" : "DONE");
		return;
	}
	if (!shown) {
		Put(Put(s_done_buf, s_run == 1u ? "A" : "B"), s_busy_n == 255u ? " STOP: " : " DONE: ");
		say_call(s_done_buf, "SAVING", COLOR_INFO);
		page(true);
	}
	s_run = 0;
	s_redraw = true;
	if (s_dirty)
		save_soon(shown ? 0 : s_done_buf);
	else if (!shown)
		say("STOPPED", COLOR_WARN);
}

static void run_stop(void)               /* the call under way still gets its answer */
{
	s_left = 0;
	s_busy_n = 255u;
}

static void run_step(void)
{
	pg_start();
	if (!s_run)
		return;
	if (!s_left) {
		run_end(false);
		return;
	}
	if (s_gap_ms > APP_TICK_MS) {
		s_gap_ms = (uint16_t)(s_gap_ms - APP_TICK_MS);
		return;
	}
	s_left--;                            /* before the call: the screen counts it */
	switch (call()) {
	case SENT:
		s_busy_n = 0;
		s_gap_ms = GAP_MS;
		break;
	case BUSY:
		s_left++;
		s_gap_ms = BUSY_MS;
		if (++s_busy_n >= BUSY_TRIES)
			run_end(true);
		break;
	default:
		run_end(true);
	}
}

static void got(const Pkt_t *k, uint8_t level)
{
	if (k->what == POLO) {
		if (!s_waiting || k->num != s_num || !same(k->to, s_me))
			return;                      /* late, or somebody else's */
		s_waiting = false;
		s_back++;
		s_they.ok = s_we.ok = true;
		s_they.level = k->level;
		s_they.noise = k->noise;
		s_we.level = level;
		s_we.noise = noise_now();
		if (s_for == RUN_PAGE && s_pg_n) {
			PageCall_t *c = &s_pg[s_pg_n - 1u];

			c->they = k->level;
			c->they_noise = k->noise;
			c->we = level;
			c->we_noise = s_we.noise;
			Put(s_pg_name, k->from);
			pg_call(C_BACK);
		} else if (s_for) {
			Side_t *a = &s_ab[s_for - 1u];

			a->back++;
			a->they += k->level;
			a->we += level;
			a->strong = (uint16_t)(a->strong + (!k->level || !level));
		}
		say_call("POLO! ", k->from, COLOR_RX);
		RADIO_Beep(1800, 150);
		return;
	}
	if (!s_waiting) {                    /* with a call of ours under way the readings are for its POLO */
		s_they.ok = false;
		s_we.ok = true;
		s_we.level = level;
		s_we.noise = noise_now();
	}
	memset(&s_reply, 0, sizeof s_reply);
	s_reply.what = POLO;
	s_reply.num = k->num;
	s_reply.level = level;
	s_reply.noise = noise_now();
	Put(s_reply.to, k->from);
	s_owe = true;
	s_owe_ms = (uint16_t)(REPLY_MS + (unsigned)Random((int)REPLY_RND + 1));
	s_hold_ms = 0;
	say_call("MARCO: ", k->from, COLOR_INFO);
}

static void answer(void)
{
	const char *why;

	s_owe = false;
	take_call(s_reply.from, (const uint8_t *)gRadioName);
	why = transmit(&s_reply);
	if (why)
		say(why, COLOR_WARN);
	else
		say_call("ANSWERED ", s_reply.to, COLOR_RX);
}

static void run(void)
{
	Pkt_t k;

	if (s_pg_stop && s_run == RUN_PAGE) {
		s_pg_stop = false;
		if (s_busy_n != 255u)
			run_stop();
	} else if (s_pg_stop && !s_pg_want)
		s_pg_stop = false;               /* nothing of the page's to stop */
	if (RADIO_State() == RADIO_TX) {     /* PTT: voice */
		call_void();
		if (s_run)
			run_stop();
		return;
	}
	if (rx_poll() && unseal((const uint8_t *)s_rx, &k))
		got(&k, minus_dbm((s_lev_sum + s_lev_n / 2u) / s_lev_n));
	if (s_rx_on)
		return;
	background();
	if (s_owe) {
		if (s_owe_ms > APP_TICK_MS)
			s_owe_ms = (uint16_t)(s_owe_ms - APP_TICK_MS);
		else if (busy_air() && s_hold_ms < HOLD_MS) {
			s_hold_ms = (uint16_t)(s_hold_ms + QUIET_MS);
			s_owe_ms = QUIET_MS;
		} else
			answer();
		return;
	}
	if (!s_waiting) {
		run_step();
		save_step();
		return;
	}
	if (s_wait_ms > APP_TICK_MS)
		s_wait_ms = (uint16_t)(s_wait_ms - APP_TICK_MS);
	else {
		s_waiting = false;
		if (s_for == RUN_PAGE)
			pg_call(C_MISSED);
		say("NO ANSWER", COLOR_WARN);
		RADIO_Beep(500, 250);
	}
}

/* The squelch opens only on CTCSS 254.1 Hz, which the packets don't carry: the speaker stays quiet while the modem listens.
 * The side's own tone comes back when the app is left. */
#define SILENT 2541u
static uint16_t s_rx_tone;
static bool     s_held;

static void enter(void)
{
	APP_OwnSide();
	if (!s_held) {
		s_rx_tone = gVfo.rx_tone;
		s_held = true;
		APP_HoldSaves(true);
	}
	gVfo.rx_tone = SILENT;
	RADIO_Apply();
	s_num = (uint8_t)Random(256);
	s_waiting = s_owe = false;
	s_floor = s_up_ms = s_over_ms = s_low_ms = 0;
	s_noise_n = 0;
	s_settle_ms = SETTLE_MS;
	s_tuned = 0;
	rx_arm();
	s_run = 0;
	gMonApp = from_page;
	s_results = false;
	ab_load();
	ready();
	if (!refusal() && !s_ab[0].sent != !s_ab[1].sent)     /* back from changing the antenna */
		say(s_ab[0].sent ? "A SAVED: 2 RUNS B" : "B SAVED: 1 RUNS A", COLOR_TEXT);
}

static void leave(void)
{
	call_void();
	if (s_run == RUN_PAGE || s_pg_want)
		pg_over("APP CLOSED");
	s_pg_want = s_pg_stop = false;
	gMonApp = 0;
	s_owe = false;
	s_run = s_save_n = 0;
	if (s_dirty)
		s_dirty = !save();
	modem_off();
	APP_OwnSide();
	if (s_held) {
		gVfo.rx_tone = s_rx_tone;
		s_held = false;
		APP_HoldSaves(false);
	}
	RADIO_Apply();
}

static AppsResult_t key(KEY_Code_t k)
{
	if (s_run && s_busy_n != 255u) {     /* any key stops a run, EXIT too: a second EXIT leaves */
		run_stop();
		return APPS_STAY;
	}
	if (k == KEY_ACT_EXIT)
		return APPS_EXIT;
	if (s_run)
		return APPS_STAY;
	if (k == KEY_ACT_MENU) {
		if (s_results)
			page(false);
		(void)call();
	} else if (k == KEY_1 || k == KEY_2)
		run_start(k == KEY_1 ? 1u : 2u);
	else if (k == KEY_3)
		page(!s_results);
	else if (k == KEY_0 && !s_waiting && !s_owe) {
		s_sent = s_back = 0;
		s_they.ok = s_we.ok = false;
		ready();
		if (s_dirty || s_ab[0].sent || s_ab[1].sent) {
			memset(s_ab, 0, sizeof s_ab);
			s_dirty = true;
			save_soon(0);
		}
	}
	return APPS_STAY;
}

static AppsResult_t tick(bool full)
{
	run();
	if (full || s_redraw) {
		s_redraw = false;
		draw(full);
	}
	return APPS_STAY;
}

/* The receiver is this app's: dual watch waits, and it stays on (and is answered from) while the screen sleeps. */
static bool own_rx(void) { return true; }

USER_APP_FULL("MARCO POLO", enter, key, tick, leave, false, true,
	"MENU  SEND A MARCO\n1 2  TEST ANTENNA A B\n3  A/B RESULT\n0  CLEAR ALL\nPTT  TALK\nEXIT  LEAVE\n"
	"BOTH RADIOS NEED THE\nAPP OPEN AND THE SAME\nFREQUENCY AND POWER\nSNR: DB OVER NOISE", own_rx);
