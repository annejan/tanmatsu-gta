#include "platform/ReadAhead.hpp"

#include <algorithm>
#include <new>
#include <thread>

#ifdef RW_TANMATSU
#include <esp_pthread.h>
#endif

#include "platform/FileHandle.hpp"

namespace {
constexpr std::size_t kSector = 512;
}

ReadAhead::Part readPart(std::ifstream& file, std::size_t offset, std::size_t size) {
    const std::size_t from = offset & ~(kSector - 1);
    const std::size_t count = offset + size - from;
    ReadAhead::Part part;
    part.memory = makeFileBuffer(count);
    file.clear();
    file.seekg(static_cast<std::streamoff>(from));
    file.read(part.memory.get(), static_cast<std::streamsize>(count));
    if (static_cast<std::size_t>(file.gcount()) == count) {
        part.begin = part.memory.get() + (offset - from);
    }
    return part;
}

ReadAhead& ReadAhead::get() {
    // Never destroyed: its thread runs to the end of the program.
    static ReadAhead* r = new ReadAhead;
    return *r;
}

ReadAhead::Entries::iterator ReadAhead::find(const std::string& path, std::size_t offset) {
    return std::find_if(entries.begin(), entries.end(), [&](const auto& e) {
        return e->offset == offset && e->path == path;
    });
}

bool ReadAhead::ready(const std::string& path, std::size_t offset, std::size_t size) {
    std::unique_lock<std::mutex> lock(mutex);
    const auto it = find(path, offset);
    if (it != entries.end()) {
        (*it)->age = 0;
        return (*it)->state == State::Ready;
    }
    if (bytes != 0 && bytes + size > kMostBytes) {
        return false;
    }
    add(path, offset, size);
    lock.unlock();
    asked.notify_one();
    return false;
}

ReadAhead::Entry* ReadAhead::add(const std::string& path, std::size_t offset, std::size_t size) {
    start();
    auto e = std::make_unique<Entry>();
    e->path = path;
    e->offset = offset;
    e->size = size;
    bytes += size;
    entries.push_back(std::move(e));
    return entries.back().get();
}

ReadAhead::Part ReadAhead::take(const std::string& path, std::size_t offset, std::size_t size) {
    std::unique_lock<std::mutex> lock(mutex);
    const auto it = find(path, offset);
    Entry* const e = it != entries.end() ? it->get() : add(path, offset, size);
    if (e->state != State::Ready) {
        e->isUrgent = true;
        asked.notify_one();
        done.wait(lock, [e] { return e->state == State::Ready; });
    }
    Part part = std::move(e->part);
    bytes -= e->size;
    entries.erase(find(path, offset));
    return part;
}

void ReadAhead::tick() {
    std::lock_guard<std::mutex> lock(mutex);
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [this](const auto& e) {
                                     if (++e->age <= kMostAge || e->state == State::Reading) {
                                         return false;
                                     }
                                     bytes -= e->size;
                                     return true;
                                 }),
                  entries.end());
}

void ReadAhead::start() {
    if (isStarted) {
        return;
    }
    isStarted = true;
#ifdef RW_TANMATSU
    // It mostly waits for the card: above the game, so that it gives the next
    // read at once.
    esp_pthread_cfg_t old, cfg = esp_pthread_get_default_config();
    const bool hadOld = esp_pthread_get_cfg(&old) == ESP_OK;
    cfg.stack_size = 6144;
    cfg.prio = 6;
    cfg.thread_name = "rw-read";
    esp_pthread_set_cfg(&cfg);
#endif
    std::thread([this] { run(); }).detach();
#ifdef RW_TANMATSU
    if (!hadOld) {
        old = esp_pthread_get_default_config();
    }
    esp_pthread_set_cfg(&old);
#endif
}

void ReadAhead::run() {
    // Nearly all comes from one archive and the collision files of the parts
    // of the city around. They stay open: to open one takes far longer than to
    // read from it (a search through directories, and on the badge a walk
    // through the whole allocation table of the file).
    struct Open {
        std::string path;
        std::ifstream file;
        unsigned used = 0;
    };
    static constexpr unsigned kMostOpen = 7;
    const auto open = std::make_unique<Open[]>(kMostOpen);
    unsigned uses = 0;

    std::unique_lock<std::mutex> lock(mutex);
    for (;;) {
        Entry* e = nullptr;
        asked.wait(lock, [&] {
            for (const auto& entry : entries) {
                if (entry->state == State::Asked && (!e || (entry->isUrgent && !e->isUrgent))) {
                    e = entry.get();
                }
            }
            return e != nullptr;
        });
        e->state = State::Reading;  // now nobody else removes it
        lock.unlock();

        Open* from = &open[0];
        for (unsigned i = 0; i < kMostOpen; ++i) {
            if (open[i].path == e->path) {
                from = &open[i];
                break;
            }
            if (open[i].used < from->used) {
                from = &open[i];
            }
        }
        if (from->path != e->path) {
            from->file.close();
            from->file.clear();
            from->file.open(e->path, std::ios::binary);
            from->path = e->path;
        }
        from->used = ++uses;
        Part part;
        try {
            part = readPart(from->file, e->offset, e->size);
        } catch (const std::bad_alloc&) {
            // No room: the game reads it itself when it needs it.
        }

        lock.lock();
        e->part = std::move(part);
        e->state = State::Ready;
        done.notify_all();
    }
}
