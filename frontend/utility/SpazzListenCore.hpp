#pragma once

/* SPAZZbs voice commands: the listening engine. Plain C++ (no Qt, no OBS)
 * so it can be tested on its own.
 *
 * Audio goes in from the mic (any rate), gets brought down to 16 kHz, cut
 * into utterances wherever you pause, and each utterance is transcribed on
 * a background thread by whisper.cpp, on this PC, nothing goes online.
 * The text comes back through the "heard" callback (on that thread). */

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct whisper_context;

class SpazzListenCore {
public:
	using HeardFn = std::function<void(const std::string &text)>;

	SpazzListenCore();
	~SpazzListenCore();

	/* loads on the calling thread; call off the UI thread if you can */
	bool LoadModel(const std::string &path, std::string &error);
	bool HasModel() const;
	void UnloadModel();

	void SetPrompt(const std::string &prompt); /* words to listen out for */
	void SetPhrases(const std::vector<std::string> &phrases); /* for the second listen */
	void SetHeard(HeardFn fn);

	/* from the audio thread: mono float, any sample rate. Cheap. */
	void PushAudio(const float *mono, size_t frames, uint32_t sample_rate);
	void ClearAudio();

	/* 0..1, for a level meter */
	float Level() const { return level.load(); }
	bool Talking() const { return talking.load(); }

	/* just the cutting, for tests: called with each finished utterance */
	void SetUtteranceHook(std::function<void(const std::vector<float> &)> fn) { utteranceHook = std::move(fn); }

private:
	void Worker();
	void Resample(const float *in, size_t frames, uint32_t rate, std::vector<float> &out);
	void Vad(const float *pcm16k, size_t n);
	std::string Transcribe(const std::vector<float> &pcm);
	std::string Listen(const std::vector<float> &pcm, const std::string &hint);

	/* model */
	mutable std::mutex modelMutex;
	whisper_context *ctx = nullptr;
	std::string prompt;
	std::vector<std::string> phrases;
	HeardFn heard;

	/* resampler */
	uint32_t lastRate = 0;
	std::vector<float> fir;
	std::vector<float> hist;
	size_t histPos = 0;
	double resPhase = 0.0;
	float linPrev = 0.0f, lpZ1 = 0.0f, lpZ2 = 0.0f;

	/* voice activity */
	std::mutex audioMutex;
	std::vector<float> frame; /* 20 ms being filled */
	std::deque<std::vector<float>> preroll;
	std::vector<float> current;
	float noiseDb = -60.0f;
	std::deque<float> recentDb; /* last few seconds, to find the room's noise */
	int speechFrames = 0, silenceFrames = 0;
	bool inUtterance = false;
	std::atomic<float> level{0.0f};
	std::atomic<bool> talking{false};

	/* queue to the worker */
	std::mutex queueMutex;
	std::condition_variable queueCv;
	std::deque<std::vector<float>> queue;
	bool quit = false;
	std::thread worker;

	std::function<void(const std::vector<float> &)> utteranceHook;
};

/* phrase matching, also plain functions so they can be tested */
namespace SpazzListenMatch {
std::string Normalize(const std::string &text);
/* 0..1: how well `phrase` appears anywhere in `heard` */
double Score(const std::string &heard, const std::string &phrase);
/* the same, but without insisting on the important words */
double Near(const std::string &heard, const std::string &phrase);
} // namespace SpazzListenMatch
