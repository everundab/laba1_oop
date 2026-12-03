#include <iostream>
#include <fstream>
#include <sstream>
#include <vector>
#include <string>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <boost/asio.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/process.hpp>

namespace asio = boost::asio;
namespace bp = boost::process::v2;
using namespace asio::experimental::awaitable_operators;

struct Task { std::string exe; std::vector<std::string> args; };
struct TaskResult { std::string out, err, fail; int code = -1; };

class TaskParser {
public:
    static std::vector<Task> parse(std::istream& in) {
        std::vector<Task> ts;
        std::string line, a;
        while (std::getline(in, line)) {
            std::istringstream ss(line);
            Task t;
            if (!(ss >> t.exe)) continue;
            while (ss >> a) t.args.push_back(a);
            ts.push_back(t);
        }
        return ts;
    }
};

class ICompletionSink {
public:
    virtual ~ICompletionSink() = default;
    virtual void finished(size_t i, const TaskResult& r) = 0;
};

class StreamCompletionSink : public ICompletionSink {
public:
    explicit StreamCompletionSink(std::ostream& os) : os_(os) {}
    void finished(size_t i, const TaskResult& r) override {
        os_ << "finished " << i << " exit=" << r.code << " " << r.fail << "\n";
    }
private:
    std::ostream& os_;
};

class ProcessSession {
public:
    static asio::awaitable<TaskResult> run(const Task& t) {
        auto ex = co_await asio::this_coro::executor;
        asio::readable_pipe out(ex), err(ex);
        TaskResult r;
        try {
            bp::process p(ex, t.exe, t.args, bp::process_stdio{nullptr, out, err});
            auto [o, e, c] = co_await (readAll(out) && readAll(err) && p.async_wait(asio::use_awaitable));
            r = TaskResult{o, e, "", c};
        } catch (const std::exception& e) { r.fail = e.what(); }
        co_return r;
    }
private:
    static asio::awaitable<std::string> readAll(asio::readable_pipe& p) {
        std::string s, buf(4096, ' ');
        for (;;) {
            auto [ec, n] = co_await p.async_read_some(asio::buffer(buf), asio::as_tuple(asio::use_awaitable));
            s.append(buf, 0, n);
            if (ec) break;
        }
        co_return s;
    }
};

class Dispatcher {
public:
    Dispatcher(std::vector<Task> ts, ICompletionSink& sink) : ts_(std::move(ts)), rs_(ts_.size()), sink_(sink) {}
    asio::awaitable<void> worker() {
        while (next_ < ts_.size()) {
            size_t i = next_++;
            rs_[i] = co_await ProcessSession::run(ts_[i]);
            sink_.finished(i, rs_[i]);
        }
    }
    void run(int concurrency) {
        asio::io_context io;
        for (int i = 0; i < concurrency; ++i) asio::co_spawn(io, worker(), asio::detached);
        io.run();
    }
    const std::vector<TaskResult>& results() const { return rs_; }
private:
    std::vector<Task> ts_;
    std::vector<TaskResult> rs_;
    ICompletionSink& sink_;
    size_t next_ = 0;
};

class ReportWriter {
public:
    static void write(std::ostream& os, const std::vector<TaskResult>& rs) {
        for (size_t i = 0; i < rs.size(); ++i)
            os << "task " << i << " exit=" << rs[i].code << "\nstdout:\n" << rs[i].out
               << "\nstderr:\n" << rs[i].err << "\n" << rs[i].fail << "\n";
    }
};

struct DispatchOptions {
    std::string mode, tasksFile, reportFile;
    int limit;
    static DispatchOptions parse(int argc, char** argv) {
        if (argc < 5) throw std::invalid_argument("usage: app sync|async tasks limit report");
        DispatchOptions o{argv[1], argv[2], argv[4], std::stoi(argv[3])};
        if (o.mode != "sync" && o.mode != "async" || o.limit < 1) throw std::invalid_argument("invalid arguments");
        return o;
    }
};

class DispatcherApp {
public:
    int run(const DispatchOptions& o) {
        auto t0 = std::chrono::steady_clock::now();
        std::ifstream in(o.tasksFile);
        auto tasks = TaskParser::parse(in);
        std::ofstream report(o.reportFile);
        StreamCompletionSink sink(report);
        Dispatcher d(std::move(tasks), sink);
        d.run(o.mode == "async" ? o.limit : 1);
        ReportWriter::write(report, d.results());
        auto t1 = std::chrono::steady_clock::now();
        auto ms = [](auto tp) { return std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count(); };
        std::cout << "start=" << ms(t0) << "\nend=" << ms(t1)
                  << "\ndiff=" << std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count() << "ms\n";
        return 0;
    }
};

int main(int argc, char** argv) {
    try {
        return DispatcherApp().run(DispatchOptions::parse(argc, argv));
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}