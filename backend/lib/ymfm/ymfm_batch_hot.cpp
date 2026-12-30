// SoundSinth: the per-sample loops of the batch renderer, the same for all
// FM families; the firmware keeps this file in SRAM. BSD-3-Clause, as the
// rest of ymfm.

#include "ymfm_batch.h"

#if defined(_MSC_VER)
#define BATCH_NOINLINE __declspec(noinline)
#define BATCH_SMALL
#else
#define BATCH_NOINLINE __attribute__((noinline))
// per call, not per sample: built for size, the file is in SRAM
#define BATCH_SMALL __attribute__((optimize("Os")))
#endif

namespace ymfm
{

void envelope_stepper::prepare()
{
	rate = rates[state];
	uint32_t rate_shift = rate >> 2, last = 11 + clock.coarse;
	index_shift = (rate_shift >= last) ? 0 : last - rate_shift;
	period_mask = (1u << index_shift) - 1;
	scale = (rate_shift <= 12) ? clock.coarse : 0;
	row = increment[(rate_shift == 12) ? rate - 4 * scale : rate];
}

// the envelope clock at chip sample chip with the argument at; one copy
// for every caller
BATCH_NOINLINE void envelope_stepper::apply(uint32_t chip, uint32_t at)
{
	uint32_t inc = ((row >> (4 * ((at >> index_shift) & 7))) & 15) << scale;
	uint32_t odd = clock.coarse;
	if (state == EG_ATTACK)
	{
		if (rate < 62)
			att = uint16_t((att & ~odd) + (((~(att | odd) * inc) >> 4) & ~odd));
	}
	else
	{
		att += inc;
		if (att + 2 * odd >= 0x400)
			att = 0x3ff;
	}
	// the transitions wait for the next envelope clock: past limit a
	// prepare may change the sustain level first
	if (chip + clock.div < limit)
	{
		uint32_t was = state;
		if (state == EG_ATTACK && att == 0)
			state = EG_DECAY;
		if (state == EG_DECAY && att >= sustain)
			state = EG_SUSTAIN;
		if (state != was)
			prepare();
	}
}

BATCH_NOINLINE void envelope_stepper::step(uint32_t chip, uint32_t chip_end)
{
	uint32_t at;
	for (; chip < chip_end && dense(); chip++)
		if (clock.at(chip, at))
			apply(chip, at);
	if (chip >= chip_end)
		return;
	for (chip = next(chip, at); chip < chip_end; chip = after(chip, at))
		apply(chip, at);
}

void batch_step_envelope(batch_op &op, batch_frame const &f, uint32_t limit, uint32_t chip, uint32_t chip_end)
{
	envelope_stepper st(op, f, limit);
	st.step(chip, chip_end);
	st.store(op);
}

void batch_fill_envelope(batch_op &op, batch_frame const &f, uint32_t limit, uint32_t from, uint32_t c, uint32_t c_end, uint32_t add, uint16_t *buf)
{
	uint16_t const *chips = f.chips;
	envelope_stepper st(op, f, limit);
	if (st.dense())
	{
		for (uint32_t j = c; j < c_end; j++)
		{
			if (j != from)
				st.step(chips[j], chips[j + 1]);
			buf[j - c] = uint16_t(st.value(add));
		}
		st.store(op);
		return;
	}
	// the value holds until the output sample of the next step
	uint32_t at;
	uint32_t chip = st.next(chips[(c == from) ? c + 1 : c], at), chip_end = chips[c_end];
	for (uint32_t j = c;;)
	{
		uint32_t jt = (chip < chip_end) ? f.owner[chip] : c_end;
		uint16_t v = uint16_t(st.value(add));
		for (; j < jt; j++)
			buf[j - c] = v;
		if (chip >= chip_end)
			break;
		st.apply(chip, at);
		chip = st.after(chip, at);
	}
	st.store(op);
}

BATCH_SMALL void batch_am_row(batch_piece<4> const &p, uint32_t k, uint32_t c, uint32_t n, uint16_t *row)
{
	// the envelope without an add, then the add per sample: without SSG-EG
	// the value is (att >> shift) << 2 below 0x3ff, its clamp cuts nothing
	uint8_t const *am = p.frame->am + c;
	bool const shifted = p.lfo != nullptr && bitfield(p.lfo->am_ops, k);
	uint32_t const quiet = batch_envelope(p.ops[k], 0);
	if (shifted && !p.fast[k] && quiet != BATCH_ENV_QUIET)
	{
		// one value of the envelope: the row in one pass
		uint32_t const base = (quiet >> 2) + p.ops[k].total_level, shift = p.lfo->am_shift[k];
		for (uint32_t j = 0; j < n; j++)
		{
			uint32_t e = base + (uint32_t(am[j]) << shift);
			row[j] = uint16_t(((e < 0x3ff) ? e : 0x3ff) << 2);
		}
		return;
	}
	if (p.fast[k])
		batch_fill_envelope(p.ops[k], *p.frame, p.limit, p.from, c, c + n, 0, row);
	else
		std::fill(row, row + n, uint16_t(quiet));
	if (shifted)
	{
		uint32_t const tl = p.ops[k].total_level, shift = p.lfo->am_shift[k];
		for (uint32_t j = 0; j < n; j++)
			if (row[j] != BATCH_ENV_QUIET)
			{
				uint32_t e = (row[j] >> 2) + (uint32_t(am[j]) << shift) + tl;
				row[j] = uint16_t(((e < 0x3ff) ? e : 0x3ff) << 2);
			}
		return;
	}
	uint32_t last = ~0u, add = 0;
	for (uint32_t j = 0; j < n; j++)
	{
		if (am[j] != last)
		{
			last = am[j];
			add = p.src->am_offset(k, last) + p.ops[k].total_level;
		}
		if (row[j] != BATCH_ENV_QUIET)
		{
			uint32_t e = (row[j] >> 2) + add;
			row[j] = uint16_t(((e < 0x3ff) ? e : 0x3ff) << 2);
		}
	}
}

// an operator over a chunk of output samples: the phase, its step and the
// row of attenuations
struct op_pass
{
	uint32_t ph, step;
	uint16_t const *env;
	uint32_t const *base = nullptr;   // PM: the base row of the channel, the step from it by pm
	batch_pm pm = {};
	uint32_t const *steps = nullptr;  // PM of operator 1 per chip sample: its steps per output sample
};

static constexpr uint32_t CHUNK = 32;

// the attenuation rows of a piece: one value for a slow envelope
template<uint32_t N>
static void piece_envelopes(batch_piece<N> const &p, uint16_t (*row)[CHUNK])
{
	for (uint32_t k = 0; k < N; k++)
		if (!p.fast[k])
			std::fill(row[k], row[k] + std::min(CHUNK, p.to - p.from), uint16_t(p.env[k]));
}

// the attenuation rows of a chunk: per sample for a fast envelope; restarts -
// per operator, the samples where SSG-EG restarts the phase
template<uint32_t N>
static void chunk_envelopes(batch_piece<N> const &p, uint16_t (*row)[CHUNK], uint32_t c, uint32_t n, uint32_t *restarts = nullptr)
{
	for (uint32_t k = 0; k < N; k++)
	{
		if (bitfield(p.am_rows, k))
		{
			if constexpr (N == 4)
				batch_am_row(p, k, c, n, row[k]);
			continue;
		}
		if (!p.fast[k])
			continue;
		if (restarts != nullptr && p.ops[k].ssg != 0)
			restarts[k] = batch_fill_ssg(p.ops[k], *p.frame, p.limit, p.from, c, c + n, p.add[k], row[k]);
		else
			batch_fill_envelope(p.ops[k], *p.frame, p.limit, p.from, c, c + n, p.add[k], row[k]);
	}
}

// n samples of an operator in runs: the phase restarts at the samples of the
// mask; pass(at, count) renders a run
template<class Pass>
static void in_runs(op_pass &o, uint32_t restarts, uint32_t n, Pass &&pass)
{
	uint16_t const *const env = o.env;
	for (uint32_t at = 0; at < n; )
	{
		uint32_t end = n;
		if (restarts != 0)
		{
			if (bitfield(restarts, at))
				o.ph = 0;
			for (end = at + 1; end < n && !bitfield(restarts, end); end++)
				;
			o.env = env + at;
		}
		pass(at, end - at);
		at = end;
	}
	o.env = env;
}

uint32_t batch_pm_sum(batch_pm const &m, uint32_t const *base, uint16_t const *chips, uint32_t n)
{
	uint32_t sum = 0;
	for (uint32_t j = 0; j < n; j++)
		sum += batch_pm_step(m, base[j]) * ((chips != nullptr) ? uint32_t(chips[j + 1] - chips[j]) : 1u);
	return sum;
}

// the same without rendering: only the phase moves; the PM in rows comes
// only without SSG-EG, so without restarts
static void skip_runs(op_pass &o, uint32_t restarts, uint32_t n)
{
	if (o.base != nullptr)
	{
		o.ph += batch_pm_sum(o.pm, o.base, nullptr, n);
		return;
	}
	if (restarts != 0)
	{
		uint32_t last = n - 1;
		while (!bitfield(restarts, last))
			last--;
		o.ph = 0;
		n -= last;
	}
	o.ph += o.step * n;
}

// operator 1 with its feedback into dst: once per output sample, or per chip
// sample (chips not null) and then the output between the last two; Pm: the
// step from o.base, per output sample only
template<class Wave, bool Pm>
BATCH_NOINLINE static void pass_fb(feedback_kernel &k, Wave const &wave, op_pass &o, int16_t *__restrict dst, bool delay, uint16_t const *chips, uint8_t const *frac, uint32_t n)
{
	Wave const w = wave;
	uint16_t const *const power = k.power;
	uint16_t const *const env = o.env;
	// (fb0 + fb1) >> (10 - feedback) as a multiplication: zero without feedback
	uint32_t const step = o.step;
	uint32_t const *const base = o.base;
	batch_pm const pm = o.pm;
	int32_t const fmul = (k.feedback != 0) ? 1 << (k.feedback - 1) : 0;
	uint32_t ph = o.ph;
	int32_t fb0 = k.fb0, fb1 = k.fb1, fbin = k.fbin;
	if (Pm || chips == nullptr)
	{
		for (uint32_t i = 0; i < n; i++)
		{
			ph += Pm ? batch_pm_step(pm, base[i]) : step;
			int32_t const v = batch_volume(power, batch_wave_sample(w, (ph >> 22) + (((fb1 + fbin) * fmul) >> 9)), env[i]);
			fb0 = fb1;
			fb1 = fbin;
			fbin = v;
			dst[i] = int16_t(delay ? fb1 : fbin);
		}
	}
	else
	{
		uint32_t chip = chips[0];
		for (uint32_t i = 0; i < n; i++)
		{
			uint32_t const e = env[i], end = chips[i + 1], si = step;
			for (; chip != end; chip++)
			{
				ph += si;
				int32_t const v = batch_volume(power, batch_wave_sample(w, (ph >> 22) + (((fb1 + fbin) * fmul) >> 9)), e);
				fb0 = fb1;
				fb1 = fbin;
				fbin = v;
			}
			int32_t a = delay ? fb0 : fb1, b = delay ? fb1 : fbin;
			dst[i] = int16_t(a + (((b - a) * frac[i]) >> 8));
		}
	}
	o.ph = ph;
	k.fb0 = fb0;
	k.fb1 = fb1;
	k.fbin = fbin;
}

// Operator 1 of a 4-op channel on the sine, per chip sample, the ratio above 1
// and at most 2: one or two chip samples per output sample (cf has their
// count and the place of the output sample past the last of them), the
// output is between the last two. Row: the step per output sample from
// o.steps. The loop keeps two values of the feedback history: the third one
// is what the last output sample started with.
template<bool Row>
BATCH_NOINLINE static void pass_fb_chip(feedback_kernel &k, uint16_t const *sine, op_pass &o, int16_t *__restrict dst, uint16_t const *cf, uint32_t n)
{
	wave_sine w;
	w.table = sine;
	uint16_t const *const power = k.power;
	uint16_t const *env = o.env;
	uint32_t const *steps = o.steps;
	uint32_t si = o.step;
	int32_t const fmul = (k.feedback != 0) ? 1 << (k.feedback - 1) : 0;
	uint32_t ph = o.ph;
	int32_t fb1 = k.fb1, fbin = k.fbin;
	int32_t before1 = fb1, before2 = fbin;
	int16_t *const end = dst + n;
	for (int16_t *stop = end - 1; ; stop = end)
	{
		while (dst != stop)
		{
			uint32_t const e = *env++, c = *cf++;
			if (Row)
				si = *steps++;
			ph += si;
			int32_t v = batch_volume(power, batch_wave_sample(w, (ph >> 22) + (((fb1 + fbin) * fmul) >> 9)), e);
			fb1 = fbin;
			fbin = v;
			if (c >= 0x200)
			{
				ph += si;
				v = batch_volume(power, batch_wave_sample(w, (ph >> 22) + (((fb1 + fbin) * fmul) >> 9)), e);
				fb1 = fbin;
				fbin = v;
			}
			*dst++ = int16_t(fb1 + (((fbin - fb1) * int32_t(c & 0xff)) >> 8));
		}
		if (stop == end)
			break;
		before1 = fb1;
		before2 = fbin;
	}
	o.ph = ph;
	k.fb0 = (cf[-1] >= 0x200) ? before2 : before1;
	k.fb1 = fb1;
	k.fbin = fbin;
}

// an operator modulated by the row mod into dst; Pm: the step from o.base,
// rs is not applied (run_op)
template<class Wave, bool Pm>
BATCH_NOINLINE static void pass_op(uint16_t const *power, Wave const &wave, op_pass &o, int16_t const *mod, int16_t *__restrict dst, uint32_t rs, uint32_t n)
{
	Wave const w = wave;
	uint16_t const *const env = o.env;
	uint32_t const step = o.step;
	uint32_t const *const base = o.base;
	batch_pm const pm = o.pm;
	uint32_t ph = o.ph;
	for (uint32_t i = 0; i < n; i++)
	{
		ph += Pm ? batch_pm_step(pm, base[i]) : step;
		dst[i] = int16_t(batch_volume(power, batch_wave_sample(w, (ph >> 22) + (mod[i] >> 1)), env[i]) >> (Pm ? 0 : rs));
	}
	o.ph = ph;
}

// the pass of the waveform: a whole table goes without the masks; the PM in
// rows only with the whole table (batch_render)
static void run_fb(feedback_kernel &k, wave_ref const &w, op_pass &o, int16_t *dst, bool delay, uint16_t const *chips, uint8_t const *frac, uint32_t n)
{
	if (o.base != nullptr)
		pass_fb<wave_sine, true>(k, wave_sine(w), o, dst, delay, chips, frac, n);
	else if (batch_whole_table(w))
		pass_fb<wave_sine, false>(k, wave_sine(w), o, dst, delay, chips, frac, n);
	else
		pass_fb<wave_ref, false>(k, w, o, dst, delay, chips, frac, n);
}
static void run_op(uint16_t const *power, wave_ref const &w, op_pass &o, int16_t const *mod, int16_t *dst, uint32_t rs, uint32_t n)
{
	if (o.base != nullptr)
	{
		// the loop with the PM has no register for the shift
		pass_op<wave_sine, true>(power, wave_sine(w), o, mod, dst, 0, n);
		for (uint32_t i = 0; rs != 0 && i < n; i++)
			dst[i] = int16_t(dst[i] >> rs);
	}
	else if (batch_whole_table(w))
		pass_op<wave_sine, false>(power, wave_sine(w), o, mod, dst, rs, n);
	else
		pass_op<wave_ref, false>(power, w, o, mod, dst, rs, n);
}

// one more operator on the output: each addition is clamped
BATCH_NOINLINE static void pass_mix(int16_t *__restrict out, int16_t const *row, uint32_t rs, int32_t clipmax, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++)
		out[i] = int16_t(clamp(out[i] + (row[i] >> rs), -clipmax - 1, clipmax));
}

void batch_run(batch_piece<2> &p, kernel_2op &k)
{
	uint16_t env[2][CHUNK];
	int16_t row[2][CHUNK];  // operator 1, zero
	op_pass op[2] = {{p.ph[0], p.feed_step, env[0]}, {p.ph[1], p.step[1], env[1]}};
	bool const mod = k.serial && k.pmod != 0;
	if (!mod)
		std::fill(row[1], row[1] + std::min(CHUNK, p.to - p.from), int16_t(0));
	piece_envelopes(p, env);
	for (uint32_t c = p.from; c < p.to; c += CHUNK)
	{
		uint32_t n = std::min(CHUNK, p.to - c);
		chunk_envelopes(p, env, c, n);
		run_fb(k, k.w[0], op[0], row[0], k.delay, p.chip ? p.frame->chips + c : nullptr, p.frame->frac + c, n);
		int16_t *out = k.out + c;
		if (!k.any)
		{
			std::fill(out, out + n, int16_t(0));
			op[1].ph += op[1].step * n;
			continue;
		}
		run_op(k.power, k.w[1], op[1], row[mod ? 0 : 1], out, k.rshift, n);
		if (!k.serial)
			pass_mix(out, row[0], k.rshift, k.clipmax, n);
	}
	p.ph[0] = op[0].ph;
	p.ph[1] = op[1].ph;
}

// An operator on a slow envelope at an attenuation that shifts every power[]
// value out (they are below 1 << 13) gives zero for the whole piece: it and
// the operators nobody hears are not rendered, only their phases move.
static constexpr uint32_t ENV_ZERO = 0xd00;

// not inlined into batch_render_4op: batch_render calls it too
BATCH_NOINLINE void batch_run(batch_piece<4> &p, kernel_4op &k)
{
	uint16_t env[4][CHUNK];
	int16_t row[5][CHUNK];  // the outputs of operators 1-3, a sum of two, zero
	op_pass op[4];
	uint32_t restarts[4] = {};
	uint32_t steps[CHUNK];  // PM of operator 1 per chip sample: its steps
	bool quiet[4], heard[4];
	for (uint32_t i = 0; i < 4; i++)
	{
		op[i] = {p.ph[i], (i == 0) ? p.feed_step : p.step[i], env[i]};
		if (bitfield(p.pm_rows, i))
			op[i].pm = p.lfo->pm[i];
		// an AM offset per sample only adds: quiet without it, quiet with it;
		// a stepping envelope out of attack and SSG-EG only falls
		quiet[i] = (!p.fast[i] || (*p.ops[i].state != EG_ATTACK && p.ops[i].ssg == 0)) &&
			(bitfield(p.am_rows, i) ? batch_envelope(p.ops[i], p.ops[i].total_level) : p.env[i]) >= ENV_ZERO;
	}
	// heard: not quiet and on the output or modulating a heard operator
	heard[3] = !quiet[3];
	for (uint32_t i = 3; i-- != 0; )
	{
		bool used = bitfield(k.connections, 12 + i);
		for (uint32_t j = i + 1; j < 4; j++)
			used |= heard[j] && bitfield(k.connections, 4 * (j - 1) + i);
		heard[i] = !quiet[i] && used;
	}
	int16_t *const zero = row[4];
	std::fill(zero, zero + std::min(CHUNK, p.to - p.from), int16_t(0));
	piece_envelopes(p, env);
	for (uint32_t c = p.from; c < p.to; c += CHUNK)
	{
		uint32_t n = std::min(CHUNK, p.to - c);
		chunk_envelopes(p, env, c, n, restarts);
		uint16_t const *chips = p.chip ? p.frame->chips + c : nullptr;
		uint8_t const *frac = p.frame->frac + c;
		int16_t const *src[3] = {row[0], zero, zero};
		// the PM: the base row of the operator for the chunk, asked before its
		// pass
		int8_t const *const pm = p.frame->pm + c;
		auto const pm_row = [&](uint32_t i) { return bitfield(p.pm_rows, i) ? p.lfo->pm_row(p.lfo->self, p.lfo->group[i], pm, n) : nullptr; };
		op[0].base = pm_row(0);
		// operator 1 keeps the feedback history: skipped once that is all zero
		if (quiet[0] && (k.fb0 | k.fb1 | k.fbin) == 0)
		{
			if (op[0].base != nullptr)
				op[0].ph += batch_pm_sum(op[0].pm, op[0].base, chips, n);
			else
				op[0].ph += op[0].step * (chips != nullptr ? uint32_t(chips[n] - chips[0]) : n);
			src[0] = zero;
		}
		else
		{
			if (op[0].base != nullptr && chips != nullptr)
			{
				for (uint32_t j = 0; j < n; j++)
					steps[j] = batch_pm_step(op[0].pm, op[0].base[j]);
				op[0].steps = steps;
			}
			if (chips != nullptr && p.frame->ratio > (1u << 24) && batch_whole_table(k.w[0]) && restarts[0] == 0)
			{
				if (op[0].steps != nullptr)
					pass_fb_chip<true>(k, k.w[0].table, op[0], row[0], p.frame->cf + c, n);
				else
					pass_fb_chip<false>(k, k.w[0].table, op[0], row[0], p.frame->cf + c, n);
			}
			else
				in_runs(op[0], restarts[0], n, [&](uint32_t at, uint32_t m) { run_fb(k, k.w[0], op[0], row[0] + at, false, chips != nullptr ? chips + at : nullptr, frac + at, m); });
		}
		int16_t *out = k.out + c;
		if (!k.any)
		{
			std::fill(out, out + n, int16_t(0));
			for (uint32_t i = 1; i < 4; i++)
			{
				op[i].base = pm_row(i);
				skip_runs(op[i], restarts[i], n);
			}
			continue;
		}
		for (uint32_t i = 1; i < 4; i++)
		{
			op[i].base = pm_row(i);
			if (!heard[i])
			{
				skip_runs(op[i], restarts[i], n);
				if (i == 3)
					std::fill(out, out + n, int16_t(0));
				continue;
			}
			// the modulation: nothing, one row or the sum of two
			uint32_t set = bitfield(k.connections, 4 * (i - 1), 4);
			int16_t const *mod = zero;
			for (uint32_t m = 0; m < 3; m++)
			{
				if (!bitfield(set, m) || src[m] == zero)
					continue;
				if (mod != zero)
				{
					for (uint32_t j = 0; j < n; j++)
						row[3][j] = int16_t(mod[j] + src[m][j]);
					mod = row[3];
				}
				else
					mod = src[m];
			}
			int16_t *const dst = (i < 3) ? row[i] : out;
			in_runs(op[i], restarts[i], n, [&](uint32_t at, uint32_t m) { run_op(k.power, k.w[i], op[i], mod + at, dst + at, (i < 3) ? 0 : k.rshift, m); });
			if (i < 3)
				src[i] = row[i];
		}
		for (uint32_t i = 0; i < 3; i++)
			if (bitfield(k.connections, 12 + i) && src[i] != zero)
				pass_mix(out, src[i], k.rshift, k.clipmax, n);
	}
	for (uint32_t i = 0; i < 4; i++)
		p.ph[i] = op[i].ph;
}

// batch_render() of kernel_4op with active set, where its piece is the whole
// range: the envelopes of an active 4-op channel do not cut, the LFO is in
// rows. The steps are those of batch_render, in its order.
BATCH_SMALL bool batch_render_4op(batch_op *ops, batch_source const &src, batch_frame const &f, uint32_t from, uint32_t to, kernel_4op &kernel)
{
	batch_lfo const *const lfo = src.lfo;
	batch_piece<4> p;
	p.pm_rows = 0;
	p.am_rows = (lfo != nullptr) ? lfo->am_ops : 0;
	for (uint32_t k = 0; k < 4; k++)
	{
		if (ops[k].ssg != 0 || !batch_whole_table(kernel.w[k]))
			return false;
		if (ops[k].phase_step == BATCH_PHASE_DYNAMIC)
		{
			if (lfo == nullptr || !bitfield(lfo->pm_ops, k))
				return false;
			p.pm_rows |= 1u << k;
		}
		// without the forms: the AM moves the operator if its offset at the
		// top of the range is not zero
		if (lfo == nullptr)
			p.am_rows |= uint32_t(src.am_offset(k, 0x3f) != 0) << k;
	}

	uint16_t const *const chips = f.chips;
	uint32_t const limit = chips[to];
	p.ops = ops;
	p.frame = &f;
	p.limit = limit;
	p.chip = f.ratio != (1u << 24) && kernel.recursive();
	p.src = &src;
	p.lfo = lfo;
	p.any_fast = false;
	bool const ticks = f.clock.tick(chips[from]) < limit;
	for (uint32_t k = 0; k < 4; k++)
	{
		batch_op &op = ops[k];
		if (ticks)
			batch_settle(op);
		// the envelope steps of the chip samples of the first output sample
		uint32_t next = batch_next_step(op, f.clock, chips[from], limit);
		if (next < chips[from + 1])
		{
			batch_step_envelope(op, f, limit, next, chips[from + 1]);
			next = batch_next_step(op, f.clock, chips[from + 1], limit);
		}
		// a slow envelope without a step in the range is one value
		p.fast[k] = batch_fast_envelope(op, next < limit);
		p.any_fast |= p.fast[k];
		p.ph[k] = op.phase;
		// an operator with the PM in rows takes no step of the piece
		uint32_t const s = bitfield(p.pm_rows, k) ? 0 : op.phase_step;
		p.step[k] = uint32_t(((uint64_t(s) << 12) * f.ratio) >> 24);
		if (k == 0)
			p.feed_step = p.chip ? s << 12 : p.step[0];
		// the AM offset: in the row or zero
		p.add[k] = op.total_level;
		p.env[k] = batch_envelope(op, p.add[k]);
	}
	p.from = from;
	p.to = to;
	batch_run(p, kernel);
	for (uint32_t k = 0; k < 4; k++)
		ops[k].phase = p.ph[k];
	return true;
}

BATCH_SMALL bool batch_idle_4op(batch_op *ops, batch_frame const &f, uint32_t from, uint32_t to, kernel_4op &kernel)
{
	for (uint32_t k = 0; k < 4; k++)
		if (ops[k].ssg != 0 || (ops[k].phase_step == BATCH_PHASE_DYNAMIC && (*ops[k].state != EG_RELEASE || *ops[k].att <= BATCH_EG_QUIET)))
			return false;
	uint16_t const *const chips = f.chips;
	uint32_t const limit = chips[to];
	bool const chip = f.ratio != (1u << 24) && kernel.recursive();
	bool const ticks = f.clock.tick(chips[from]) < limit;
	for (uint32_t k = 0; k < 4; k++)
	{
		batch_op &op = ops[k];
		if (ticks)
			batch_settle(op);
		uint32_t const next = batch_next_step(op, f.clock, chips[from], limit);
		if (next < limit)
			batch_step_envelope(op, f, limit, next, limit);
		// operator 1 with the feedback goes per chip sample
		uint32_t const s = op.phase_step;
		if (s != BATCH_PHASE_DYNAMIC)
			op.phase += (k == 0 && chip) ? (s << 12) * uint32_t(limit - chips[from]) : uint32_t(((uint64_t(s) << 12) * f.ratio) >> 24) * (to - from);
	}
	kernel.idle(from, to);
	return true;
}

// the rhythm kernel sample by sample
void batch_run(batch_piece<4> &p, kernel_rhythm &kernel)
{
	constexpr uint32_t N = 4;
	uint16_t env[N][CHUNK];
	uint32_t ph[N], step[N];
	for (uint32_t k = 0; k < N; k++)
	{
		ph[k] = p.ph[k];
		step[k] = p.step[k];
	}
	piece_envelopes(p, env);
	for (uint32_t c = p.from; c < p.to; c += CHUNK)
	{
		uint32_t n = std::min(CHUNK, p.to - c);
		chunk_envelopes(p, env, c, n);
		for (uint32_t j = 0; j < n; j++)
		{
			uint32_t e[N];
			for (uint32_t k = 0; k < N; k++)
			{
				e[k] = env[k][j];
				ph[k] += step[k];
			}
			kernel(c + j, ph, e);
		}
	}
	for (uint32_t k = 0; k < N; k++)
		p.ph[k] = ph[k];
}

}
