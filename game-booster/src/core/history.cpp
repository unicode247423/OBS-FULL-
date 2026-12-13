// AI Game Booster — históricos de telemetría. Copyright (C) 2026 Nathanael Diaz.
#include "history.h"
#include <algorithm>
#include <limits>

namespace agb {

void History::add(const std::string &key, uint64_t t_ms, double v)
{
	std::lock_guard<std::mutex> lk(mx_);
	auto &q = d_[key];
	if (!q.empty() && t_ms < q.back().t_ms)
		return; // el reloj retrocedió: no se mezclan muestras desordenadas
	q.push_back({t_ms, v});
	while (!q.empty() && q.front().t_ms + keep_ms_ < t_ms)
		q.pop_front();
}

std::vector<Point> History::range(const std::string &key, uint64_t from_ms) const
{
	std::lock_guard<std::mutex> lk(mx_);
	std::vector<Point> out;
	auto it = d_.find(key);
	if (it == d_.end())
		return out;
	auto &q = it->second;
	auto b = std::lower_bound(q.begin(), q.end(), from_ms, [](const Point &p, uint64_t t) { return p.t_ms < t; });
	out.assign(b, q.end());
	return out;
}

Point History::last(const std::string &key) const
{
	std::lock_guard<std::mutex> lk(mx_);
	auto it = d_.find(key);
	if (it == d_.end() || it->second.empty())
		return {0, NAN};
	return it->second.back();
}

std::vector<std::string> History::keys() const
{
	std::lock_guard<std::mutex> lk(mx_);
	std::vector<std::string> k;
	for (auto &kv : d_)
		k.push_back(kv.first);
	return k;
}

size_t History::size(const std::string &key) const
{
	std::lock_guard<std::mutex> lk(mx_);
	auto it = d_.find(key);
	return it == d_.end() ? 0 : it->second.size();
}

std::vector<std::vector<Point>> History::segments(const std::vector<Point> &pts, uint64_t max_gap_ms)
{
	std::vector<std::vector<Point>> out;
	std::vector<Point> cur;
	uint64_t prev = 0;
	for (auto &p : pts) {
		const bool gap = !cur.empty() && p.t_ms > prev + max_gap_ms;
		if (std::isnan(p.v) || gap) {
			if (!cur.empty())
				out.push_back(std::move(cur));
			cur.clear();
		}
		if (!std::isnan(p.v)) {
			cur.push_back(p);
			prev = p.t_ms;
		}
	}
	if (!cur.empty())
		out.push_back(std::move(cur));
	return out;
}

std::vector<History::Bucket> History::downsample(const std::vector<Point> &pts, uint64_t from_ms, uint64_t to_ms, int buckets)
{
	std::vector<Bucket> out;
	if (buckets <= 0 || to_ms <= from_ms)
		return out;
	const double w = double(to_ms - from_ms) / buckets;
	out.resize(buckets);
	std::vector<int> n(buckets, 0);
	for (int i = 0; i < buckets; i++)
		out[i] = {from_ms + (uint64_t)(w * (i + 0.5)), NAN, NAN, NAN};
	std::vector<double> sum(buckets, 0);
	for (auto &p : pts) {
		if (std::isnan(p.v) || p.t_ms < from_ms || p.t_ms > to_ms)
			continue;
		int i = std::min(buckets - 1, (int)((p.t_ms - from_ms) / w));
		auto &b = out[i];
		b.min = n[i] ? std::min(b.min, p.v) : p.v;
		b.max = n[i] ? std::max(b.max, p.v) : p.v;
		sum[i] += p.v;
		n[i]++;
	}
	for (int i = 0; i < buckets; i++)
		if (n[i])
			out[i].avg = sum[i] / n[i];
	return out;
}

std::string key_gpu(const GpuInfo &g, const char *what) { return "gpu:" + g.id + ":" + what; }
std::string key_disk(const DiskInfo &d, const char *what) { return "disk:" + std::to_string(d.index) + ":" + d.model + ":" + what; }
std::string key_fan(const FanInfo &f, const char *what) { return "fan:" + f.device_id + ":" + f.name + ":" + what; }

void History::record(const Snapshot &s)
{
	const uint64_t t = s.t_ms;
	add("cpu:util", t, s.cpu.util);
	add("cpu:mhz", t, s.cpu.effective_mhz);
	add("cpu:temp", t, s.cpu.temp);
	add("cpu:power", t, s.cpu.power_w);
	add("ram:pct", t, s.mem.total_mb ? 100.0 * s.mem.used_mb / s.mem.total_mb : NAN);
	add("ram:used_mb", t, s.mem.total_mb ? (double)s.mem.used_mb : NAN);
	for (auto &g : s.gpus) {
		add(key_gpu(g, "util"), t, g.util);
		add(key_gpu(g, "temp"), t, g.temp);
		add(key_gpu(g, "core_mhz"), t, g.core_mhz);
		add(key_gpu(g, "mem_mhz"), t, g.mem_mhz);
		add(key_gpu(g, "vram_mb"), t, g.vram_used_mb);
		add(key_gpu(g, "vram_pct"), t, g.vram_used_mb.ok() && g.vram_total_mb ? 100.0 * g.vram_used_mb.value / g.vram_total_mb : NAN);
		add(key_gpu(g, "power"), t, g.power_w);
	}
	for (auto &f : s.fans) {
		add(key_fan(f, "rpm"), t, f.rpm);
		add(key_fan(f, "pct"), t, f.pct);
	}
	for (auto &d : s.disks) {
		add(key_disk(d, "temp"), t, d.temp);
		add(key_disk(d, "active"), t, d.active_pct);
	}
}

} // namespace agb
