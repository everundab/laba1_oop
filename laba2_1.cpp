#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <thread>
#include <mutex>
#include <memory>
#include <chrono>
#include <algorithm>
#include <stdexcept>

struct Pixel { int r = 0, g = 0, b = 0, priority = -1, id = -1; };

struct Rect {
    int x, y, w, h, r, g, b, priority, id;
    bool winsOver(const Pixel& p) const {
        return priority > p.priority || (priority == p.priority && id > p.id);
    }
};

class Image {
public:
    Image(int w, int h, const Pixel& bg) : w_(w), h_(h), px_(size_t(w) * h, bg) {}
    int width() const { return w_; }
    int height() const { return h_; }
    Pixel& at(int x, int y) { return px_[size_t(y) * w_ + x]; }
    const Pixel& at(int x, int y) const { return px_[size_t(y) * w_ + x]; }
    void savePpm(const std::string& path) const {
        std::ofstream out(path);
        out << "P3\n" << w_ << " " << h_ << "\n255\n";
        for (const auto& p : px_) out << p.r << " " << p.g << " " << p.b << "\n";
    }
private:
    int w_, h_;
    std::vector<Pixel> px_;
};

class RectLoader {
public:
    static std::vector<Rect> load(std::istream& in) {
        std::vector<Rect> rects;
        Rect r{};
        while (in >> r.x >> r.y >> r.w >> r.h >> r.r >> r.g >> r.b >> r.priority) {
            r.id = int(rects.size());
            rects.push_back(r);
        }
        return rects;
    }
};

class Painter {
public:
    static void drawRect(Image& img, const Rect& rect, std::mutex* mtx) {
        int y0 = std::max(0, rect.y), y1 = std::min(img.height(), rect.y + rect.h);
        int x0 = std::max(0, rect.x), x1 = std::min(img.width(), rect.x + rect.w);
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                auto apply = [&] {
                    Pixel& p = img.at(x, y);
                    if (rect.winsOver(p)) p = Pixel{rect.r, rect.g, rect.b, rect.priority, rect.id};
                };
                if (mtx) { std::lock_guard<std::mutex> lk(*mtx); apply(); }
                else apply();
            }
    }
};

class IRenderStrategy {
public:
    virtual ~IRenderStrategy() = default;
    virtual void render(Image& img, const std::vector<Rect>& rects) = 0;
    virtual std::vector<int> perThreadCounts() const { return {}; }
    virtual std::string name() const = 0;
};

class SequentialStrategy : public IRenderStrategy {
public:
    void render(Image& img, const std::vector<Rect>& rects) override {
        for (const auto& r : rects) Painter::drawRect(img, r, nullptr);
    }
    std::string name() const override { return "sequential"; }
};

class ParallelStrategy : public IRenderStrategy {
public:
    ParallelStrategy(int threads, bool useMutex)
        : threads_(threads), mtx_(useMutex ? std::make_unique<std::mutex>() : nullptr) {}
    void render(Image& img, const std::vector<Rect>& rects) override {
        done_.assign(threads_, 0);
        std::vector<std::thread> pool;
        for (int i = 0; i < threads_; ++i)
            pool.emplace_back([&, i] {
                for (size_t j = i; j < rects.size(); j += threads_) {
                    Painter::drawRect(img, rects[j], mtx_.get());
                    ++done_[i];
                }
            });
        for (auto& t : pool) t.join();
    }
    std::vector<int> perThreadCounts() const override { return done_; }
    std::string name() const override { return mtx_ ? "parallel+mutex" : "parallel"; }
private:
    int threads_;
    std::unique_ptr<std::mutex> mtx_;
    std::vector<int> done_;
};

class ILogger {
public:
    virtual ~ILogger() = default;
    virtual void start(long long ms) = 0;
    virtual void config(const std::string& mode, int threads) = 0;
    virtual void rects(size_t n) = 0;
    virtual void perThread(const std::vector<int>& c) = 0;
    virtual void pixel(int x, int y, const Pixel& p) = 0;
    virtual void finish(long long endMs, long long diffMs, const std::string& result) = 0;
    virtual void note(const std::string& msg) = 0;
};

class ConsoleLogger : public ILogger {
public:
    void start(long long ms) override { std::cout << "start=" << ms << "\n"; }
    void config(const std::string& mode, int threads) override { std::cout << "mode=" << mode << " threads=" << threads << "\n"; }
    void rects(size_t n) override { std::cout << "rects=" << n << "\n"; }
    void perThread(const std::vector<int>& c) override {
        for (size_t i = 0; i < c.size(); ++i) std::cout << "thread " << i << ": " << c[i] << " rects\n";
    }
    void pixel(int x, int y, const Pixel& p) override {
        std::cout << "pixel=" << x << "," << y << " rgb=" << p.r << " " << p.g << " " << p.b
                  << " prio=" << p.priority << " id=" << p.id << "\n";
    }
    void finish(long long endMs, long long diffMs, const std::string& result) override {
        std::cout << "end=" << endMs << "\ndiff=" << diffMs << "ms\nresult=" << result << "\n";
    }
    void note(const std::string& msg) override { std::cout << msg << "\n"; }
};

struct Options {
    int w, h, threads, mode;
    Pixel bg;
    std::string rectFile, outFile;
    int qx = -1, qy = -1;
    static Options parse(int argc, char** argv) {
        if (argc < 10) throw std::invalid_argument("usage: app W H bgR bgG bgB threads rects out mode [qx qy]");
        Options o;
        o.w = std::stoi(argv[1]); o.h = std::stoi(argv[2]);
        o.bg = Pixel{std::stoi(argv[3]), std::stoi(argv[4]), std::stoi(argv[5]), -1, -1};
        o.threads = std::stoi(argv[6]);
        o.rectFile = argv[7]; o.outFile = argv[8];
        o.mode = std::stoi(argv[9]);
        if (argc >= 12) { o.qx = std::stoi(argv[10]); o.qy = std::stoi(argv[11]); }
        if (o.w <= 0 || o.h <= 0 || o.threads < 1) throw std::invalid_argument("invalid arguments");
        return o;
    }
};

struct Stopwatch {
    std::chrono::high_resolution_clock::time_point t0, t1;
    void start() { t0 = std::chrono::high_resolution_clock::now(); }
    void stop() { t1 = std::chrono::high_resolution_clock::now(); }
    long long startMs() const { return ms(t0); }
    long long endMs() const { return ms(t1); }
    long long diffMs() const { return std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count(); }
    static long long ms(std::chrono::high_resolution_clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count();
    }
};

class RenderSelfTest {
public:
    static bool run() {
        Image img(2, 2, Pixel{0, 0, 0, -1, -1});
        Rect a{0, 0, 2, 2, 1, 1, 1, 5, 0};
        Rect b{1, 1, 2, 2, 2, 2, 2, 5, 1};
        SequentialStrategy().render(img, {a, b});
        return img.at(0, 0).r == 1 && img.at(1, 0).r == 1 &&
               img.at(0, 1).r == 1 && img.at(1, 1).r == 2;
    }
};

class CompositorApp {
public:
    CompositorApp(const Options& o, ILogger& log) : o_(o), log_(log) {}
    int run() {
        Stopwatch sw; sw.start();
        log_.start(sw.startMs());
        auto strategy = makeStrategy();
        log_.config(strategy->name(), o_.mode == 0 ? 1 : o_.threads);
        Image img(o_.w, o_.h, o_.bg);
        std::ifstream in(o_.rectFile);
        auto rects = RectLoader::load(in);
        log_.rects(rects.size());
        strategy->render(img, rects);
        log_.perThread(strategy->perThreadCounts());
        img.savePpm(o_.outFile);
        if (o_.qx >= 0) {
            if (o_.qx < img.width() && o_.qy < img.height()) log_.pixel(o_.qx, o_.qy, img.at(o_.qx, o_.qy));
            else log_.note("pixel=out of range");
        }
        sw.stop();
        log_.finish(sw.endMs(), sw.diffMs(), o_.outFile + " " + std::to_string(o_.w) + "x" + std::to_string(o_.h));
        return 0;
    }
private:
    std::unique_ptr<IRenderStrategy> makeStrategy() const {
        switch (o_.mode) {
            case 0: return std::make_unique<SequentialStrategy>();
            case 1: return std::make_unique<ParallelStrategy>(o_.threads, false);
            case 2: return std::make_unique<ParallelStrategy>(o_.threads, true);
            default: throw std::invalid_argument("mode");
        }
    }
    const Options& o_;
    ILogger& log_;
};

int main(int argc, char** argv) {
    try {
        Options o = Options::parse(argc, argv);
        ConsoleLogger log;
        if (o.mode == 9) { log.note(RenderSelfTest::run() ? "SELFTEST OK" : "SELFTEST FAIL"); return 0; }
        return CompositorApp(o, log).run();
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}