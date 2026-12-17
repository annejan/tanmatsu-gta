#ifndef _LIBRW_READAHEAD_HPP_
#define _LIBRW_READAHEAD_HPP_

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

/**
 * Reads parts of files in the background, so the data is there when the game
 * wants it. The game thread asks and takes; one thread of its own reads.
 * A part is known by its file and its place there.
 */
class ReadAhead {
public:
    /// Data of a part: size bytes from begin. memory owns them.
    struct Part {
        std::unique_ptr<char[]> memory;
        const char* begin = nullptr;
        explicit operator bool() const {
            return begin != nullptr;
        }
    };

    static ReadAhead& get();

    /// True once the part is in memory. Else it is asked for, if there is
    /// room, and kept for a while (see tick()).
    bool ready(const std::string& path, std::size_t offset, std::size_t size);

    /// The part, now: waits for it, before all others that were asked for.
    /// Nothing when it can't be read.
    Part take(const std::string& path, std::size_t offset, std::size_t size);

    /// Parts that nobody asks for any more go after this many calls.
    void tick();

private:
    static constexpr std::size_t kMostBytes = 1 << 20;
    static constexpr unsigned kMostAge = 40;
    enum class State { Asked, Reading, Ready };
    struct Entry {
        std::string path;
        std::size_t offset, size;
        unsigned age = 0;
        State state = State::Asked;
        bool isUrgent = false;
        Part part;
    };
    using Entries = std::vector<std::unique_ptr<Entry>>;

    ReadAhead() = default;
    Entries::iterator find(const std::string& path, std::size_t offset);
    Entry* add(const std::string& path, std::size_t offset, std::size_t size);
    void start();
    void run();

    std::mutex mutex;
    std::condition_variable asked, done;
    Entries entries;  ///< in the order they were asked for
    std::size_t bytes = 0;
    bool isStarted = false;
};

/// Read size bytes at offset into memory that suits the SD card: the sectors
/// are read whole, so the driver can take them all with one command.
ReadAhead::Part readPart(std::ifstream& file, std::size_t offset, std::size_t size);

#endif
