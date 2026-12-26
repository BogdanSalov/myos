/*
 * cpptest: a C++ program with libc++, libc++abi and libunwind of /system/libs. Checks
 * what needs the system under it: exceptions (libunwind finds the tables of every
 * library with dl_iterate_phdr), threads, waiting on atomics (futex), thread_local
 * destructors, files, clocks, random numbers, and MyOS's C libraries called from C++.
 * Prints "cpptest: N failed" (systest looks for "cpptest: 0 failed")
 */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <libsys.h>
#include <myos.h>

using namespace std::chrono_literals;

static int failed;

static void check(const char *what, bool ok) {
    if(!ok) {
        std::cout << "FAIL " << what << "\n";
        failed++;
    }
}

// Constructed before main, destroyed after it ("bye" is the last line)
struct lifetime_t {
    int value = 42;
    ~lifetime_t() { std::cout << "bye" << std::endl; }
};
static lifetime_t global;

struct shape_t {
    virtual ~shape_t() = default;
    virtual int sides() const = 0;
};
struct square_t : shape_t {
    int sides() const override { return 4; }
};
struct circle_t : shape_t {
    int sides() const override { return 0; }
};

struct count_t {
    std::atomic<int> &n;
    explicit count_t(std::atomic<int> &counter) : n(counter) { n++; }
    ~count_t() { n--; }
};

[[gnu::noinline]] static void throw_deep(int depth, std::atomic<int> &alive) {
    count_t here(alive);
    if(depth == 0)
        throw std::runtime_error("deep");
    throw_deep(depth - 1, alive);
}

static void test_exceptions() {
    std::atomic<int> alive{0};
    std::string caught;
    try {
        throw_deep(20, alive);
    } catch(const std::exception &e) {
        caught = e.what();
    }
    check("exception through 20 frames, destructors run", caught == "deep" && alive == 0);

    // Thrown inside libc++.so, caught here
    bool range = false;
    try {
        (void) std::vector<int>(3).at(3);
    } catch(const std::out_of_range &) {
        range = true;
    }
    check("exception from libc++.so", range);

    bool bad_alloc = false;
    try {
        ::operator delete(::operator new(std::size_t(1) << 62));
    } catch(const std::bad_alloc &) {
        bad_alloc = true;
    }
    check("std::bad_alloc", bad_alloc);

    std::unique_ptr<shape_t> shape = std::make_unique<square_t>();
    bool bad_cast = false;
    try {
        (void) dynamic_cast<circle_t &>(*shape);
    } catch(const std::bad_cast &) {
        bad_cast = true;
    }
    check("dynamic_cast", bad_cast && dynamic_cast<square_t *>(shape.get()) != nullptr && shape->sides() == 4);
}

static void test_threads() {
    std::mutex lock;
    std::condition_variable ready;
    std::vector<int> queue;
    long sum = 0;
    std::thread consumer([&] {
        for(int taken = 0; taken < 1000;) {
            std::unique_lock<std::mutex> hold(lock);
            ready.wait(hold, [&] { return !queue.empty(); });
            for(int v : queue)
                sum += v;
            taken += (int) queue.size();
            queue.clear();
        }
    });
    std::vector<std::thread> producers;
    for(int t = 0; t < 4; t++)
        producers.emplace_back([&, t] {
            for(int i = 0; i < 250; i++) {
                std::lock_guard<std::mutex> hold(lock);
                queue.push_back(t * 250 + i);
                ready.notify_one();
            }
        });
    for(std::thread &t : producers)
        t.join();
    consumer.join();
    check("threads, mutex, condition variable", sum == 999 * 1000 / 2);

    std::future<int> result = std::async(std::launch::async, []() -> int { throw std::logic_error("async"); });
    std::string caught;
    try {
        (void) result.get();
    } catch(const std::logic_error &e) {
        caught = e.what();
    }
    check("exception from another thread (std::async)", caught == "async");

    std::atomic<int> alive{0};
    std::thread([&] {
        static thread_local count_t local(alive);
        check("thread_local made on first use", &local.n == &alive && alive == 1);
    }).join();
    check("thread_local destroyed with its thread", alive == 0);

    std::atomic<int> turn{0};
    std::thread waker([&] {
        std::this_thread::sleep_for(20ms);
        turn = 1;
        turn.notify_all();
    });
    turn.wait(0);
    check("std::atomic wait and notify", turn == 1);
    waker.join();
}

static void test_library() {
    std::map<std::string, int> words;
    std::istringstream text("the cat and the dog and the bird");
    for(std::string w; text >> w;)
        words[w]++;
    check("streams and containers", words["the"] == 3 && words["and"] == 2 && words.size() == 5);
    check("std::format", std::format("{:>6.2f}|{:#x}|{}", 3.14159, 255, "Привіт") == "  3.14|0xff|Привіт");

    auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(30ms);
    auto slept = std::chrono::steady_clock::now() - start;
    check("steady_clock and sleep_for", slept >= 30ms && slept < 5s);

    std::random_device device;
    check("std::random_device", device() != device() || device() != device());
}

static void test_files(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    std::error_code error;
    fs::remove_all(dir, error);
    try {
        fs::create_directories(dir / "a" / "b");
        std::ofstream(dir / "a" / "b" / "file.txt") << "line one\nline two\n";
        fs::copy_file(dir / "a" / "b" / "file.txt", dir / "copy.txt");
        std::ifstream in(dir / "copy.txt");
        std::string line;
        std::getline(in, line);
        std::getline(in, line);
        in.close();             // FAT: an open file can't be deleted
        int entries = 0;
        for(const fs::directory_entry &e : fs::recursive_directory_iterator(dir))
            entries += e.is_regular_file() ? 1 : 10;
        check("std::filesystem and fstream", line == "line two" && entries == 22 &&
              fs::file_size(dir / "copy.txt") == 18);
        // remove_all deletes while it reads the open directory, more than one getdents64
        // has room for
        for(int i = 0; i < 200; i++)
            std::ofstream(dir / "a" / std::to_string(i)) << i;
        check("remove_all", fs::remove_all(dir) == 205 && !fs::exists(dir));
    } catch(const std::exception &e) {
        std::cout << "  " << e.what() << "\n";
        check("std::filesystem throws nothing", false);
    }
    bool missing = false;
    try {
        (void) fs::file_size("/no/such/file");
    } catch(const fs::filesystem_error &e) {
        missing = e.code() == std::errc::no_such_file_or_directory;
    }
    check("filesystem_error with ENOENT", missing);
}

static void test_myos() {
    mx_handle_t a, b;
    char got[8] = "";
    uint32_t size = 0;
    bool ok = mx_channel_create(0, &a, &b) == MX_OK &&
        mx_channel_write(a, "hello", 6, nullptr, 0) == MX_OK &&
        mx_channel_read(b, got, sizeof(got), nullptr, 0, &size, nullptr) == MX_OK;
    check("a channel of libsys", ok && size == 6 && std::string(got) == "hello");
    mx_handle_close(a);
    mx_handle_close(b);
    check("ticks() of libmyos", ticks() > 0);
}

int main() {
    check("constructor of a global object", global.value == 42);
    test_exceptions();
    test_threads();
    test_library();
    test_files("/tmp/cpptest");
    test_files("/cpptest.dir");     // FAT or ext4
    test_myos();
    std::cout << "cpptest: " << failed << " failed" << std::endl;
    return failed != 0;
}
