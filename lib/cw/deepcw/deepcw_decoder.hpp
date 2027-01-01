#ifndef CW_DEEPCW_DECODER_HPP
#define CW_DEEPCW_DECODER_HPP

#include "deepcw_types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Cw {
namespace DeepCw {

class Session;
class Frontend;
class PosteriorStitcher;

struct Settings {
    std::string model_path;
    std::string model_narrow_path;
    int max_segment_seconds = 12;
    int cadence_ms = 1000;
    int min_pending_ms = 2000;
    int idle_finalize_ms = 1500;
    int intra_threads = 2;
    bool multi_channel = true;
    int max_channels = 5;
    int range_low_hz = 150;
    int range_high_hz = 4000;
};

// Asynchronous single-channel DeepCW decoder. Audio is appended with
// process(); a worker runs the model on rolling windows and queues committed
// text for take_results().
class Decoder {
public:
    Decoder();
    ~Decoder();

    Decoder(Decoder const&) = delete;
    Decoder& operator=(Decoder const&) = delete;

    bool start(Settings const& settings, std::string& error);
    void stop();
    bool running() const;

    void reset();
    void set_center_frequency(double hz);
    // Squelch in DeepCW's own scale (dB of the keyed 12.5 Hz bin over the band
    // median); 0 or less = off. Gates the Rx-frequency lane and raises the
    // detection threshold of the other channels (never lowers it).
    void set_squelch(float bin_db);
    void process(float const* samples, int count);

    std::vector<DecodeResult> take_results();
    std::string last_error() const;

    // Synchronous whole-buffer decode (tests / explicit final flush).
    bool decode_all(float const* samples, int count, double center_hz,
                    std::vector<DecodeResult>& results, std::string& error);

    // A recording (WAV file, Decode again): the same steps as live audio,
    // Rx lane and the other channels, but synchronous and on the samples' own
    // clock. Fed live, a file arrives in a second or two and the worker sees
    // only the last 17 s of it. Ends the live state like reset().
    bool decode_recording(float const* samples, int count, double center_hz,
                          std::vector<DecodeResult>& results, std::string& error);

private:
    struct Track {
        int slot = 0;
        double frequency = 0.0;
        float snr = 0.0f;
        std::chrono::steady_clock::time_point first_seen;
        std::chrono::steady_clock::time_point last_seen;
        bool emitted_any = false;
        std::unique_ptr<PosteriorStitcher> stitcher;
    };

    bool run_window(float const* samples, int length,
                    int start_frame, bool is_final, double center_hz,
                    std::string& committed, std::string& error);
    bool run_narrow_window(float const* samples, int length,
                           int start_frame, bool is_final, double frequency_hz,
                           PosteriorStitcher& stitcher, bool& emitted_any,
                           std::string& committed, std::string& error);
    bool finalize_buffer(float const* samples, int count, double center_hz,
                         std::vector<DecodeResult>& results, std::string& error);
    void worker_loop();
    // One decode step on the audio [base_sample, end_sample); snapshot holds
    // exactly that. Called with decode_mutex_.
    bool decode_step(float const* snapshot, int base_sample, int end_sample,
                     double center, std::chrono::steady_clock::time_point now,
                     std::vector<DecodeResult>& decoded, std::string& error);
    void update_tracks(float const* samples, int count, double center_hz,
                       std::chrono::steady_clock::time_point now);
    void release_tracks(std::chrono::steady_clock::time_point now,
                        std::vector<DecodeResult>& out);
    int allocate_slot();
    void free_slot(int slot);

    Settings settings_;
    std::unique_ptr<Session> session_;
    std::unique_ptr<Session> narrow_session_;
    std::unique_ptr<Frontend> frontend_;
    std::unique_ptr<PosteriorStitcher> stitcher_;

    std::map<int, Track> tracks_;
    int next_track_id_ = 1;
    std::vector<bool> used_slots_;

    std::vector<float> audio_;
    double center_hz_ = 800.0;
    bool emitted_any_ = false;
    std::atomic<float> squelch_db_ {0.0f};
    float primary_snr_ = 0.0f;  // keyed level at the Rx frequency, 0 = not measured
    bool primary_open_ = true;  // squelch state of the Rx-frequency lane
    void update_primary_squelch(float const* samples, int count, double center_hz);

    mutable std::mutex mutex_;
    std::mutex decode_mutex_; // serializes model/stitcher use with reset()
    std::condition_variable wake_;
    std::thread worker_;
    bool running_ = false;
    bool stop_ = false;
    bool new_audio_ = false;
    std::uint64_t generation_ = 0;
    std::vector<DecodeResult> results_;
    std::string error_;
};

} // namespace DeepCw
} // namespace Cw

#endif // CW_DEEPCW_DECODER_HPP
