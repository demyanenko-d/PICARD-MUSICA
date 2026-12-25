// SPDX-License-Identifier: MIT
#include "bank_runs.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#include <tuple>

#include "util/saturate.h"

#include "core/memory/psram_alloc.h"

namespace sf2bake {

namespace dpcm8 = soundsinth::codec::dpcm8;
using namespace soundsinth::midi::bank;

namespace {

constexpr uint32_t kPage = soundsinth::memory::kPsramPageBytes;

int32_t delta_of(int32_t level, uint32_t table) {
    return dpcm8::table_deltas(table)[static_cast<uint8_t>(level)];
}

// visit(первый отсчёт, сколько, номер страницы) по страницам PSRAM.
template <typename F>
void for_each_page(uint32_t length, F&& visit) {
    for (uint32_t from = 0; from < length; from += kPage)
        visit(from, std::min(kPage, length - from), from / kPage);
}

template <typename F>
void for_each_run(size_t count, F&& work) {
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency() / 2u);
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            for (size_t i; (i = next++) < count;)
                work(i);
        });
    }
    for (std::thread& t : pool)
        t.join();
}

std::vector<int16_t> decode(const BankRun& run) {
    std::vector<int16_t> out(run.length());
    dpcm8::Dpcm8State st{};
    for (uint32_t i = 0; i < run.length(); ++i)
        out[i] = dpcm8::decode_delta(run.codes[i], st, run.tables[i / kPage]);
    return out;
}

void rebuild_points(BankRun& run) {
    dpcm8::Dpcm8State st{};
    run.points.clear();
    for (uint32_t i = 0; i < run.length(); ++i) {
        if (i % dpcm8::kCheckpointIntervalSamples == 0) run.points.push_back(st);
        dpcm8::decode_delta(run.codes[i], st, run.tables[i / kPage]);
    }
}

// Прогон одной таблицей table, ближайшими ступенями.
std::vector<int16_t> encode_with(const std::vector<int16_t>& source, uint32_t table) {
    std::vector<int16_t> out(source.size());
    dpcm8::Dpcm8State st{};
    for (size_t i = 0; i < source.size(); ++i)
        out[i] = dpcm8::decode_delta(dpcm8::quantize_sample(source[i], st, table), st, table);
    return out;
}

using CodeCounts = std::vector<std::vector<uint64_t>>;

CodeCounts count_codes(const std::vector<BankRun>& runs) {
    CodeCounts counts(kModelContexts, std::vector<uint64_t>(kModelSymbols, 0));
    for (const BankRun& run : runs) {
        if (run.raw8 || run.host >= 0) continue;
        uint8_t prev = 0;
        for (const uint8_t code : run.codes) {
            ++counts[model_context(prev)][code];
            prev = code;
        }
    }
    return counts;
}

// Длина кода в битах по частотам.
using CodeBits = std::vector<std::vector<float>>;

CodeBits code_bits(const CodeCounts& counts) {
    CodeBits bits(kModelContexts, std::vector<float>(kModelSymbols));
    for (uint32_t c = 0; c < kModelContexts; ++c) {
        double total = 0.0;
        for (const uint64_t n : counts[c])
            total += double(n);
        for (uint32_t s = 0; s < kModelSymbols; ++s)
            bits[c][s] = static_cast<float>(std::log2((total + kModelSymbols * 0.1) / (double(counts[c][s]) + 0.1)));
    }
    return bits;
}

// Шум меряется кусками: у тихого места своя цена ошибки.
constexpr uint32_t kNoiseBlock = 128;
constexpr double kNoiseFloor   = 0.02;
constexpr int32_t kPickSpan    = 8; // ступеней в каждую сторону от ближайшей
constexpr int kPickPasses      = 3;

std::vector<double> block_noise(const std::vector<int16_t>& source, const std::vector<int16_t>& decoded) {
    const uint32_t length = static_cast<uint32_t>(source.size());
    std::vector<double> noise((length + kNoiseBlock - 1) / kNoiseBlock, kNoiseFloor);
    for (uint32_t b = 0; b * kNoiseBlock < length; ++b) {
        const uint32_t from = b * kNoiseBlock, to = std::min(length, from + kNoiseBlock);
        double sum = 0.0;
        for (uint32_t i = from; i < to; ++i) {
            const double e  = double(source[i]) - decoded[i];
            sum            += e * e;
        }
        noise[b] += sum / (to - from);
    }
    return noise;
}

// Коды одной страницы таблицей table; st и prev - на входе страницы и после
// неё. Возвращает цену страницы.
struct PagePrice {
    const std::vector<double>& noise;
    const CodeBits& bits;
    double trade;
};
double pick_page(const BankRun& run, uint32_t from, uint32_t count, uint32_t table, const PagePrice& price, dpcm8::Dpcm8State& st, uint8_t& prev,
                 std::vector<uint8_t>& codes) {
    double total = 0.0;
    codes.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        const int16_t want             = run.source[from + i];
        const std::vector<float>& cost = price.bits[model_context(prev)];
        const double bit_price         = price.trade * price.noise[(from + i) / kNoiseBlock];
        const int32_t nearest          = static_cast<int8_t>(dpcm8::quantize_sample(want, st, table));
        const int32_t lo = std::max(-dpcm8::kLevels, nearest - kPickSpan), hi = std::min(dpcm8::kLevels - 1, nearest + kPickSpan);
        double best  = 1e300;
        uint8_t code = static_cast<uint8_t>(nearest);
        for (int32_t level = lo; level <= hi; ++level) {
            const double e   = double(util::sat_s16(st.predictor + delta_of(level, table))) - want;
            const double now = e * e + bit_price * cost[static_cast<uint8_t>(level)];
            if (now < best) {
                best = now;
                code = static_cast<uint8_t>(level);
            }
        }
        total    += best;
        codes[i]  = code;
        prev      = code;
        dpcm8::decode_delta(code, st, table);
    }
    return total;
}

void pick_codes(BankRun& run, const PagePrice& price) {
    std::vector<uint8_t> codes, best_codes;
    uint32_t first = 0, last = dpcm8::kDeltaTables;
    if (run.one_table) {
        // Цена страниц складывается логарифмом: тихая весит как громкая.
        double best = 1e300;
        for (uint32_t t = 0; t < dpcm8::kDeltaTables; ++t) {
            dpcm8::Dpcm8State st{};
            uint8_t prev = 0;
            double sum   = 0.0;
            for_each_page(run.length(), [&](uint32_t from, uint32_t count, uint32_t) {
                sum += count * std::log(pick_page(run, from, count, t, price, st, prev, codes) / count + kNoiseFloor);
            });
            if (sum < best) {
                best  = sum;
                first = t;
            }
        }
        last = first + 1;
    }
    dpcm8::Dpcm8State st{};
    uint8_t prev = 0;
    for_each_page(run.length(), [&](uint32_t from, uint32_t count, uint32_t page) {
        double best = 1e300;
        dpcm8::Dpcm8State best_st;
        uint8_t best_prev = 0;
        for (uint32_t t = first; t < last; ++t) {
            dpcm8::Dpcm8State try_st = st;
            uint8_t try_prev         = prev;
            const double now         = pick_page(run, from, count, t, price, try_st, try_prev, codes);
            if (now >= best) continue;
            best      = now;
            best_st   = try_st;
            best_prev = try_prev;
            best_codes.swap(codes);
            run.tables[page] = static_cast<uint8_t>(t);
        }
        std::copy(best_codes.begin(), best_codes.end(), run.codes.begin() + from);
        st   = best_st;
        prev = best_prev;
    });
}

// Начало вложенного прогона: предиктор с нуля догоняет хозяйский target.
// Ближайшей ступенью он сходится не всегда, поэтому на каждом шаге ищется
// пара ступеней, дающая хозяйский отсчёт ровно; из пар - с меньшей ошибкой
// на первой.
bool converge_head(const std::vector<int16_t>& target, uint32_t skip, uint32_t table, std::vector<uint8_t>& codes) {
    std::vector<int16_t> level_by_delta(65536, 0x7fff);
    for (int32_t level = -dpcm8::kLevels; level < dpcm8::kLevels; ++level)
        level_by_delta[static_cast<size_t>(delta_of(level, table) + 32768)] = static_cast<int16_t>(level);
    auto exact = [&](int32_t delta) { return delta < -32768 || delta > 32767 ? int16_t(0x7fff) : level_by_delta[static_cast<size_t>(delta + 32768)]; };

    const uint32_t limit = std::min<uint32_t>(kNestedHeadBytes, static_cast<uint32_t>(codes.size()));
    dpcm8::Dpcm8State st{};
    for (uint32_t i = 0; i < limit; ++i) {
        const int32_t want = target[skip + i];
        if (i + 1 < limit) {
            const int32_t next = target[skip + i + 1];
            int32_t best = 1 << 30, first = 0, second = 0;
            for (int32_t level = -dpcm8::kLevels; level < dpcm8::kLevels; ++level) {
                const int32_t mid = st.predictor + delta_of(level, table);
                if (mid < -32768 || mid > 32767 || std::abs(mid - want) >= best) continue;
                const int16_t rest = exact(next - mid);
                if (rest == 0x7fff) continue;
                best   = std::abs(mid - want);
                first  = level;
                second = rest;
            }
            if (best < (1 << 30)) {
                codes[i]     = static_cast<uint8_t>(first);
                codes[i + 1] = static_cast<uint8_t>(second);
                return true;
            }
        }
        codes[i] = dpcm8::quantize_sample(static_cast<int16_t>(want), st, table);
        dpcm8::decode_delta(codes[i], st, table);
        if (st.predictor == want) return true;
    }
    return false;
}

void append(std::vector<uint8_t>& out, const void* src, size_t bytes) {
    const size_t at = out.size();
    out.resize(at + bytes);
    if (bytes) std::memcpy(out.data() + at, src, bytes);
}

} // namespace

uint32_t resident_bytes(uint32_t length, uint32_t points) {
    return (length + kPage - 1) / kPage * kPage + points * static_cast<uint32_t>(sizeof(dpcm8::Dpcm8Checkpoint));
}

std::vector<uint8_t> resident_image(const BankRun& run) {
    std::vector<uint8_t> image(resident_bytes(run.length(), static_cast<uint32_t>(run.points.size())), 0);
    std::memcpy(image.data(), run.codes.data(), run.codes.size());
    const size_t points = run.points.size() * sizeof(dpcm8::Dpcm8Checkpoint);
    if (points) std::memcpy(image.data() + image.size() - points, run.points.data(), points);
    return image;
}

void encode_run(BankRun& run) {
    run.codes.resize(run.source.size());
    run.tables.assign((run.length() + kPage - 1) / kPage, 0);
    if (run.one_table) {
        double best    = 1e300;
        uint32_t table = 0;
        for (uint32_t t = 0; t < dpcm8::kDeltaTables; ++t) {
            double sum = 0.0;
            for (const double n : block_noise(run.source, encode_with(run.source, t)))
                sum += std::log(n);
            if (sum < best) {
                best  = sum;
                table = t;
            }
        }
        run.tables.assign(run.tables.size(), static_cast<uint8_t>(table));
    }
    dpcm8::Dpcm8State st{};
    for_each_page(run.length(), [&](uint32_t from, uint32_t count, uint32_t page) {
        if (!run.one_table) {
            dpcm8::TableTrial trial(st);
            trial.feed(run.source.data() + from, count);
            run.tables[page] = static_cast<uint8_t>(trial.best());
        }
        for (uint32_t i = from; i < from + count; ++i) {
            run.codes[i] = dpcm8::quantize_sample(run.source[i], st, run.tables[page]);
            dpcm8::decode_delta(run.codes[i], st, run.tables[page]);
        }
    });
    rebuild_points(run);
}

void find_nested(std::vector<BankRun>& runs) {
    std::map<std::tuple<int, int, uint32_t, bool>, std::vector<int>> groups;
    for (size_t i = 0; i < runs.size(); ++i) {
        const BankRun& r = runs[i];
        if (r.verbatim) groups[{r.sample, r.partner, r.rate, r.raw8}].push_back(static_cast<int>(i));
    }
    for (auto& [key, members] : groups) {
        // Хозяин - раньше начавшийся, из равных длинный.
        std::sort(members.begin(), members.end(),
                  [&](int a, int b) { return runs[a].start != runs[b].start ? runs[a].start < runs[b].start : runs[a].length() > runs[b].length(); });
        int host = members.front();
        for (size_t m = 1; m < members.size(); ++m) {
            BankRun& run        = runs[members[m]];
            const uint32_t skip = run.start - runs[host].start;
            if (skip + run.length() > runs[host].length()) {
                host = members[m];
                continue;
            }
            run.host             = host;
            run.skip             = skip;
            runs[host].one_table = true;
        }
    }
    for_each_run(runs.size(), [&](size_t i) {
        if (runs[i].one_table && !runs[i].raw8) encode_run(runs[i]);
    });
}

void trade_noise_for_bits(std::vector<BankRun>& runs, double trade) {
    std::vector<std::vector<double>> noise(runs.size());
    auto takes_part = [&](size_t i) { return !runs[i].raw8 && runs[i].host < 0; };
    for_each_run(runs.size(), [&](size_t i) {
        if (takes_part(i)) noise[i] = block_noise(runs[i].source, encode_with(runs[i].source, 0));
    });
    for (int pass = 0; pass < kPickPasses; ++pass) {
        const CodeBits bits = code_bits(count_codes(runs));
        for_each_run(runs.size(), [&](size_t i) {
            if (takes_part(i)) pick_codes(runs[i], PagePrice{noise[i], bits, trade});
        });
    }
    for_each_run(runs.size(), [&](size_t i) {
        if (takes_part(i)) rebuild_points(runs[i]);
    });
}

double noise_change(const std::vector<BankRun>& runs) {
    std::vector<double> change(runs.size(), 0.0), blocks(runs.size(), 0.0);
    for_each_run(runs.size(), [&](size_t i) {
        const BankRun& run = runs[i];
        if (run.raw8 || run.host >= 0) return;
        const std::vector<double> was = block_noise(run.source, encode_with(run.source, 0));
        const std::vector<double> now = block_noise(run.source, decode(run));
        for (size_t b = 0; b < now.size(); ++b)
            change[i] += 10.0 * std::log10(now[b] / was[b]);
        blocks[i] = double(now.size());
    });
    double sum = 0.0, count = 0.0;
    for (size_t i = 0; i < runs.size(); ++i) {
        sum   += change[i];
        count += blocks[i];
    }
    return count > 0.0 ? sum / count : 0.0;
}

uint32_t copy_nested(std::vector<BankRun>& runs) {
    std::atomic<uint32_t> nested{0};
    for_each_run(runs.size(), [&](size_t i) {
        BankRun& run = runs[i];
        if (run.host < 0) return;
        const BankRun& host = runs[run.host];
        std::vector<uint8_t> codes(host.codes.begin() + run.skip, host.codes.begin() + run.skip + run.length());
        if (!run.raw8 && run.skip != 0 && !converge_head(decode(host), run.skip, host.tables[0], codes)) {
            run.host = -1;
            return;
        }
        run.codes = std::move(codes);
        if (!run.raw8) {
            run.tables.assign(run.tables.size(), host.tables[0]);
            rebuild_points(run);
        }
        ++nested;
    });
    return nested;
}

BankModel build_model(const std::vector<BankRun>& runs) {
    const CodeCounts counts = count_codes(runs);
    BankModel model{};
    for (uint32_t c = 0; c < kModelContexts; ++c) {
        uint64_t total = 0;
        for (const uint64_t n : counts[c])
            total += n;
        uint16_t* freq = model.freq[c];
        if (total == 0) {
            freq[0] = kModelStates;
            continue;
        }
        // Встретившийся символ - не меньше единицы. Недостача и лишнее
        // раздаются по одному туда, где это меньше стоит в битах.
        uint32_t sum = 0;
        for (uint32_t s = 0; s < kModelSymbols; ++s) {
            if (counts[c][s]) freq[s] = static_cast<uint16_t>(std::max<uint64_t>(1, counts[c][s] * kModelStates / total));
            sum += freq[s];
        }
        while (sum != kModelStates) {
            const int step = sum < kModelStates ? 1 : -1;
            double best    = -1e300;
            uint32_t at    = 0;
            for (uint32_t s = 0; s < kModelSymbols; ++s) {
                if (counts[c][s] == 0 || (step < 0 && freq[s] == 1)) continue;
                const double gain = double(counts[c][s]) * std::log2(double(freq[s] + step) / freq[s]);
                if (gain > best) {
                    best = gain;
                    at   = s;
                }
            }
            freq[at]  = static_cast<uint16_t>(freq[at] + step);
            sum      += static_cast<uint32_t>(step);
        }
    }
    return model;
}

PackedZone pack_runs(const std::vector<BankRun>& runs, const BankModel& model, bool compress, std::string& error) {
    auto enc = std::make_unique<BankEncodeTable>();
    auto dec = std::make_unique<BankDecodeTable>();
    bank_build_encode_table(model, *enc);
    bank_build_decode_table(model, *dec);

    PackedZone zone;
    zone.offset.assign(runs.size(), 0);
    zone.body_bytes.assign(runs.size(), 0);
    zone.flags.assign(runs.size(), 0);
    // Кодировщик и декодер лежат в одном заголовке, чтобы не разойтись, но
    // каждый прогон всё равно проверяется распаковкой: разойдясь, они молча
    // превратят банк в шум.
    std::vector<uint8_t> packed, check;
    std::vector<uint32_t> scratch;
    auto put_points = [&](const BankRun& run) { append(zone.bytes, run.points.data(), run.points.size() * sizeof(dpcm8::Dpcm8Checkpoint)); };
    for (size_t i = 0; i < runs.size(); ++i) {
        const BankRun& run = runs[i];
        if (run.host >= 0) continue;
        zone.offset[i] = static_cast<uint32_t>(zone.bytes.size());
        if (run.raw8 || !compress) {
            zone.body_bytes[i] = run.length();
            append(zone.bytes, run.codes.data(), run.codes.size());
        } else {
            packed.assign(run.codes.size() * 2 + 8, 0);
            scratch.assign(run.codes.size(), 0);
            const uint32_t n = bank_compress(*enc, run.codes.data(), run.length(), packed.data(), scratch.data());
            check.assign(run.codes.size(), 0);
            if (n != 0) bank_decompress(*dec, packed.data(), n, check.data(), run.length());
            if (n == 0 || check != run.codes) {
                error = "run " + std::to_string(i) + (n == 0 ? ": the symbol is missing from the model" : " did not match when checked by decoding");
                return zone;
            }
            zone.body_bytes[i] = n;
            zone.flags[i]      = kSamplePackedBit;
            append(zone.bytes, packed.data(), n);
        }
        put_points(run);
        append(zone.bytes, run.tables.data(), run.tables.size());
    }
    for (size_t i = 0; i < runs.size(); ++i) {
        const BankRun& run = runs[i];
        if (run.host < 0) continue;
        BankNestedRun nested{};
        nested.host_offset = zone.offset[run.host];
        nested.skip        = run.skip;
        nested.delta_table = run.tables.empty() ? uint8_t(0) : run.tables[0];
        std::memcpy(nested.head, run.codes.data(), std::min<size_t>(kNestedHeadBytes, run.codes.size()));
        zone.offset[i]     = static_cast<uint32_t>(zone.bytes.size());
        zone.body_bytes[i] = zone.body_bytes[run.host];
        zone.flags[i]      = zone.flags[run.host] | kSampleNestedBit;
        append(zone.bytes, &nested, sizeof(nested));
        put_points(run);
    }
    // Декодер читает биты с запасом за конец прогона.
    zone.bytes.insert(zone.bytes.end(), kPcmTailBytes, 0);
    return zone;
}

} // namespace sf2bake
