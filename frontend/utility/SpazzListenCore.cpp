#include "SpazzListenCore.hpp"

#include <whisper.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static const double kPi = 3.14159265358979323846;
static const uint32_t kRate = 16000;
static const size_t kFrame = 320;          /* 20 ms */
static const size_t kPrerollFrames = 15;   /* 300 ms kept from before you start */
static const int kStartFrames = 3;         /* 60 ms of voice starts a line */
static const int kEndFrames = 35;          /* 700 ms of quiet ends it */
static const size_t kMaxSamples = 10 * kRate;
static const size_t kMinSamples = kRate * 2 / 5; /* 0.4 s */

SpazzListenCore::SpazzListenCore()
{
	whisper_log_set([](enum ggml_log_level, const char *, void *) {}, nullptr);
	worker = std::thread([this]() { Worker(); });
}

SpazzListenCore::~SpazzListenCore()
{
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		quit = true;
	}
	queueCv.notify_all();
	if (worker.joinable())
		worker.join();
	UnloadModel();
}

bool SpazzListenCore::LoadModel(const std::string &path, std::string &error)
{
	whisper_context_params cp = whisper_context_default_params();
	cp.use_gpu = false;
	whisper_context *c = whisper_init_from_file_with_params(path.c_str(), cp);
	if (!c) {
		error = "The speech model couldn't be loaded (the file may be damaged). Try downloading it again.";
		return false;
	}
	std::lock_guard<std::mutex> lock(modelMutex);
	if (ctx)
		whisper_free(ctx);
	ctx = c;
	return true;
}

bool SpazzListenCore::HasModel() const
{
	std::lock_guard<std::mutex> lock(modelMutex);
	return ctx != nullptr;
}

void SpazzListenCore::UnloadModel()
{
	std::lock_guard<std::mutex> lock(modelMutex);
	if (ctx)
		whisper_free(ctx);
	ctx = nullptr;
}

void SpazzListenCore::SetPrompt(const std::string &p)
{
	std::lock_guard<std::mutex> lock(modelMutex);
	prompt = p;
}

void SpazzListenCore::SetHeard(HeardFn fn)
{
	std::lock_guard<std::mutex> lock(modelMutex);
	heard = std::move(fn);
}

void SpazzListenCore::ClearAudio()
{
	std::lock_guard<std::mutex> lock(audioMutex);
	frame.clear();
	preroll.clear();
	current.clear();
	inUtterance = false;
	speechFrames = silenceFrames = 0;
	talking = false;
}

/* ------------------------------------------------------------------ */
/* down to 16 kHz                                                      */

void SpazzListenCore::Resample(const float *in, size_t frames, uint32_t rate, std::vector<float> &out)
{
	if (rate == kRate) {
		out.insert(out.end(), in, in + frames);
		return;
	}
	if (rate % kRate == 0) {
		/* 48 kHz (the usual): a proper low-pass, then keep every 3rd */
		const size_t factor = rate / kRate;
		if (rate != lastRate) {
			const int taps = 63;
			fir.assign(taps, 0.0f);
			const double fc = 0.45 / (double)factor; /* a bit under 8 kHz */
			double sum = 0.0;
			for (int n = 0; n < taps; n++) {
				const double k = n - (taps - 1) / 2.0;
				const double s = k == 0.0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * k) / (kPi * k);
				const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * n / (taps - 1)) +
						 0.08 * std::cos(4.0 * kPi * n / (taps - 1));
				fir[(size_t)n] = (float)(s * w);
				sum += fir[(size_t)n];
			}
			for (float &f : fir)
				f = (float)(f / sum);
			hist.assign(fir.size(), 0.0f);
			histPos = 0;
			resPhase = 0.0;
			lastRate = rate;
		}
		const size_t taps = fir.size();
		for (size_t i = 0; i < frames; i++) {
			hist[histPos] = in[i];
			histPos = (histPos + 1) % taps;
			resPhase += 1.0;
			if (resPhase >= (double)factor) {
				resPhase -= (double)factor;
				float acc = 0.0f;
				size_t j = histPos;
				for (size_t n = 0; n < taps; n++) {
					acc += fir[n] * hist[j];
					j = (j + 1) % taps;
				}
				out.push_back(acc);
			}
		}
		return;
	}
	/* anything else (44.1 kHz): gentle low-pass, then linear */
	if (rate != lastRate) {
		resPhase = 0.0;
		linPrev = 0.0f;
		lpZ1 = lpZ2 = 0.0f;
		lastRate = rate;
	}
	const float a = std::exp(-2.0f * (float)kPi * 7000.0f / (float)rate);
	const double step = (double)rate / (double)kRate;
	for (size_t i = 0; i < frames; i++) {
		lpZ1 = in[i] + a * (lpZ1 - in[i]);
		lpZ2 = lpZ1 + a * (lpZ2 - lpZ1);
		const float x = lpZ2;
		while (resPhase < 1.0) {
			out.push_back(linPrev + (x - linPrev) * (float)resPhase);
			resPhase += step;
		}
		resPhase -= 1.0;
		linPrev = x;
	}
}

/* ------------------------------------------------------------------ */
/* cutting lines out of the audio                                      */

void SpazzListenCore::PushAudio(const float *mono, size_t frames, uint32_t sample_rate)
{
	if (!mono || !frames || !sample_rate)
		return;
	std::vector<float> pcm;
	pcm.reserve(frames / 2 + 8);
	std::lock_guard<std::mutex> lock(audioMutex);
	Resample(mono, frames, sample_rate, pcm);
	Vad(pcm.data(), pcm.size());
}

void SpazzListenCore::Vad(const float *pcm, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		frame.push_back(pcm[i]);
		if (frame.size() < kFrame)
			continue;

		double e = 0.0;
		for (float s : frame)
			e += (double)s * s;
		const float db = 10.0f * std::log10((float)(e / kFrame) + 1e-12f);
		level = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);

		/* the room's noise: drops fast, creeps up slowly */
		if (db < noiseDb)
			noiseDb = noiseDb * 0.9f + db * 0.1f;
		else
			noiseDb += 0.002f; /* about 0.1 dB a second */
		noiseDb = std::clamp(noiseDb, -90.0f, -25.0f);

		const bool voice = db > noiseDb + 9.0f && db > -55.0f;

		if (!inUtterance) {
			preroll.push_back(frame);
			if (preroll.size() > kPrerollFrames)
				preroll.pop_front();
			speechFrames = voice ? speechFrames + 1 : 0;
			if (speechFrames >= kStartFrames) {
				inUtterance = true;
				talking = true;
				silenceFrames = 0;
				current.clear();
				for (auto &f : preroll)
					current.insert(current.end(), f.begin(), f.end());
				preroll.clear();
			}
		} else {
			current.insert(current.end(), frame.begin(), frame.end());
			silenceFrames = voice ? 0 : silenceFrames + 1;
			if (silenceFrames >= kEndFrames || current.size() >= kMaxSamples) {
				/* a long run-on line is cut, but the next piece starts 2 s
				 * back so a phrase in the middle is never split */
				std::vector<float> carry;
				if (silenceFrames < kEndFrames)
					carry.assign(current.end() - (ptrdiff_t)(2 * kRate), current.end());
				inUtterance = false;
				talking = false;
				speechFrames = 0;
				if (current.size() >= kMinSamples) {
					/* drop most of the trailing quiet */
					const size_t keep = (size_t)(kEndFrames - 10) * kFrame;
					if (silenceFrames >= kEndFrames && current.size() > keep + kMinSamples)
						current.resize(current.size() - keep);
					if (utteranceHook)
						utteranceHook(current);
					{
						std::lock_guard<std::mutex> ql(queueMutex);
						/* stay live: if it falls behind, skip the oldest */
						while (queue.size() >= 3)
							queue.pop_front();
						queue.push_back(std::move(current));
					}
					queueCv.notify_one();
				}
				current.clear();
				if (!carry.empty()) {
					current = std::move(carry);
					inUtterance = true;
					talking = true;
					silenceFrames = 0;
				}
			}
		}
		frame.clear();
	}
}

/* ------------------------------------------------------------------ */
/* the worker                                                          */

void SpazzListenCore::Worker()
{
#ifdef _WIN32
	/* never get in the way of the stream */
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
	for (;;) {
		std::vector<float> pcm;
		{
			std::unique_lock<std::mutex> lock(queueMutex);
			queueCv.wait(lock, [this]() { return quit || !queue.empty(); });
			if (quit)
				return;
			pcm = std::move(queue.front());
			queue.pop_front();
		}
		const std::string text = Transcribe(pcm);
		HeardFn fn;
		{
			std::lock_guard<std::mutex> lock(modelMutex);
			fn = heard;
		}
		if (!text.empty() && fn)
			fn(text);
	}
}

static bool IsNonSpeech(const std::string &norm)
{
	static const char *junk[] = {"",          "blank audio", "music",     "silence", "inaudible",
				     "applause",  "laughter",    "background noise", "you"};
	for (const char *j : junk)
		if (norm == j)
			return true;
	return false;
}

std::string SpazzListenCore::Transcribe(const std::vector<float> &pcm)
{
	std::lock_guard<std::mutex> lock(modelMutex);
	if (!ctx || pcm.empty())
		return {};

	whisper_full_params p = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
	const unsigned hw = std::max(2u, std::thread::hardware_concurrency());
	p.n_threads = (int)std::min(6u, std::max(2u, hw / 3));
	p.language = "en";
	p.translate = false;
	p.no_context = true;
	p.no_timestamps = true;
	p.single_segment = true;
	p.print_progress = false;
	p.print_realtime = false;
	p.print_special = false;
	p.print_timestamps = false;
	p.suppress_blank = true;
	p.suppress_nst = true;
	p.temperature_inc = 0.0f; /* no slow retries */
	p.initial_prompt = prompt.empty() ? nullptr : prompt.c_str();
	/* short lines don't need the full 30 s window: much faster */
	const int ctxFrames = (int)(pcm.size() * 50 / kRate) + 64;
	p.audio_ctx = std::min(1500, std::max(256, ctxFrames));

	if (whisper_full(ctx, p, pcm.data(), (int)pcm.size()) != 0)
		return {};

	std::string text;
	const int n = whisper_full_n_segments(ctx);
	for (int i = 0; i < n; i++) {
		if (whisper_full_get_segment_no_speech_prob(ctx, i) > 0.6f)
			continue;
		text += whisper_full_get_segment_text(ctx, i);
	}
	if (IsNonSpeech(SpazzListenMatch::Normalize(text)))
		return {};
	/* trim */
	const size_t a = text.find_first_not_of(" \t\r\n");
	const size_t b = text.find_last_not_of(" \t\r\n");
	return a == std::string::npos ? std::string() : text.substr(a, b - a + 1);
}

/* ------------------------------------------------------------------ */
/* matching                                                            */

namespace SpazzListenMatch {

std::string Normalize(const std::string &text)
{
	std::string out;
	out.reserve(text.size());
	bool space = true;
	for (unsigned char c : text) {
		if (std::isalnum(c)) {
			out.push_back((char)std::tolower(c));
			space = false;
		} else if (c == '\'') {
			/* "I'm" -> "im", "let's" -> "lets" */
		} else if (c == '&') {
			if (!space)
				out.push_back(' ');
			out += "and ";
			space = true;
		} else if (!space) {
			out.push_back(' ');
			space = true;
		}
	}
	while (!out.empty() && out.back() == ' ')
		out.pop_back();
	return out;
}

static std::vector<std::string> Words(const std::string &norm)
{
	std::vector<std::string> w;
	std::istringstream ss(norm);
	std::string s;
	while (ss >> s)
		w.push_back(s);
	return w;
}

static size_t Lev(const std::string &a, const std::string &b)
{
	std::vector<size_t> prev(b.size() + 1), cur(b.size() + 1);
	for (size_t j = 0; j <= b.size(); j++)
		prev[j] = j;
	for (size_t i = 1; i <= a.size(); i++) {
		cur[0] = i;
		for (size_t j = 1; j <= b.size(); j++) {
			const size_t sub = prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
			cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, sub});
		}
		std::swap(prev, cur);
	}
	return prev[b.size()];
}

static std::string Join(const std::vector<std::string> &w, size_t from, size_t count)
{
	std::string s;
	for (size_t i = from; i < from + count && i < w.size(); i++) {
		if (!s.empty())
			s.push_back(' ');
		s += w[i];
	}
	return s;
}

/* a rough "sounds like" key: consonant classes, vowels dropped, so
 * bare/bear and their/there land together but her/bear don't */
static std::string Sound(const std::string &w)
{
	std::string k;
	for (char ch : w) {
		char c;
		switch (ch) {
		case 'b':
		case 'p':
			c = 'B';
			break;
		case 'f':
		case 'v':
			c = 'F';
			break;
		case 'c':
		case 'k':
		case 'q':
		case 'g':
			c = 'K';
			break;
		case 's':
		case 'z':
		case 'x':
			c = 'S';
			break;
		case 'd':
		case 't':
			c = 'T';
			break;
		case 'm':
		case 'n':
			c = 'M';
			break;
		case 'l':
			c = 'L';
			break;
		case 'r':
			c = 'R';
			break;
		case 'j':
			c = 'J';
			break;
		default:
			c = 0; /* vowels, h, w, y, digits */
		}
		if (c && (k.empty() || k.back() != c))
			k.push_back(c);
	}
	return k;
}

/* is this important word in what was heard (allowing a slip, a sound-alike,
 * or a word split in two like "out side")? */
static bool HasWord(const std::vector<std::string> &h, const std::string &kw)
{
	const size_t slack = kw.size() >= 6 ? 2 : 1;
	const std::string ks = Sound(kw);
	for (size_t i = 0; i < h.size(); i++) {
		if (Lev(h[i], kw) <= slack || (ks.size() >= 2 && Sound(h[i]) == ks))
			return true;
		if (i + 1 < h.size() && Lev(h[i] + h[i + 1], kw) <= slack)
			return true;
	}
	return false;
}

double Score(const std::string &heardText, const std::string &phraseText)
{
	const std::vector<std::string> h = Words(Normalize(heardText));
	const std::vector<std::string> p = Words(Normalize(phraseText));
	if (h.empty() || p.empty())
		return 0.0;
	const std::string ps = Join(p, 0, p.size());

	/* the phrase can sit anywhere in what you said, give or take a word */
	double best = 0.0;
	std::vector<size_t> lens;
	for (size_t len = p.size() > 1 ? p.size() - 1 : 1; len <= p.size() + 2; len++) {
		const size_t l = std::min(len, h.size());
		if (std::find(lens.begin(), lens.end(), l) == lens.end())
			lens.push_back(l);
	}
	for (size_t len : lens) {
		for (size_t start = 0; start + len <= h.size(); start++) {
			const std::string hs = Join(h, start, len);
			const double d = (double)Lev(hs, ps);
			best = std::max(best, 1.0 - d / (double)std::max(hs.size(), ps.size()));
		}
	}
	/* the important words (4+ letters) all have to be there */
	for (const std::string &w : p) {
		if (w.size() >= 4 && !HasWord(h, w))
			return best * 0.5;
	}
	return best;
}

} // namespace SpazzListenMatch
