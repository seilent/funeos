// SPDX-License-Identifier: GPL-2.0
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "aic_period.h"
#include "aic_pos.h"
#include "aic_drain.h"

static int rows, failed, cases, mutants, red, dfailed;

static void row(uint32_t period, uint32_t rate, uint32_t fb)
{
	uint64_t exact = (uint64_t)period * 1000000000ull / ((uint64_t)rate * fb);
	uint64_t want = exact > UINT32_MAX ? 0 : exact < 1000000 ? 1000000 : exact;
	uint64_t got = aic_period_interval_ns(period, rate, fb);
	const char *today = exact < 1000000 || exact > UINT32_MAX ? "refused" : "same";

	rows++;
	if (got != want || aic_period_raw_ns(period, rate, fb) != exact) {
		failed++;
		printf("period_test: FAIL period %u rate %u bytes %u: %llu ns, want %llu ns (exact %llu, today %s)\n",
		       period, rate, fb, (unsigned long long)got, (unsigned long long)want, (unsigned long long)exact,
		       today);
		return;
	}
	printf("period_test: period %5u rate %6u bytes %u: exact %10llu ns, interval %10llu ns, today %s\n", period,
	       rate, fb, (unsigned long long)exact, (unsigned long long)got, today);
}

static struct {
	int level, cnt, acc, late_us, late_every, dead;
	bool tdms, erpl, chan, cand1, cand3, full0, tfs_gated, force, v1, clk;
	long long late_at;
	u64 now;
	u32 dtc;
	int at_submit, at_tdms, at_disable, reports, skips, notes;
	char log[512];
} m;

static struct aic_tr_ring ring;
static struct aic_dr_run run;
static const struct aic_dr_cb cb;

static void m_log(const char *t)
{
	size_t n = strlen(m.log);

	snprintf(m.log + n, sizeof(m.log) - n, "%s%s", n ? " " : "", t);
}

static void m_dma(void)
{
	while (m.tdms && m.level <= 33 && (m.chan || m.cand1)) {
		m.level = m.level + 32 > 64 ? 64 : m.level + 32;
		m.dtc++;
	}
}

static void m_land(void)
{
	if (m.late_at >= 0 && m.late_at <= (long long)m.now) {
		m.late_at = -1;
		if (m.level < 64)
			m.level++;
	}
}

static void m_tick(u64 dt)
{
	while (dt--) {
		m.now++;
		if (m.cnt && m.erpl && (!m.v1 || m.clk) && ++m.acc >= 5) {
			m.acc = 0;
			if (m.level)
				m.level--;
		}
		m_land();
		m_dma();
	}
}

static void cb_terminate(void)
{
	m_log("term");
	m.chan = false;
	if (m.tdms && m.level <= 33) {
		m.level = m.level + 32 > 64 ? 64 : m.level + 32;
		m.dtc++;
	}
	m_tick(1);
}

static void cb_tdms(bool on)
{
	m_log(on ? "tdms1" : "tdms0");
	m.tdms = on;
	if (on)
		m.at_tdms = m.level;
	m_dma();
	m_tick(1);
}

static void cb_erpl(bool on)
{
	m_log(on ? "erpl1" : "erpl0");
	m.erpl = on;
	m_tick(1);
}

static void cb_enb(bool on)
{
	m_log(on ? "enb1" : "enb0");
	if (on)
		m.cnt++;
	else if (m.cnt)
		m.cnt--;
	if (!on)
		m.at_disable = m.level;
	m_tick(1);
}

static void cb_slave_stop(void)
{
	m_log("slave");
	m.clk = false;
}

static void cb_flush(void)
{
	m_log("flush");
	if (m.v1 && !m.clk) {
	} else if (m.dead) {
		if (m.dead > 0)
			m.dead--;
	} else if (!(m.cand3 && m.tdms)) {
		m.level = 0;
	}
	if (m.late_us >= 0) {
		m.late_at = m.now + m.late_us;
		m.late_us = -1;
	} else if (m.late_every >= 0) {
		m.late_at = m.now + m.late_every;
	}
	m_land();
	m_dma();
	m_tick(1);
}

static u32 cb_aicsr(void)
{
	u32 tfl = m.level == 64 ? (m.full0 ? 0 : 63) : (u32)m.level;
	u32 v = tfl << 8 | (!m.tfs_gated && m.level <= 33 ? AIC_DR_TFS : 0);

	m_tick(1);
	return v;
}

static u32 cb_aicfr(void)
{
	m_tick(1);
	return m.cnt ? 1 : 0;
}

static u32 cb_dtc(void)
{
	m_tick(1);
	return m.dtc;
}

static void cb_udelay(u32 us)
{
	char t[16];

	if (us >= 100) {
		snprintf(t, sizeof(t), "ud%u", us);
		m_log(t);
	}
	m_tick(us);
}

static void cb_usleep(u32 min, u32 max)
{
	m_log("sleep");
	m_tick((min + max) / 2);
}

static u64 cb_clock(void)
{
	return m.now;
}

static void cb_lock(void)
{
	m_log("lock");
}

static void cb_unlock(void)
{
	m_log("unlock");
}

static void cb_timer_stop(void)
{
	m_log("timer");
}

static void cb_timer_start(void)
{
	m_log("tstart");
}

static int cb_submit(void)
{
	m_log("submit");
	m.at_submit = m.level;
	m.chan = true;
	m_dma();
	return 0;
}

static void cb_resumed(void)
{
	m_log("resumed");
}

static void cb_stopped(bool report)
{
	m_log(report ? "report" : "skip");
	if (report)
		m.reports++;
	else
		m.skips++;
	aic_dr_mark(&cb, &run, AIC_TP_REPORT, report, 0, 0);
	aic_dr_mark(&cb, &run, AIC_TP_BASE, report, 0, 0);
}

static bool cb_forced(void)
{
	bool f = m.force;

	m.force = false;
	return f;
}

static void cb_note(int what, u32 sr, u64 us)
{
	(void)sr;
	(void)us;
	m.notes |= 1 << what;
}

static const struct aic_dr_cb cb = {
	.terminate = cb_terminate,
	.tdms = cb_tdms,
	.erpl = cb_erpl,
	.enb = cb_enb,
	.slave_stop = cb_slave_stop,
	.flush = cb_flush,
	.aicsr = cb_aicsr,
	.aicfr = cb_aicfr,
	.dtc = cb_dtc,
	.delay = cb_udelay,
	.sleep = cb_usleep,
	.clock = cb_clock,
	.lock = cb_lock,
	.unlock = cb_unlock,
	.timer_stop = cb_timer_stop,
	.timer_start = cb_timer_start,
	.submit = cb_submit,
	.resumed = cb_resumed,
	.stopped = cb_stopped,
	.forced = cb_forced,
	.note = cb_note,
};

static void m_reset(void)
{
	memset(&m, 0, sizeof(m));
	memset(&ring, 0, sizeof(ring));
	memset(&run, 0, sizeof(run));
	m.late_us = -1;
	m.late_every = -1;
	m.late_at = -1;
	m.at_submit = m.at_tdms = m.at_disable = -1;
	m.now = 1000;
}

static void m_state(int level, bool chan, bool tdms, bool erpl, int cnt)
{
	m.level = level;
	m.chan = chan;
	m.tdms = tdms;
	m.erpl = erpl;
	m.cnt = cnt;
	m.log[0] = 0;
}

static void m_linger(void)
{
	m_state(33, true, true, true, 1);
}

static void m_play(void)
{
	m_state(40, true, true, true, 1);
}

static void t_open(int kind, const struct aic_dr_guards *g, bool trace)
{
	run.g = g;
	run.settle = AIC_SETTLE_US;
	run.rec = trace ? aic_tr_claim(&ring, kind, g->erpl_stop ? 2 : g->settle) : NULL;
	run.t0 = m.now;
}

static void t_close(void)
{
	if (run.rec)
		aic_tr_close(run.rec);
	run.rec = NULL;
}

static bool t_start(const struct aic_dr_guards *g, bool reset)
{
	bool ok;

	t_open(AIC_TR_START, g, true);
	ok = aic_dr_resume(&cb, &run);
	if (!ok) {
		if (reset && run.rec)
			run.rec->n = 0;
		aic_dr_stop(&cb, &run, true);
		m_state(0, true, true, true, m.cnt + 1);
		aic_dr_mark(&cb, &run, AIC_TP_START, 0, 0, 0);
	}
	t_close();
	return ok;
}

static u32 today_poll(void)
{
	u64 t0 = m.now;
	u32 sr;

	while (AIC_DR_TFL(sr = cb_aicsr()) && m.now - t0 < AIC_DRAIN_US)
		cb_usleep(1000, 1200);
	return sr;
}

static u32 today_resume(void)
{
	u32 sr;

	cb_terminate();
	cb_lock();
	cb_erpl(false);
	cb_flush();
	cb_unlock();
	sr = today_poll();
	if (AIC_DR_TFL(sr))
		return sr;
	cb_submit();
	cb_lock();
	cb_tdms(true);
	cb_erpl(true);
	cb_timer_start();
	cb_resumed();
	cb_unlock();
	return sr;
}

static u32 today_stop(void)
{
	u32 sr;

	cb_slave_stop();
	cb_timer_stop();
	cb_udelay(1000);
	cb_terminate();
	cb_lock();
	cb_enb(false);
	cb_tdms(false);
	cb_flush();
	sr = today_poll();
	cb_erpl(false);
	cb_stopped(true);
	cb_unlock();
	return sr;
}

static int today_vendor_stop(int cap)
{
	int n = 0;

	cb_lock();
	cb_enb(false);
	cb_tdms(false);
	cb_flush();
	while (AIC_DR_TFL(cb_aicsr()) && n <= cap) {
		cb_udelay(1000);
		n++;
	}
	cb_erpl(false);
	cb_stopped(true);
	cb_unlock();
	return n;
}

static void expect(const char *name, bool got, bool want)
{
	if (want)
		cases++;
	else
		mutants++;
	if (got != want) {
		dfailed++;
		printf("period_test: FAIL %s %s\n", want ? "drain" : "mutant passes:", name);
		return;
	}
	if (!want)
		red++;
	printf("period_test: %s %s\n", want ? "drain ok" : "mutant red", name);
}

static bool resume_empty(const struct aic_dr_guards *g, bool cand1, bool cand3)
{
	bool ok;

	m_reset();
	m_linger();
	m.cand1 = cand1;
	m.cand3 = cand3;
	t_open(AIC_TR_START, g, true);
	ok = aic_dr_resume(&cb, &run);
	t_close();
	return ok && m.at_tdms == 0 && !(m.notes & 1 << AIC_DR_TIMEOUT);
}

static int resume_stale(const struct aic_dr_guards *g, int late, u32 settle)
{
	m_reset();
	m_linger();
	m.late_us = late;
	t_open(AIC_TR_START, g, true);
	run.settle = settle;
	if (!aic_dr_resume(&cb, &run))
		return -1;
	t_close();
	return g->tdms_first ? m.at_tdms : m.at_submit;
}

static bool resume_stuck(const struct aic_dr_guards *g, bool full0, u64 *took)
{
	u64 t0;
	bool ok;

	m_reset();
	m_linger();
	m.dead = -1;
	m.full0 = full0;
	t0 = m.now;
	t_open(AIC_TR_START, g, false);
	ok = aic_dr_resume(&cb, &run);
	*took = m.now - t0;
	return ok;
}

static bool stop_late(const struct aic_dr_guards *g)
{
	m_reset();
	m_play();
	m.late_us = 0;
	t_open(AIC_TR_STOP, g, true);
	aic_dr_stop(&cb, &run, false);
	t_close();
	return m.at_disable == 0 && m.level == 0 && !(m.notes & 1 << AIC_DR_STOP_FULL);
}

static bool fallback_skips(const struct aic_dr_guards *g)
{
	m_reset();
	m_linger();
	m.dead = -1;
	t_start(g, false);
	return m.skips == 1 && m.reports == 0;
}

static bool dead_flushes(const struct aic_dr_guards *g)
{
	m_reset();
	m_linger();
	m.dead = 2;
	t_open(AIC_TR_START, g, false);
	return aic_dr_resume(&cb, &run) && m.at_tdms == 0;
}

static const char *log_of(const struct aic_dr_guards *g, int what)
{
	m_reset();
	if (what == 1 || what == 4)
		m_play();
	else if (what == 2)
		m_state(64, false, g->tdms_first ? false : true, false, 1);
	else if (what == 3)
		m_state(0, false, false, false, 0);
	else
		m_linger();
	t_open(AIC_TR_START, g, false);
	if (!what)
		aic_dr_resume(&cb, &run);
	else if (what == 1)
		aic_dr_stop(&cb, &run, false);
	else if (what == 2)
		aic_dr_stop(&cb, &run, true);
	else if (what == 3)
		aic_dr_inv_start(&cb, &run);
	else
		aic_dr_inv_stop(&cb, &run);
	return m.log;
}

static bool log_is(const struct aic_dr_guards *g, int what, const char *want)
{
	const char *got = log_of(g, what);

	if (strcmp(got, want))
		printf("period_test: log \"%s\", want \"%s\"\n", got, want);
	return !strcmp(got, want);
}

static bool today_is_order0(int what)
{
	char want[512];

	m_reset();
	if (what)
		m_play();
	else
		m_linger();
	if (what)
		today_stop();
	else
		today_resume();
	snprintf(want, sizeof(want), "%s", m.log);
	return log_is(&aic_dr_order[0], what, want);
}

static int count_pt(const struct aic_tr_rec *rec, int pt, int *first)
{
	int i, n = 0;

	*first = -1;
	for (i = 0; i < rec->n; i++)
		if (rec->e[i].pt == pt && !n++)
			*first = i;
	return n;
}

static bool one_record(bool reset)
{
	const struct aic_tr_rec *rec = &ring.rec[0];
	int term, done, i, second = -1;

	m_reset();
	m_linger();
	m.dead = -1;
	t_start(&aic_dr_order[1], reset);
	if (ring.seq != 1 || rec->state != AIC_TR_CLOSED || !rec->n)
		return false;
	for (i = 1; i < rec->n; i++)
		if (rec->e[i].pt == AIC_TP_TERM0 && second < 0)
			second = i;
	return count_pt(rec, AIC_TP_TERM0, &term) == 2 && term == 0 && count_pt(rec, AIC_TP_DONE, &done) >= 1 &&
	       done < second && rec->e[rec->n - 1].pt == AIC_TP_START;
}

static bool two_records(void)
{
	m_reset();
	m_play();
	t_open(AIC_TR_STOP, &aic_dr_order[1], true);
	aic_dr_stop(&cb, &run, false);
	t_close();
	m_state(0, true, true, true, 1);
	t_open(AIC_TR_START, &aic_dr_order[1], true);
	aic_dr_mark(&cb, &run, AIC_TP_START, 0, 0, 0);
	t_close();
	return ring.seq == 2 && ring.rec[0].seq == 1 && ring.rec[1].seq == 2 && ring.rec[0].kind == AIC_TR_STOP &&
	       ring.rec[1].kind == AIC_TR_START && ring.rec[1].n == 1;
}

static bool worst_fits(int order)
{
	const struct aic_tr_rec *rec = &ring.rec[0];

	m_reset();
	m_linger();
	if (order) {
		m.tfs_gated = true;
		m.late_every = 3;
	} else {
		m.dead = -1;
	}
	t_start(&aic_dr_order[order], false);
	printf("period_test: worst record on order %d: %u entries, %u over\n", order, rec->n, rec->over);
	return rec->n <= AIC_TR_ENTS && !rec->over && rec->e[rec->n - 1].pt == AIC_TP_START;
}

static bool overflow_counts(void)
{
	struct aic_tr_rec *rec;
	int i;

	m_reset();
	rec = aic_tr_claim(&ring, AIC_TR_START, 1);
	for (i = 0; i < 140; i++)
		aic_tr_add(rec, i, AIC_TP_READ, 0, i, i);
	return rec->n == AIC_TR_ENTS && rec->over == 12;
}

static bool lines_parse(const struct aic_tr_rec *rec, u32 *seq, u32 *drops)
{
	char line[AIC_TR_LINE];
	unsigned int i, s, idx, cnt, n = aic_tr_lines(rec);

	for (i = 0; i < n; i++) {
		aic_tr_line(rec, i, line, sizeof(line));
		if (sscanf(line, "tr %u %u/%u", &s, &idx, &cnt) != 3 || s != rec->seq || idx != i || cnt != n)
			return false;
		if (!i && sscanf(strstr(line, "drops"), "drops %u", drops) != 1)
			return false;
	}
	*seq = rec->seq;
	return true;
}

static bool drop_shows(void)
{
	struct aic_tr_rec *rec;
	u32 seqs[16], drops[16], k = 0, i;

	m_reset();
	for (i = 0; i < AIC_TR_RECS; i++) {
		rec = aic_tr_claim(&ring, AIC_TR_STOP, 1);
		aic_tr_add(rec, i, AIC_TP_READ, 0, i, i);
		if (i == 3)
			for (k = 0; k < 13; k++)
				aic_tr_add(rec, k, AIC_TP_READ, 0, k, k);
		aic_tr_close(rec);
	}
	if (aic_tr_claim(&ring, AIC_TR_START, 1) || ring.drops != 1)
		return false;
	for (k = 0; (rec = aic_tr_next(&ring)); k++) {
		if (!lines_parse(rec, &seqs[k], &drops[k]))
			return false;
		aic_tr_free(rec);
	}
	rec = aic_tr_claim(&ring, AIC_TR_START, 1);
	aic_tr_close(rec);
	rec = aic_tr_next(&ring);
	if (!rec || !lines_parse(rec, &seqs[k], &drops[k]))
		return false;
	for (i = 0; i < AIC_TR_RECS; i++)
		if (seqs[i] != i + 1 || drops[i])
			return false;
	return k == AIC_TR_RECS && seqs[k] == AIC_TR_RECS + 2 && drops[k] == 1 && aic_tr_lines(&ring.rec[3]) == 4;
}

static bool forced(int order)
{
	const struct aic_tr_rec *rec = &ring.rec[0];
	int at;

	m_reset();
	m_linger();
	m.force = true;
	if (t_start(&aic_dr_order[order], false))
		return false;
	if (count_pt(rec, AIC_TP_FORCED, &at) != 1 || rec->e[at].a < AIC_FORCED_US)
		return false;
	if (!(m.notes & 1 << AIC_DR_FORCED) || (m.notes & 1 << AIC_DR_TIMEOUT))
		return false;
	if (order ? m.skips != 1 || m.reports : m.reports != 1)
		return false;
	m_linger();
	return t_start(&aic_dr_order[order], false);
}

static bool v1_stop(const struct aic_dr_guards *g, bool clk, bool *noted, u64 *took)
{
	u64 t0;

	m_reset();
	m_play();
	m.v1 = true;
	m.clk = clk;
	t_open(AIC_TR_STOP, g, false);
	t0 = m.now;
	aic_dr_stop(&cb, &run, false);
	t_close();
	*noted = m.notes & (1 << AIC_DR_STOP_FULL);
	*took = m.now - t0;
	return !m.level && m.reports == 1;
}

static bool v1_stop_order(const struct aic_dr_guards *g)
{
	const char *f = NULL, *sl;
	bool noted;
	u64 took;
	bool drained = v1_stop(g, true, &noted, &took);

	sl = strstr(m.log, "slave");
	if (sl)
		f = strstr(m.log, "flush");
	return drained && !noted && f && f < sl;
}

static bool v1_stop_noclk(const struct aic_dr_guards *g)
{
	bool noted;
	u64 took;
	bool drained = v1_stop(g, false, &noted, &took);

	return !drained && noted && took >= AIC_DRAIN_US && m.reports == 1;
}

static void drain_cases(void)
{
	struct aic_dr_guards mut[4];
	u64 took;
	int o;

	expect("today's resume with a channel moving after the terminate ends at 63",
	       (m_reset(), m_linger(), m.cand1 = true, AIC_DR_TFL(today_resume()) == 63), true);
	expect("today's resume with a flush lost while TDMS is on ends at 63",
	       (m_reset(), m_linger(), m.cand3 = true, AIC_DR_TFL(today_resume()) == 63), true);
	expect("today's resume with a late entry carries it",
	       (m_reset(), m_linger(), m.late_us = 2, !AIC_DR_TFL(today_resume()) && m.at_submit == 1), true);
	expect("today's stop with a late entry ends at TFL 1",
	       (m_reset(), m_play(), m.late_us = 0, AIC_DR_TFL(today_stop()) == 1), true);
	expect("today's fallback stop on a full FIFO with ENB off ends empty",
	       (m_reset(), m_state(64, false, true, false, 1), !AIC_DR_TFL(today_stop()) && !m.level), true);
	expect("order 1 fallback stop on a full FIFO ends empty",
	       (m_reset(), m_state(64, false, false, false, 1), t_open(AIC_TR_START, &aic_dr_order[1], false),
		aic_dr_stop(&cb, &run, true), !m.level), true);
	expect("the V1 stop drains the FIFO before the slave stop, no line",
	       v1_stop_order(&aic_dr_order[AIC_DR_SLAVE]), true);
	expect("the V1 stop with the clock already stopped ends at the drain bound with one line",
	       v1_stop_noclk(&aic_dr_order[AIC_DR_SLAVE]), true);
	expect("today's invalid data stop with a late entry runs past 100 waits",
	       (m_reset(), m_play(), m.late_us = 0, today_vendor_stop(100) > 100), true);
	for (o = 1; o <= 2; o++) {
		printf("period_test: order %d\n", o);
		expect("resume ends empty", resume_empty(&aic_dr_order[o], false, false), true);
		expect("resume ends empty with a channel moving after the terminate",
		       resume_empty(&aic_dr_order[o], true, false), true);
		expect("resume ends empty with a flush lost while TDMS is on", resume_empty(&aic_dr_order[o], false, true),
		       true);
		expect("resume with a late entry has stale count 0", resume_stale(&aic_dr_order[o], 2, 20) == 0, true);
		expect("stop with a late entry is empty at aic_disable", stop_late(&aic_dr_order[o]), true);
		expect("a full FIFO reading TFL 0 is not taken for empty", !resume_stuck(&aic_dr_order[o], true, &took),
		       true);
		expect("a FIFO that never empties fails after 20 ms and one pass",
		       !resume_stuck(&aic_dr_order[o], false, &took) && took >= AIC_DRAIN_US &&
			       took <= AIC_DRAIN_US + 1300 + AIC_SETTLE_US,
		       true);
		expect("two dead flushes are recovered by the next pass", dead_flushes(&aic_dr_order[o]), true);
		expect("the fallback stop skips the drain wait and the report", fallback_skips(&aic_dr_order[o]), true);
		expect("the worst record fits", worst_fits(o), true);
		expect("forced fallback", forced(o), true);
	}
	expect("a late entry at 30 us is left by a 20 us settle", resume_stale(&aic_dr_order[1], 30, 20) == 1, true);
	expect("a late entry at 30 us is cleared by a 40 us settle", resume_stale(&aic_dr_order[1], 30, 40) == 0, true);
	expect("today's order 0 worst record fits", worst_fits(0), true);
	expect("order 0 forced fallback reports a period", forced(0), true);
	expect("resume order 1",
	       log_is(&aic_dr_order[1], 0, "term lock tdms0 erpl0 flush flush unlock submit lock tdms1 erpl1 tstart resumed unlock"),
	       true);
	expect("resume order 2",
	       log_is(&aic_dr_order[2], 0, "term lock tdms0 erpl0 flush flush unlock submit lock tdms1 erpl1 tstart resumed unlock"),
	       true);
	expect("stop order 1",
	       log_is(&aic_dr_order[1], 1, "timer ud1000 term lock tdms0 flush flush slave enb0 erpl0 report unlock"), true);
	expect("stop order 2",
	       log_is(&aic_dr_order[2], 1, "timer ud1000 term lock tdms0 erpl0 flush flush slave enb0 erpl0 report unlock"),
	       true);
	expect("fallback stop order 1",
	       log_is(&aic_dr_order[1], 2, "timer ud1000 term lock tdms0 flush slave enb0 erpl0 skip unlock"), true);
	expect("invalid data start order 1", log_is(&aic_dr_order[1], 3, "flush flush tdms1 erpl1 enb1"), true);
	expect("invalid data stop order 1",
	       log_is(&aic_dr_order[1], 4, "lock enb0 tdms0 flush flush erpl0 report unlock"), true);
	expect("invalid data stop with a late entry ends empty",
	       (m_reset(), m_play(), m.late_us = 0, t_open(AIC_TR_INV_STOP, &aic_dr_order[1], false),
		aic_dr_inv_stop(&cb, &run), !m.level && !(m.notes & 1 << AIC_DR_INV_STOP_FULL)), true);
	expect("master 0 takes today's path",
	       aic_dr_pick(aic_dr_order, 0, 1) == &aic_dr_order[0] && aic_dr_pick(aic_dr_order, 0, 2) == &aic_dr_order[0],
	       true);
	expect("drain_order 0 takes today's path", aic_dr_pick(aic_dr_order, 1, 0) == &aic_dr_order[0], true);
	expect("drain_order 1 and 2 on master 1 take the new order",
	       aic_dr_pick(aic_dr_order, 1, 1) == &aic_dr_order[1] && aic_dr_pick(aic_dr_order, 1, 2) == &aic_dr_order[2],
	       true);
	expect("today's resume is order 0", today_is_order0(0) &&
	       log_is(&aic_dr_order[0], 0, "term lock erpl0 flush unlock submit lock tdms1 erpl1 tstart resumed unlock"), true);
	expect("today's stop is order 0", today_is_order0(1) &&
	       log_is(&aic_dr_order[0], 1, "slave timer ud1000 term lock enb0 tdms0 flush erpl0 report unlock"), true);
	expect("parameter values refused",
	       aic_dr_param(AIC_PARAM_ORDER, 3, 0) == -EINVAL && aic_dr_param(AIC_PARAM_ORDER, -1, 0) == -EINVAL &&
		       aic_dr_param(AIC_PARAM_SETTLE, 0, 0) == -EINVAL &&
		       aic_dr_param(AIC_PARAM_SETTLE, AIC_SETTLE_MAX + 1, 0) == -EINVAL &&
		       aic_dr_param(AIC_PARAM_FORCE, 2, 0) == -EINVAL,
	       true);
	expect("parameter values taken",
	       !aic_dr_param(AIC_PARAM_ORDER, 0, 0) && !aic_dr_param(AIC_PARAM_ORDER, 2, 0) &&
		       !aic_dr_param(AIC_PARAM_SETTLE, 1, 0) && !aic_dr_param(AIC_PARAM_SETTLE, AIC_SETTLE_MAX, 0) &&
		       !aic_dr_param(AIC_PARAM_FORCE, 0, 1) && !aic_dr_param(AIC_PARAM_FORCE, 1, 1),
	       true);
	expect("drain_order and drain_settle_us refused while enabled",
	       aic_dr_param(AIC_PARAM_ORDER, 1, 1) == -EBUSY && aic_dr_param(AIC_PARAM_SETTLE, 20, 1) == -EBUSY, true);
	expect("a failed resume, its fallback stop and the cold start make one record", one_record(false), true);
	expect("a stop and a start make two records", two_records(), true);
	expect("a 140 entry sequence counts 12 overflows", overflow_counts(), true);
	expect("a dropped record shows as a gap", drop_shows(), true);

	memcpy(mut, aic_dr_order, sizeof(mut));
	mut[1].settle = false;
	expect("no settle and second flush: stale count 0", resume_stale(&mut[1], 2, 20) == 0, false);
	memcpy(mut, aic_dr_order, sizeof(mut));
	mut[1].tfs_exit = false;
	expect("no TFS exit: a full FIFO reading TFL 0 is not taken for empty", !resume_stuck(&mut[1], true, &took),
	       false);
	memcpy(mut, aic_dr_order, sizeof(mut));
	mut[1].tdms_first = false;
	expect("no TDMS off first: resume ends empty with a channel moving after the terminate",
	       resume_empty(&mut[1], true, false), false);
	expect("no TDMS off first: resume ends empty with a flush lost while TDMS is on",
	       resume_empty(&mut[1], false, true), false);
	memcpy(mut, aic_dr_order, sizeof(mut));
	mut[1].fallback = false;
	expect("no fallback flag: the fallback stop skips the report", fallback_skips(&mut[1]), false);
	memcpy(mut, aic_dr_order, sizeof(mut));
	mut[1].flush_pass = false;
	expect("no flush per pass: two dead flushes are recovered", dead_flushes(&mut[1]), false);
	memcpy(mut, aic_dr_order, sizeof(mut));
	mut[AIC_DR_SLAVE].tdms_first = false;
	expect("clock first: the V1 slave stop before the drain leaves the FIFO full", v1_stop_order(&mut[AIC_DR_SLAVE]),
	       false);
	memcpy(mut, aic_dr_order, sizeof(mut));
	mut[1].master = false;
	expect("no master test: master 0 takes today's path", aic_dr_pick(mut, 0, 1) == &mut[0], false);
	expect("a record reset at the fallback stop: one record holds the resume", one_record(true), false);
}

static uint32_t dice(void)
{
	static uint32_t x = 20261228;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return x;
}

static void pace(uint32_t period, uint32_t rate, uint32_t fb, uint32_t count, int ppm)
{
	uint32_t pb = period * fb, ring = pb * count, pos = 0, part = 0;
	uint64_t speed = (uint64_t)rate * fb, end = 1000ull * period * 1000000000ull / rate;
	uint64_t now = 0, tick = aic_next_tick_ns(pb, rate, fb), moved = 0, wiped = 0, told = 0, late = 0;
	uint64_t cross = 0, reports = 0, ticks = 0, bound = 1100000 + 128ull * 1000000000ull / speed + 200000;
	uint64_t stall = end / 2, held = 0;
	int due = 0;

	speed += (int64_t)speed * ppm / 1000000;
	while (now < end) {
		uint64_t look = now + 200000 + dice() % (period * 1000000000ull / rate);
		int timer = tick <= look, cls;
		uint32_t off = 0, i;
		struct aic_tick t;
		uint64_t at;

		now = timer ? tick + dice() % 200000 : look;
		if (now > stall && !held)
			held = now;
		at = now;
		if (held)
			at = now > held + 5000000 ? now - 5000000 : held;
		at = at / 1000 * speed / 1000000 / 128 * 128;
		if (at && !(at % ring) && dice() & 1)
			cls = aic_pos_at(ring, 0, ring, &off);
		else
			cls = aic_pos_at((uint32_t)(at % ring), 0, ring, &off);
		aic_pace_step(cls, off, &pos, &part, &due, ring, pb, &t);
		moved += t.delta;
		for (i = 0; i < t.n; i++)
			wiped += t.sp[i].len;
		cross = moved / pb;
		if (timer) {
			ticks++;
			if (aic_pace_take(&due)) {
				uint64_t when = cross * pb * 1000000ull / speed * 1000;

				if (held)
					when += 5000000;
				reports++;
				told = cross;
				if (now > when && now - when > late)
					late = now - when;
			}
			tick = now + aic_next_tick_ns(pb - part, rate, fb);
		}
	}
	rows++;
	if (wiped != moved || cross < 900 || cross - told > 1 || reports + 2 < cross || reports > cross || late > bound ||
	    ticks > cross + cross / 20 + 10) {
		failed++;
		printf("period_test: FAIL pace period %u rate %u bytes %u ring %u ppm %d: %llu periods, %llu told, %llu ticks, late %llu of %llu ns, wiped %llu of %llu\n",
		       period, rate, fb, count, ppm, (unsigned long long)cross, (unsigned long long)reports,
		       (unsigned long long)ticks, (unsigned long long)late, (unsigned long long)bound,
		       (unsigned long long)wiped, (unsigned long long)moved);
	}
}

int main(void)
{
	static const uint32_t rates[] = {44100, 48000, 88200, 96000, 176400, 192000};
	static const uint32_t periods[] = {256, 384, 512, 1024, 4096};
	unsigned r, p, f;

	for (f = 4; f <= 8; f += 4)
		for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
			for (p = 0; p < sizeof(periods) / sizeof(periods[0]); p++)
				row(periods[p], rates[r], f);
	row(2097152, 8000, 2);
	row(2097152, 8000, 4);
	row(2097152, 8000, 8);
	row(262144, 8000, 8);
	if (aic_period_interval_ns(256, 44100, 8) != 1000000) {
		failed++;
		printf("period_test: FAIL 256 frames S24 stereo at 44.1 kHz is not clamped to 1 ms\n");
	}
	if (aic_period_interval_ns(512, 44100, 8) != 1451247) {
		failed++;
		printf("period_test: FAIL 512 frames S24 stereo at 44.1 kHz is not 1451247 ns\n");
	}
	rows += 2;
	for (p = 0; p < 3; p++)
		for (r = 0; r < 3; r++) {
			int ppm = (int)r * 300 - 300;

			for (f = 4; f <= 8; f += 4) {
				pace(1024 >> p, 44100, f, 2 + p, ppm);
				pace(1024 >> p, 48000, f, 4, ppm);
				pace(2048 >> p, 96000, f, 3, ppm);
				pace(4096 >> p, 192000, f, 4, ppm);
				pace(8192 >> p, 352800, f, 4, ppm);
				pace(8192 >> p, 384000, f, 2, ppm);
			}
		}
	drain_cases();
	printf("period_test: %d rows, %d failed, %d drain cases, %d of %d mutants red, %d failed\n", rows, failed, cases,
	       red, mutants, dfailed);
	return failed || dfailed ? 1 : 0;
}
