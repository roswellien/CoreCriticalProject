#pragma once

#include "surface_materials.hpp"
#include "platform/sha256.hpp"

#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

namespace mw34::materials {

// The environment parser supplies a contained path from a declared pack member.
struct StreamedHeightPin {
    std::filesystem::path path;
    std::string sha256;
    std::uint32_t width{}, height{};
    std::uint64_t bytes{};
};

// Producer-owned cache. Frame packets keep immutable image handles alive
// independently of cache residency, including across subset changes.
//
// An image is up to 8 MB, and reading and checking it takes longer than a frame.
// request() therefore hands that work to one loader thread, and collect() publishes
// the finished images. Every other member belongs to the producer thread alone.
class StreamedHeightCache {
  public:
    using Image = std::shared_ptr<const SurfaceMaterialImage>;

    StreamedHeightCache(std::shared_ptr<SurfaceDecodedBudget> budget,
                        std::vector<StreamedHeightPin> pins)
        : budget_(std::move(budget)), pins_(std::move(pins)) {
        if (!budget_ || pins_.size() > 512)
            throw std::runtime_error("Invalid streamed height inventory");
        std::map<Key, std::filesystem::path> paths;
        for (const auto &pin : pins_) {
            if (pin.path.empty() || pin.sha256.size() != 64 ||
                pin.sha256.find_first_not_of("0123456789abcdef") != std::string::npos ||
                !pin.width || !pin.height || pin.width > max_surface_dimension ||
                pin.height > max_surface_dimension ||
                pin.bytes != std::uint64_t(pin.width) * pin.height)
                throw std::runtime_error("Invalid streamed height image pin");
            const auto [entry, inserted] = paths.emplace(key(pin), pin.path);
            if (!inserted && entry->second != pin.path)
                throw std::runtime_error("Duplicate streamed height payload path");
        }
    }

    ~StreamedHeightCache() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            queued_.clear();
        }
        work_ready_.notify_one();
        if (loader_.joinable())
            loader_.join();
    }
    StreamedHeightCache(const StreamedHeightCache &) = delete;
    StreamedHeightCache &operator=(const StreamedHeightCache &) = delete;

    // Call before admitting the next subset. Ordering of requests is decided by
    // the producer. Outstanding frame owners can still be reused after eviction.
    void select(const std::vector<std::size_t> &ids) {
        std::set<Key> wanted;
        for (const auto id : ids)
            wanted.insert(key(pins_.at(id)));
        for (auto it = resident_.begin(); it != resident_.end();) {
            if (wanted.count(it->first))
                ++it;
            else
                it = resident_.erase(it);
        }
        wanted_.swap(wanted);

        // The player left before these were read: give their memory back now. An image
        // the loader already started finishes, and collect() drops it.
        std::lock_guard lock(mutex_);
        for (auto it = queued_.begin(); it != queued_.end();) {
            if (wanted_.count(it->identity)) {
                ++it;
            } else {
                loading_.erase(it->identity);
                it = queued_.erase(it);
            }
        }
    }

    Image find(std::size_t id) const {
        const auto it = resident_.find(key(pins_.at(id)));
        return it == resident_.end() ? Image{} : it->second;
    }

    // An empty result indicates temporary decoded-budget pressure. Corrupt
    // payloads throw before publication and release their reservation.
    // Reads on the calling thread: for mission loading, not for a frame in play.
    Image acquire(std::size_t id) {
        const auto &pin = pins_.at(id);
        const auto identity = wanted_key(pin);
        if (auto image = loaded(identity))
            return image;
        auto payload = std::make_shared<Payload>(budget_);
        if (!payload->reservation.try_grow(pin.bytes))
            return {};
        read(pin, payload->image);
        return publish(identity, payload);
    }

    enum class Request { ready, loading, no_room };

    // Like acquire(), but the loader thread reads the image. The memory is reserved
    // here, so requests get room in the order the producer makes them.
    Request request(std::size_t id) {
        const auto &pin = pins_.at(id);
        const auto identity = wanted_key(pin);
        if (loaded(identity))
            return Request::ready;
        if (loading_.count(identity))
            return Request::loading;
        auto payload = std::make_shared<Payload>(budget_);
        if (!payload->reservation.try_grow(pin.bytes))
            return Request::no_room;
        if (!loader_.joinable())
            loader_ = std::thread([this] { load_queued(); });
        loading_.insert(identity);
        {
            std::lock_guard lock(mutex_);
            queued_.push_back({identity, &pin, std::move(payload), {}});
        }
        work_ready_.notify_one();
        return Request::loading;
    }

    // Publishes what the loader finished and returns how many images became
    // available. A corrupt payload throws here, on the producer thread.
    std::size_t collect() {
        if (loading_.empty())
            return 0;
        std::vector<Job> finished;
        {
            std::lock_guard lock(mutex_);
            finished.swap(finished_);
        }
        std::size_t published = 0;
        std::exception_ptr failure;
        for (auto &job : finished) {
            loading_.erase(job.identity);
            if (job.failure) {
                failure = job.failure;
            } else if (wanted_.count(job.identity)) {
                publish(job.identity, job.payload);
                ++published;
            }
        }
        if (failure)
            std::rethrow_exception(failure);
        return published;
    }

    std::size_t loading() const { return loading_.size(); }

  private:
    using Key = std::tuple<std::string, std::uint32_t, std::uint32_t>;

    static Key key(const StreamedHeightPin &pin) {
        return {pin.sha256, pin.width, pin.height};
    }

    struct Payload {
        explicit Payload(const std::shared_ptr<SurfaceDecodedBudget> &budget)
            : reservation(budget) {}
        SurfaceDecodedReservation reservation;
        SurfaceMaterialImage image;
    };

    struct Job {
        Key identity;
        const StreamedHeightPin *pin{}; // in pins_, which never changes
        std::shared_ptr<Payload> payload;
        std::exception_ptr failure;
    };

    Key wanted_key(const StreamedHeightPin &pin) const {
        auto identity = key(pin);
        if (!wanted_.count(identity))
            throw std::runtime_error("Streamed height image is outside the selected subset");
        return identity;
    }

    // The image if it is resident, or if a queued frame still holds it.
    Image loaded(const Key &identity) {
        if (const auto resident = resident_.find(identity); resident != resident_.end())
            return resident->second;
        if (const auto prior = owners_.find(identity); prior != owners_.end())
            if (auto image = prior->second.lock()) {
                resident_.emplace(identity, image);
                return image;
            }
        return {};
    }

    Image publish(const Key &identity, const std::shared_ptr<Payload> &payload) {
        Image verified(payload, &payload->image);
        owners_.insert_or_assign(identity, verified);
        resident_.insert_or_assign(identity, verified);
        return verified;
    }

    static void read(const StreamedHeightPin &pin, SurfaceMaterialImage &image) {
        std::ifstream input(pin.path, std::ios::binary);
        if (!input)
            throw std::runtime_error("Cannot open streamed height payload");
        image.pixels.resize(static_cast<std::size_t>(pin.bytes));
        if (!input.read(reinterpret_cast<char *>(image.pixels.data()),
                        static_cast<std::streamsize>(pin.bytes)) ||
            input.peek() != std::char_traits<char>::eof() || input.bad())
            throw std::runtime_error("Streamed height payload size mismatch");
        ::platform::integrity::Sha256 digest;
        digest.update(image.pixels.data(), image.pixels.size());
        if (digest.hex() != pin.sha256)
            throw std::runtime_error("Streamed height payload SHA-256 mismatch");

        image.name = pin.sha256;
        image.width = pin.width;
        image.height = pin.height;
        image.role = surface_role_height;
        image.hash = normal_hash(image.pixels.data(), image.pixels.size());
    }

    void load_queued() {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mutex_);
                work_ready_.wait(lock, [this] { return stopping_ || !queued_.empty(); });
                if (stopping_)
                    return;
                job = std::move(queued_.front());
                queued_.pop_front();
            }
            try {
                read(*job.pin, job.payload->image);
            } catch (...) {
                job.failure = std::current_exception();
                job.payload.reset(); // give its memory back
            }
            std::lock_guard lock(mutex_);
            finished_.push_back(std::move(job));
        }
    }

    std::shared_ptr<SurfaceDecodedBudget> budget_;
    std::vector<StreamedHeightPin> pins_;
    std::set<Key> wanted_;
    std::set<Key> loading_; // requested and not collected yet
    std::map<Key, Image> resident_;
    std::map<Key, std::weak_ptr<const SurfaceMaterialImage>> owners_;

    std::mutex mutex_; // guards queued_, finished_ and stopping_
    std::condition_variable work_ready_;
    std::deque<Job> queued_;
    std::vector<Job> finished_;
    bool stopping_{};
    std::thread loader_;
};

} // namespace mw34::materials
